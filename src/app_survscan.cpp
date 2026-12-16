// Surv Scan app (blue team). Watches two radios at once for things that announce themselves:
//   BLE   - Axon body cameras / Tasers (MAC prefix), Flock battery packs (name, maker ID), and the
//           cheap BLE serial modules found inside some card skimmers (default module names).
//   Wi-Fi - Flock cameras (setup SSIDs, wildcard probes from known prefixes), Cradlepoint routers
//           (MAC prefix, default-style SSID) and Axon gear with Wi-Fi on.
// The signatures and their matching live in survsig.h (host-tested); the Wi-Fi capture is survsniff.cpp;
// BLE comes from the shared passive scanner in ble.cpp. Receive only.
//
// What this hardware cannot hear: Bluetooth Classic (so the classic HC-05/HC-06 skimmer modules are
// invisible to the ESP32-S3, which is BLE only) and 5 GHz Wi-Fi. A quiet screen is not an all-clear.
#include "app_survscan.h"
#include "app_common.h"
#include "bg_worker.h"
#include "ble.h"
#include "survsig.h"
#include "survsniff.h"
#include <string.h>

static const int      SV_ROWS = 4;
static const int      SV_MAX  = 32;
static const uint32_t SV_ACTIVE_MS = 30000;    // "nearby right now" means heard within this long
static const uint32_t SV_FLASH_MS  = 5000;     // how long a new detection holds the headline
static const int      SV_NEAR_RSSI = -65;      // stronger than this reads as NEAR
static const int      SV_MID_RSSI  = -80;

struct SvDev {
    SurvCat  cat;
    SurvConf conf;
    bool     ble;          // true = heard over BLE, false = Wi-Fi
    uint8_t  mac[6];       // most significant byte first
    char     name[33];     // BLE name or SSID, "" if none
    char     why[28];
    int      rssi, best;
    uint8_t  channel;      // Wi-Fi channel, 0 for BLE
    uint32_t firstMs, lastMs, count;
    uint32_t probes;       // wildcard probe requests heard from it (Wi-Fi only)
};

static SvDev     svDevs[SV_MAX];
static int       svCount = 0;
static int       svView[SV_MAX];               // indices into svDevs that pass the LOW filter
static int       svViewCount = 0, svSel = 0, svTop = 0;
static bool      svHideLow = false;
static bool      svWifiOk = false;
static uint32_t  svFlashUntil = 0;
static SurvCat   svFlashCat = SV_NONE;
static uint32_t  svLogged = 0;
static lv_obj_t *svScr, *svHead, *svInfo, *svHint;
static lv_obj_t *svRowBox[SV_ROWS], *svRowBar[SV_ROWS], *svRowText[SV_ROWS];
static lv_obj_t *svDetail;

static const char *svTag(SurvCat c)
{
    switch (c) { case SV_AXON: return "AX"; case SV_FLOCK: return "FL"; case SV_CRADLE: return "CP"; default: return "SK"; }
}

static const char *svConfHex(SurvConf c)
{
    return c == SC_HIGH ? HEX_RED : (c == SC_MED ? HEX_YEL : HEX_DIM);
}

static const char *svRange(int rssi)
{
    return rssi >= SV_NEAR_RSSI ? "NEAR" : (rssi >= SV_MID_RSSI ? "MID" : "FAR");
}

static const char *svNote(SurvCat c)
{
    switch (c) {
    case SV_AXON:
        return "Axon makes police body cameras and Tasers.";
    case SV_FLOCK:
        return "Flock makes licence-plate cameras. Look for a pole camera with a solar panel.";
    case SV_CRADLE:
        return "Cellular router. Common in police cars, but also buses, kiosks and shops.";
    default:
        return "Cheap serial Bluetooth module. Normal in hobby gear; odd at a pump or ATM. Check the reader.";
    }
}

// Device names and SSIDs come off the air: keep printable ASCII and drop the recolor marker.
static void svCleanName(char *dst, size_t dstSize, const char *src)
{
    size_t k = 0;
    for (; *src && k + 1 < dstSize; src++) {
        unsigned char ch = (unsigned char)*src;
        dst[k++] = (ch < 0x20 || ch > 0x7E || ch == '#') ? '?' : (char)ch;
    }
    dst[k] = 0;
}

static void svLog(const SvDev &d)
{
    if (!sdOk) return;
    static bool dirReady = false;
    if (!dirReady) { SD.mkdir("/loot"); dirReady = true; }   // the worker appends; the dir must exist

    char when[24] = "";
    if (gpsClockValid()) {
        snprintf(when, sizeof(when), "%04u-%02u-%02u %02u:%02u:%02u",
                 instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
                 instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second());
    }
    char pos[28] = ",";
    if (fixGood()) snprintf(pos, sizeof(pos), "%.6f,%.6f", instance.gps.location.lat(), instance.gps.location.lng());

    // when,category,confidence,radio,mac,name,reason,rssi,channel,lat,lon
    char line[192];
    snprintf(line, sizeof(line), "%s,%s,%s,%s,%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%d,%u,%s",
             when, survCatName(d.cat), survConfName(d.conf), d.ble ? "BLE" : "WIFI",
             d.mac[0], d.mac[1], d.mac[2], d.mac[3], d.mac[4], d.mac[5],
             csvField(String(d.name)).c_str(), d.why, d.rssi, (unsigned)d.channel, pos);
    if (bgLogQueueLine("/loot/surv.csv", line)) svLogged++;
}

// A skimmer-module name only earns the headline when it is close; the other categories when the
// match is better than a shared chip prefix.
static bool svWorthFlash(const SvDev &d)
{
    if (d.cat == SV_SKIMMER) return d.rssi >= SV_NEAR_RSSI;
    return d.conf >= SC_MED;
}

static void svUpsert(bool ble, const uint8_t *mac, const char *name, int rssi, uint8_t channel, bool wildProbe,
                     const SurvHit &hit)
{
    uint32_t now = millis();
    for (int i = 0; i < svCount; i++) {
        SvDev &d = svDevs[i];
        if (d.ble != ble || memcmp(d.mac, mac, 6) != 0) continue;
        d.count++;
        d.lastMs = now;
        d.rssi = rssi;
        if (rssi > d.best) d.best = rssi;
        if (channel) d.channel = channel;
        if (name[0] && !d.name[0]) svCleanName(d.name, sizeof(d.name), name);
        if (wildProbe) d.probes++;
        bool wasQuiet = !svWorthFlash(d);
        bool raised = false;
        if (hit.conf > d.conf) {                 // a later frame can be better evidence than the first
            d.cat = hit.cat;
            d.conf = hit.conf;
            snprintf(d.why, sizeof(d.why), "%s", hit.why);
            raised = true;
        }
        // A shared-prefix device that keeps probing steadily behaves like a camera, not a phone.
        if (d.cat == SV_FLOCK && d.conf == SC_LOW && survSteadyProber(d.probes, now - d.firstMs)) {
            d.conf = SC_MED;
            snprintf(d.why, sizeof(d.why), "steady wildcard probes");
            raised = true;
        }
        if (raised) {
            svLog(d);
            if (wasQuiet && svWorthFlash(d)) { svFlashUntil = now + SV_FLASH_MS; svFlashCat = d.cat; }
        }
        return;
    }

    int slot;
    if (svCount < SV_MAX) {
        slot = svCount++;
    } else {
        // Full: give up the weakest match, and among equals the one heard longest ago. A new LOW
        // match never pushes out anything better than itself.
        slot = 0;
        for (int i = 1; i < svCount; i++) {
            if (svDevs[i].conf < svDevs[slot].conf ||
                (svDevs[i].conf == svDevs[slot].conf && svDevs[i].lastMs < svDevs[slot].lastMs)) slot = i;
        }
        if (svDevs[slot].conf > hit.conf) return;
    }
    SvDev &d = svDevs[slot];
    memset(&d, 0, sizeof(d));
    d.cat = hit.cat;
    d.conf = hit.conf;
    d.ble = ble;
    memcpy(d.mac, mac, 6);
    svCleanName(d.name, sizeof(d.name), name);
    snprintf(d.why, sizeof(d.why), "%s", hit.why);
    d.rssi = d.best = rssi;
    d.channel = channel;
    d.firstMs = d.lastMs = now;
    d.count = 1;
    d.probes = wildProbe ? 1 : 0;
    svLog(d);
    if (svWorthFlash(d)) { svFlashUntil = now + SV_FLASH_MS; svFlashCat = d.cat; }
}

static void svRebuildView()
{
    svViewCount = 0;
    for (int i = 0; i < svCount; i++) {
        if (svHideLow && svDevs[i].conf <= SC_LOW) continue;
        svView[svViewCount++] = i;
    }
    if (svSel >= svViewCount) svSel = svViewCount ? svViewCount - 1 : 0;
    if (svTop > svSel) svTop = svSel;
    if (svSel >= svTop + SV_ROWS) svTop = svSel - SV_ROWS + 1;
}

// How many entries of a category were heard recently enough to call nearby.
static int svActive(SurvCat c)
{
    int n = 0;
    uint32_t now = millis();
    for (int i = 0; i < svCount; i++) {
        const SvDev &d = svDevs[i];
        if (d.cat != c || now - d.lastMs > SV_ACTIVE_MS) continue;
        if (c == SV_FLOCK && d.conf <= SC_LOW) continue;   // a shared chip prefix alone is not "nearby Flock"
        n++;
    }
    return n;
}

static int svTotal(SurvCat c)
{
    int n = 0;
    for (int i = 0; i < svCount; i++) if (svDevs[i].cat == c) n++;
    return n;
}

static void svRefreshList()
{
    uint32_t now = millis();
    for (int r = 0; r < SV_ROWS; r++) {
        int v = svTop + r;
        bool used = v < svViewCount;
        if (used) {
            const SvDev &d = svDevs[svView[v]];
            bool fresh = now - d.lastMs <= SV_ACTIVE_MS;
            char label[20];
            if (d.name[0]) snprintf(label, sizeof(label), "%.14s", d.name);
            else           snprintf(label, sizeof(label), "%02X:%02X:%02X", d.mac[3], d.mac[4], d.mac[5]);
            if (fresh) lv_label_set_text_fmt(svRowText[r], "#%s %s# %s #" HEX_DIM " %d#", svConfHex(d.conf), svTag(d.cat), label, d.rssi);
            else       lv_label_set_text_fmt(svRowText[r], "#" HEX_DIM " %s %s gone#", svTag(d.cat), label);
            lv_obj_set_style_border_opa(svRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(svRowText[r], svViewCount == 0 && r == 0 ? "NOTHING YET" : "");
            lv_obj_set_style_border_opa(svRowBox[r], svViewCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && v == svSel;
        lv_obj_set_style_bg_opa(svRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(svRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void svUpdateUi()
{
    svRebuildView();

    int ax = svActive(SV_AXON), fl = svActive(SV_FLOCK), cp = svActive(SV_CRADLE), sk = svActive(SV_SKIMMER);
    if (millis() < svFlashUntil)   lv_label_set_text_fmt(svHead, "#" HEX_RED " NEW: %s#", survCatName(svFlashCat));
    else if (ax && cp)             lv_label_set_text(svHead, "#" HEX_RED " AXON + ROUTER#");
    else if (ax)                   lv_label_set_text_fmt(svHead, "#" HEX_RED " AXON NEAR %d#", ax);
    else if (fl)                   lv_label_set_text_fmt(svHead, "#" HEX_YEL " FLOCK NEAR %d#", fl);
    else if (sk)                   lv_label_set_text_fmt(svHead, "#" HEX_YEL " BT MODULE %d#", sk);
    else if (cp)                   lv_label_set_text_fmt(svHead, "#" HEX_CYAN " ROUTER %d#", cp);
    else                           lv_label_set_text(svHead, "#" HEX_GREEN " LISTENING#");

    char wifi[20];
    if (!svWifiOk)                 snprintf(wifi, sizeof(wifi), "WIFI OFF");
    else if (survSniffHopping())   snprintf(wifi, sizeof(wifi), "HOP %u", survSniffChannel());
    else                           snprintf(wifi, sizeof(wifi), "LOCK %u", survSniffChannel());
    lv_label_set_text_fmt(svInfo,
        "#" HEX_DIM " AX# %d  #" HEX_DIM " FL# %d  #" HEX_DIM " CP# %d  #" HEX_DIM " SK# %d\n"
        "#" HEX_DIM " %s#  #" HEX_DIM " LOW# %s",
        svTotal(SV_AXON), svTotal(SV_FLOCK), svTotal(SV_CRADLE), svTotal(SV_SKIMMER),
        wifi, svHideLow ? "HIDDEN" : "SHOWN");

    svRefreshList();

    if (svViewCount > 0) {
        const SvDev &d = svDevs[svView[svSel]];
        unsigned ageS = (unsigned)((millis() - d.lastMs) / 1000);
        char radio[16];
        if (d.ble) snprintf(radio, sizeof(radio), "BLE");
        else       snprintf(radio, sizeof(radio), "WIFI CH %u", (unsigned)d.channel);
        lv_label_set_text_fmt(svDetail,
            "#%s %s  %s#\n"
            "#" HEX_DIM " %s#\n%02X:%02X:%02X:%02X:%02X:%02X\n"
            "#" HEX_DIM " NAME# %s\n"
            "#" HEX_DIM " WHY# %s\n"
            "#" HEX_DIM " RSSI# %d  #" HEX_DIM " BEST# %d  %s\n"
            "#" HEX_DIM " SEEN# %ux  #" HEX_DIM " AGO# %us\n\n"
            "%s",
            svConfHex(d.conf), survCatName(d.cat), survConfName(d.conf),
            radio, d.mac[0], d.mac[1], d.mac[2], d.mac[3], d.mac[4], d.mac[5],
            d.name[0] ? d.name : "(none)", d.why,
            d.rssi, d.best, svRange(d.rssi),
            (unsigned)d.count, ageS, svNote(d.cat));
    } else {
        lv_label_set_text(svDetail,
            "#" HEX_DIM " SURVEILLANCE SCAN#\n\n"
            "Listens for Axon, Flock and Cradlepoint gear, and for BLE modules used in card skimmers.\n\n"
            "Cannot hear Bluetooth Classic skimmers or 5 GHz Wi-Fi, so a quiet list is not an all-clear. RX only.");
    }
}

void svBuildUi()
{
    svScr = themeNewScreen();
    themeAddBgLeft(svScr);

    svHead = lv_label_create(svScr);
    lv_label_set_recolor(svHead, true);
    lv_obj_set_style_text_font(svHead, &lv_font_montserrat_20, 0);
    lv_obj_align(svHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(svScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(svScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    svInfo = lv_label_create(svScr);
    lv_label_set_recolor(svInfo, true);
    lv_obj_set_style_text_font(svInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(svInfo, COL_W);
    lv_obj_align(svInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(svScr, 5, 76, COL_W - 8, 30, 26, SV_ROWS, svRowBox, svRowBar, svRowText);

    svHint = lv_label_create(svScr);
    lv_obj_set_style_text_font(svHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(svHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(svHint, "WHEEL  PRESS LOCK CH  L LOW  C CLEAR");
    lv_obj_align(svHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(svScr);

    lv_obj_t *panel = lv_obj_create(svScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    svDetail = lv_label_create(panel);
    lv_label_set_recolor(svDetail, true);
    lv_obj_set_style_text_font(svDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(svDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(svDetail, MAP_W - 20);
}

static void svClear()
{
    svCount = 0;
    svViewCount = 0;
    svSel = 0;
    svTop = 0;
    svFlashUntil = 0;
}

static void svEnter()
{
    svClear();
    svLogged = 0;
    svWifiOk = survSniffStart(0);
    bleSetPaused(false);
    lv_screen_load(svScr);
    svUpdateUi();
}

static void svLeave()
{
    bleSetPaused(true);
    survSniffStop();
}

static bool svBack() { return false; }   // one page

static void svLoop(char c, int wheel, bool press)
{
    if (wheel && svViewCount > 0) {
        svSel = ((svSel + wheel) % svViewCount + svViewCount) % svViewCount;
        if (svSel < svTop) svTop = svSel;
        if (svSel >= svTop + SV_ROWS) svTop = svSel - SV_ROWS + 1;
    }
    if (c == 'l' || c == 'L') svHideLow = !svHideLow;
    if (c == 'c' || c == 'C') svClear();
    if (press && svWifiOk) {
        // Lock onto the selected Wi-Fi device's channel so its signal updates quickly while you walk
        // toward it; press again to go back to hopping.
        if (!survSniffHopping()) {
            svWifiOk = survSniffStart(0);
        } else if (svViewCount > 0 && !svDevs[svView[svSel]].ble && svDevs[svView[svSel]].channel) {
            svWifiOk = survSniffStart(svDevs[svView[svSel]].channel);
        }
    }

    survSniffTick();

    SurvWifiEvent we;
    int drained = 0;
    while (drained < 32 && survSniffPoll(we)) {
        svUpsert(false, we.mac, we.ssid, we.rssi, we.channel, we.subtype == SURV_SUB_PROBE_REQ && !we.ssid[0], we.hit);
        drained++;
    }

    BleEvent be;
    drained = 0;
    while (drained < 32 && blePoll(be)) {
        uint8_t mac[6];
        for (int k = 0; k < 6; k++) mac[k] = be.mac[5 - k];   // the scanner hands addresses over low byte first
        SurvHit hit = survClassifyBle(mac, be.name, be.company);
        if (hit.cat != SV_NONE) svUpsert(true, mac, be.name, be.rssi, 0, false, hit);
        drained++;
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); svUpdateUi(); }
}

const App appSurvScan = {
    "SURV SCAN", "AXON / FLOCK / SKIMMERS",
    "Passive watch for surveillance gear and card skimmers: Axon body cameras and Tasers, Flock plate cameras, Cradlepoint vehicle routers, and BLE serial modules used in skimmers. Matches are hints, not proof. Receive only.",
    svEnter, svLeave, svLoop, svBack
};
