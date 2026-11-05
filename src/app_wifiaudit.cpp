// Blue-team passive Wi-Fi monitors, ported into the modular app layout. Each app's detection engine
// lives in its own module (deauthdet / probelog / rawcap / pcapsniff); this file holds the LVGL
// screens and the App table entries. Receive only - nothing here transmits.
#include "app_wifiaudit.h"
#include "app_common.h"
#include "bg_worker.h"
#include "deauthdet.h"
#include "probelog.h"
#include "rawcap.h"
#include "pcapsniff.h"
#include "pcap.h"
#include "sta_parse.h"
#include "karma_parse.h"
#include <esp_wifi.h>
#include <string.h>
#include <ctype.h>
static const uint32_t PASSIVE_MS_PER_CH = 300;   // passive dwell per channel during a scan

// ---------- Deauth detector app (blue team) ----------
// Listens in promiscuous mode for deauth/disassoc frames - the frames a deauth attack floods the air
// with - and tallies them by sender, so you can see when someone is kicking clients off nearby Wi-Fi.
// Receive only; nothing is transmitted. See deauthdet.cpp.

static const int DEAUTH_ROWS = 4;
static const int DEAUTH_MAX  = 16;        // distinct senders tracked at once
static const uint32_t DEAUTH_FLOOD_PER_MIN = 60;   // sustained frames/min that counts as a flood

struct DeauthTalker {
    uint8_t  src[6], bssid[6];
    uint32_t count;
    uint16_t lastReason;
    uint8_t  lastChannel;
    int8_t   lastRssi;
    uint32_t lastMs;
};
static DeauthTalker deauthTalkers[DEAUTH_MAX];
static int       deauthTalkerCount = 0;
static int       deauthSel = 0, deauthTop = 0;
static uint32_t  deauthTotal = 0;         // every matching frame since the app opened
static uint32_t  deauthRecent = 0;        // frames counted in the current one-second window
static uint32_t  deauthRateWinMs = 0;
static uint32_t  deauthRatePerMin = 0;    // frames/min from the last window
static uint32_t  deauthPeakRate = 0;
static bool      deauthFlood = false;
static uint32_t  deauthFloodToastMs = 0;
static lv_obj_t *deauthScr, *deauthHead, *deauthInfo, *deauthHint;
static lv_obj_t *deauthRowBox[DEAUTH_ROWS], *deauthRowBar[DEAUTH_ROWS], *deauthRowText[DEAUTH_ROWS];
static lv_obj_t *deauthDetail;

static void deauthUpsert(const DeauthEvent &ev)
{
    for (int i = 0; i < deauthTalkerCount; i++) {
        if (memcmp(deauthTalkers[i].src, ev.src, 6) == 0 && memcmp(deauthTalkers[i].bssid, ev.bssid, 6) == 0) {
            DeauthTalker &t = deauthTalkers[i];
            t.count++;
            t.lastReason = ev.reason;
            t.lastChannel = ev.channel;
            t.lastRssi = ev.rssi;
            t.lastMs = millis();
            return;
        }
    }
    int slot;
    if (deauthTalkerCount < DEAUTH_MAX) {
        slot = deauthTalkerCount++;
    } else {
        slot = 0;                                   // table full: reuse the least recently heard row
        for (int i = 1; i < deauthTalkerCount; i++)
            if (deauthTalkers[i].lastMs < deauthTalkers[slot].lastMs) slot = i;
    }
    DeauthTalker &t = deauthTalkers[slot];
    memcpy(t.src, ev.src, 6);
    memcpy(t.bssid, ev.bssid, 6);
    t.count = 1;
    t.lastReason = ev.reason;
    t.lastChannel = ev.channel;
    t.lastRssi = ev.rssi;
    t.lastMs = millis();
}

static void deauthRefreshList()
{
    for (int r = 0; r < DEAUTH_ROWS; r++) {
        int idx = deauthTop + r;
        bool used = idx < deauthTalkerCount;
        if (used) {
            const DeauthTalker &t = deauthTalkers[idx];
            lv_label_set_text_fmt(deauthRowText[r], "#" HEX_RED " %2u# %02X%02X%02X #" HEX_DIM " x%u#",
                t.lastChannel, t.src[3], t.src[4], t.src[5], (unsigned)t.count);
            lv_obj_set_style_border_opa(deauthRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(deauthRowText[r], deauthTalkerCount == 0 ? "NONE YET" : "");
            lv_obj_set_style_border_opa(deauthRowBox[r], deauthTalkerCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == deauthSel;
        lv_obj_set_style_bg_opa(deauthRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(deauthRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void deauthUpdateUi()
{
    if (deauthFlood)                lv_label_set_text(deauthHead, "#" HEX_RED " FLOOD#");
    else if (deauthHopping())       lv_label_set_text_fmt(deauthHead, "#" HEX_CYAN " HOP CH %u#", deauthChannel());
    else                            lv_label_set_text_fmt(deauthHead, "#" HEX_YEL " LOCK CH %u#", deauthChannel());

    lv_label_set_text_fmt(deauthInfo,
        "#" HEX_DIM " FRAMES# %u   #" HEX_DIM " SRC# %u\n"
        "#" HEX_DIM " NOW# %u/MIN   #" HEX_DIM " PEAK# %u",
        (unsigned)deauthTotal, (unsigned)deauthTalkerCount,
        (unsigned)deauthRatePerMin, (unsigned)deauthPeakRate);

    deauthRefreshList();

    if (deauthTalkerCount > 0 && deauthSel < deauthTalkerCount) {
        const DeauthTalker &t = deauthTalkers[deauthSel];
        uint32_t ageS = (millis() - t.lastMs) / 1000;
        lv_label_set_text_fmt(deauthDetail,
            "#" HEX_RED " DEAUTH SOURCE#\n\n"
            "#" HEX_DIM " SENDER#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " AP / BSSID#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " FRAMES# %u   #" HEX_DIM " CH# %u\n"
            "#" HEX_DIM " RSSI# %d   #" HEX_DIM " REASON# %u\n"
            "#" HEX_DIM " LAST# %us ago",
            t.src[0], t.src[1], t.src[2], t.src[3], t.src[4], t.src[5],
            t.bssid[0], t.bssid[1], t.bssid[2], t.bssid[3], t.bssid[4], t.bssid[5],
            (unsigned)t.count, t.lastChannel, t.lastRssi, t.lastReason, (unsigned)ageS);
    } else {
        lv_label_set_text(deauthDetail,
            "#" HEX_DIM " LISTENING#\n\n"
            "Watches the air for deauth and disassoc frames - the frames a deauth attack sends to kick clients off Wi-Fi.\n\n"
            "Hopping channels 1-13. Scroll to a sender and press the wheel to lock onto its channel; press again to resume hopping.\n\n"
            "Receive only - nothing is sent.");
    }
}

void deauthBuildUi()
{
    deauthScr = themeNewScreen();
    themeAddBgLeft(deauthScr);

    deauthHead = lv_label_create(deauthScr);
    lv_label_set_recolor(deauthHead, true);
    lv_obj_set_style_text_font(deauthHead, &lv_font_montserrat_20, 0);
    lv_obj_align(deauthHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(deauthScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(deauthScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    deauthInfo = lv_label_create(deauthScr);
    lv_label_set_recolor(deauthInfo, true);
    lv_obj_set_style_text_font(deauthInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(deauthInfo, COL_W);
    lv_obj_align(deauthInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(deauthScr, 5, 76, COL_W - 8, 30, 26, DEAUTH_ROWS, deauthRowBox, deauthRowBar, deauthRowText);

    deauthHint = lv_label_create(deauthScr);
    lv_obj_set_style_text_font(deauthHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(deauthHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(deauthHint, "WHEEL SCROLL   PRESS LOCK/HOP");
    lv_obj_align(deauthHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(deauthScr);

    lv_obj_t *panel = lv_obj_create(deauthScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    deauthDetail = lv_label_create(panel);
    lv_label_set_recolor(deauthDetail, true);
    lv_obj_set_style_text_font(deauthDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(deauthDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(deauthDetail, MAP_W - 20);
}

static void deauthEnter()
{
    deauthTalkerCount = 0;
    deauthSel = 0;
    deauthTop = 0;
    deauthTotal = 0;
    deauthRecent = 0;
    deauthRatePerMin = 0;
    deauthPeakRate = 0;
    deauthFlood = false;
    deauthFloodToastMs = 0;
    deauthRateWinMs = millis();
    deauthStart(0);
    lv_screen_load(deauthScr);
    deauthUpdateUi();
}

static void deauthLeave() { deauthStop(); }

static bool deauthBack() { return false; }   // one page

static void deauthLoop(char /*c*/, int wheel, bool press)
{
    if (wheel && deauthTalkerCount > 0) {
        deauthSel = ((deauthSel + wheel) % deauthTalkerCount + deauthTalkerCount) % deauthTalkerCount;
        if (deauthSel < deauthTop) deauthTop = deauthSel;
        if (deauthSel >= deauthTop + DEAUTH_ROWS) deauthTop = deauthSel - DEAUTH_ROWS + 1;
    }

    if (press) {
        if (deauthHopping()) {
            int ch = (deauthTalkerCount > 0 && deauthSel < deauthTalkerCount)
                     ? deauthTalkers[deauthSel].lastChannel : deauthChannel();
            deauthStart(ch);                       // lock to this channel
            char t[32];
            snprintf(t, sizeof(t), "#" HEX_CYAN " LOCKED CH %d#", ch);
            toast(t);
        } else {
            deauthStart(0);                        // resume hopping
            toast("#" HEX_YEL " HOPPING#");
        }
    }

    DeauthEvent ev;
    int drained = 0;
    while (drained < 64 && deauthPoll(ev)) {
        deauthUpsert(ev);
        deauthTotal++;
        deauthRecent++;
        drained++;
    }
    deauthTick();

    uint32_t now = millis();
    if (now - deauthRateWinMs >= 1000) {
        deauthRatePerMin = deauthRecent * 60;      // frames/min extrapolated from the last second
        if (deauthRatePerMin > deauthPeakRate) deauthPeakRate = deauthRatePerMin;
        deauthFlood = deauthRatePerMin >= DEAUTH_FLOOD_PER_MIN;
        deauthRecent = 0;
        deauthRateWinMs = now;
        if (deauthFlood && now - deauthFloodToastMs > 5000) {
            deauthFloodToastMs = now;
            toast("#" HEX_RED " DEAUTH FLOOD#");
        }
    }

    static uint32_t lastUi = 0;
    if (now - lastUi > 400) { lastUi = now; deauthUpdateUi(); }
}

// ---------- Probe-request logger app (recon / monitoring) ----------
// Captures probe-request frames in promiscuous mode and tallies them by client + requested SSID, so you
// can see which devices are nearby and what networks they are hunting for. New pairs are appended to
// /loot/probes.csv. Receive only. See probelog.cpp.

static const int PROBE_ROWS = 4;
static const int PROBE_MAX  = 24;

struct ProbeClient {
    uint8_t  mac[6];
    char     ssid[33];     // "" = a broadcast probe (asking for any network)
    uint32_t count;
    int8_t   lastRssi;
    uint8_t  lastChannel;
    uint32_t lastMs;
};
static ProbeClient probeList[PROBE_MAX];
static int       probeCount = 0;
static int       probeSel = 0, probeTop = 0;
static uint32_t  probeTotal = 0;
static uint32_t  probeLogged = 0;      // client+SSID pairs written to the SD log
static lv_obj_t *probeScr, *probeHead, *probeInfo, *probeHint;
static lv_obj_t *probeRowBox[PROBE_ROWS], *probeRowBar[PROBE_ROWS], *probeRowText[PROBE_ROWS];
static lv_obj_t *probeDetail;

static void probeSdLog(const ProbeClient &c)
{
    if (!sdOk) return;
    static bool dirReady = false;
    if (!dirReady) { SD.mkdir("/loot"); dirReady = true; }   // worker appends; the dir must already exist
    char line[96];
    snprintf(line, sizeof(line), "%02X:%02X:%02X:%02X:%02X:%02X,%s,%lu",
             c.mac[0], c.mac[1], c.mac[2], c.mac[3], c.mac[4], c.mac[5],
             c.ssid[0] ? c.ssid : "(broadcast)", (unsigned long)millis());
    // Hand the line to the Core-0 batch logger instead of open/write/close on the UI core every frame.
    if (bgLogQueueLine("/loot/probes.csv", line)) probeLogged++;
}

static void probeUpsert(const ProbeEvent &ev)
{
    const char *ss = ev.hasSsid ? ev.ssid : "";
    for (int i = 0; i < probeCount; i++) {
        if (memcmp(probeList[i].mac, ev.mac, 6) == 0 && strcmp(probeList[i].ssid, ss) == 0) {
            ProbeClient &c = probeList[i];
            c.count++;
            c.lastRssi = ev.rssi;
            c.lastChannel = ev.channel;
            c.lastMs = millis();
            return;
        }
    }
    int slot;
    if (probeCount < PROBE_MAX) {
        slot = probeCount++;
    } else {
        slot = 0;                                   // table full: reuse the least recently heard row
        for (int i = 1; i < probeCount; i++)
            if (probeList[i].lastMs < probeList[slot].lastMs) slot = i;
    }
    ProbeClient &c = probeList[slot];
    memcpy(c.mac, ev.mac, 6);
    snprintf(c.ssid, sizeof(c.ssid), "%s", ss);
    c.count = 1;
    c.lastRssi = ev.rssi;
    c.lastChannel = ev.channel;
    c.lastMs = millis();
    probeSdLog(c);                                  // a newly seen client+SSID pair: record it
}

static void probeRefreshList()
{
    for (int r = 0; r < PROBE_ROWS; r++) {
        int idx = probeTop + r;
        bool used = idx < probeCount;
        if (used) {
            const ProbeClient &c = probeList[idx];
            lv_label_set_text_fmt(probeRowText[r], "#" HEX_CYAN " %02X%02X# %s #" HEX_DIM " x%u#",
                c.mac[4], c.mac[5], c.ssid[0] ? c.ssid : "(bcast)", (unsigned)c.count);
            lv_obj_set_style_border_opa(probeRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(probeRowText[r], probeCount == 0 ? "NONE YET" : "");
            lv_obj_set_style_border_opa(probeRowBox[r], probeCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == probeSel;
        lv_obj_set_style_bg_opa(probeRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(probeRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void probeUpdateUi()
{
    if (probeHopping()) lv_label_set_text_fmt(probeHead, "#" HEX_CYAN " HOP CH %u#", probeChannel());
    else                lv_label_set_text_fmt(probeHead, "#" HEX_YEL " LOCK CH %u#", probeChannel());

    lv_label_set_text_fmt(probeInfo,
        "#" HEX_DIM " PROBES# %u   #" HEX_DIM " SEEN# %u\n"
        "#" HEX_DIM " LOGGED# %u %s",
        (unsigned)probeTotal, (unsigned)probeCount,
        (unsigned)probeLogged, sdOk ? "" : "(NO SD)");

    probeRefreshList();

    if (probeCount > 0 && probeSel < probeCount) {
        const ProbeClient &c = probeList[probeSel];
        uint32_t ageS = (millis() - c.lastMs) / 1000;
        lv_label_set_text_fmt(probeDetail,
            "#" HEX_CYAN " PROBE REQUEST#\n\n"
            "#" HEX_DIM " CLIENT#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " LOOKING FOR#\n%s\n\n"
            "#" HEX_DIM " COUNT# %u   #" HEX_DIM " CH# %u\n"
            "#" HEX_DIM " RSSI# %d   #" HEX_DIM " LAST# %us ago",
            c.mac[0], c.mac[1], c.mac[2], c.mac[3], c.mac[4], c.mac[5],
            c.ssid[0] ? c.ssid : "(broadcast - any network)",
            (unsigned)c.count, c.lastChannel, c.lastRssi, (unsigned)ageS);
    } else {
        lv_label_set_text(probeDetail,
            "#" HEX_DIM " LISTENING#\n\n"
            "Captures probe requests - the frames devices send looking for networks they know.\n\n"
            "A named SSID is a network that client has joined before. Broadcast probes ask for any network.\n\n"
            "New client+SSID pairs save to /loot/probes.csv. Receive only.");
    }
}

void probeBuildUi()
{
    probeScr = themeNewScreen();
    themeAddBgLeft(probeScr);

    probeHead = lv_label_create(probeScr);
    lv_label_set_recolor(probeHead, true);
    lv_obj_set_style_text_font(probeHead, &lv_font_montserrat_20, 0);
    lv_obj_align(probeHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(probeScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(probeScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    probeInfo = lv_label_create(probeScr);
    lv_label_set_recolor(probeInfo, true);
    lv_obj_set_style_text_font(probeInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(probeInfo, COL_W);
    lv_obj_align(probeInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(probeScr, 5, 76, COL_W - 8, 30, 26, PROBE_ROWS, probeRowBox, probeRowBar, probeRowText);

    probeHint = lv_label_create(probeScr);
    lv_obj_set_style_text_font(probeHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(probeHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(probeHint, "WHEEL SCROLL   PRESS LOCK/HOP");
    lv_obj_align(probeHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(probeScr);

    lv_obj_t *panel = lv_obj_create(probeScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    probeDetail = lv_label_create(panel);
    lv_label_set_recolor(probeDetail, true);
    lv_obj_set_style_text_font(probeDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(probeDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(probeDetail, MAP_W - 20);
}

static void probeEnter()
{
    probeCount = 0;
    probeSel = 0;
    probeTop = 0;
    probeTotal = 0;
    probeLogged = 0;
    probeStart(0);
    lv_screen_load(probeScr);
    probeUpdateUi();
}

static void probeLeave() { probeStop(); }

static bool probeBack() { return false; }   // one page

static void probeLoop(char /*c*/, int wheel, bool press)
{
    if (wheel && probeCount > 0) {
        probeSel = ((probeSel + wheel) % probeCount + probeCount) % probeCount;
        if (probeSel < probeTop) probeTop = probeSel;
        if (probeSel >= probeTop + PROBE_ROWS) probeTop = probeSel - PROBE_ROWS + 1;
    }

    if (press) {
        if (probeHopping()) {
            int ch = (probeCount > 0 && probeSel < probeCount) ? probeList[probeSel].lastChannel : probeChannel();
            probeStart(ch);
            char t[32];
            snprintf(t, sizeof(t), "#" HEX_CYAN " LOCKED CH %d#", ch);
            toast(t);
        } else {
            probeStart(0);
            toast("#" HEX_YEL " HOPPING#");
        }
    }

    ProbeEvent ev;
    int drained = 0;
    while (drained < 64 && probePoll(ev)) {
        probeUpsert(ev);
        probeTotal++;
        drained++;
    }
    probeTick();

    static uint32_t lastUi = 0;
    uint32_t now = millis();
    if (now - lastUi > 400) { lastUi = now; probeUpdateUi(); }
}

// ---------- New-device watch app (blue team) ----------
// Learns the access points normally present (LEARN), then flags any new BSSID that shows up afterwards
// (WATCH) - a change detector for your own airspace. Wi-Fi scan based; receive only.

static const int NDW_ROWS     = 4;
static const int NDW_BASE_MAX = 128;   // BSSIDs remembered as "known"
static const int NDW_NEW_MAX  = 20;    // new-device alerts tracked

struct NdwDev { uint8_t bssid[6]; char ssid[33]; int8_t rssi; uint8_t channel; uint32_t firstMs; };
static uint8_t   ndwBase[NDW_BASE_MAX][6];
static int       ndwBaseCount = 0;
static NdwDev    ndwNew[NDW_NEW_MAX];
static int       ndwNewCount = 0;
static bool      ndwLearning = true;   // true: building the baseline; false: watching for new ones
static bool      ndwScanning = false;
static int       ndwSel = 0, ndwTop = 0;
static uint32_t  ndwScans = 0;
static lv_obj_t *ndwScr, *ndwHead, *ndwInfo, *ndwHint;
static lv_obj_t *ndwRowBox[NDW_ROWS], *ndwRowBar[NDW_ROWS], *ndwRowText[NDW_ROWS];
static lv_obj_t *ndwDetail;

static bool ndwKnown(const uint8_t *b)
{
    for (int i = 0; i < ndwBaseCount; i++) if (memcmp(ndwBase[i], b, 6) == 0) return true;
    return false;
}
static void ndwAddBase(const uint8_t *b)
{
    if (ndwKnown(b)) return;
    if (ndwBaseCount < NDW_BASE_MAX) memcpy(ndwBase[ndwBaseCount++], b, 6);
}
static bool ndwNewHas(const uint8_t *b)
{
    for (int i = 0; i < ndwNewCount; i++) if (memcmp(ndwNew[i].bssid, b, 6) == 0) return true;
    return false;
}

static void ndwHandleScanResult()
{
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    ndwScanning = false;
    ndwScans++;
    for (int i = 0; i < n; i++) {
        uint8_t *b = WiFi.BSSID(i);
        if (!b) continue;
        if (ndwLearning) { ndwAddBase(b); continue; }
        if (ndwKnown(b) || ndwNewHas(b)) continue;
        int slot;
        if (ndwNewCount < NDW_NEW_MAX) {
            slot = ndwNewCount++;
        } else {
            slot = 0;
            for (int j = 1; j < ndwNewCount; j++) if (ndwNew[j].firstMs < ndwNew[slot].firstMs) slot = j;
        }
        NdwDev &d = ndwNew[slot];
        memcpy(d.bssid, b, 6);
        String s = WiFi.SSID(i);
        snprintf(d.ssid, sizeof(d.ssid), "%s", s.length() ? uiSafe(s).c_str() : "(hidden)");
        d.rssi = WiFi.RSSI(i);
        d.channel = WiFi.channel(i);
        d.firstMs = millis();
        toast("#" HEX_YEL " NEW DEVICE#");
    }
    WiFi.scanDelete();
}

static void ndwRefreshList()
{
    for (int r = 0; r < NDW_ROWS; r++) {
        int idx = ndwTop + r;
        bool used = idx < ndwNewCount;
        if (used) {
            const NdwDev &d = ndwNew[idx];
            lv_label_set_text_fmt(ndwRowText[r], "#" HEX_YEL " %2u# %02X%02X %s",
                d.channel, d.bssid[4], d.bssid[5], d.ssid);
            lv_obj_set_style_border_opa(ndwRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            const char *empty = ndwLearning ? "LEARNING..." : (ndwNewCount == 0 ? "NONE NEW" : "");
            lv_label_set_text(ndwRowText[r], r == 0 ? empty : "");
            lv_obj_set_style_border_opa(ndwRowBox[r], r == 0 && ndwNewCount == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == ndwSel;
        lv_obj_set_style_bg_opa(ndwRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(ndwRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void ndwUpdateUi()
{
    if (ndwLearning)            lv_label_set_text_fmt(ndwHead, "#" HEX_CYAN " LEARN %u#", (unsigned)ndwBaseCount);
    else if (ndwNewCount > 0)   lv_label_set_text_fmt(ndwHead, "#" HEX_RED " NEW %u#", (unsigned)ndwNewCount);
    else                        lv_label_set_text(ndwHead, "#" HEX_GREEN " WATCH#");

    lv_label_set_text_fmt(ndwInfo,
        "#" HEX_DIM " MODE# %s   #" HEX_DIM " SCANS# %u\n"
        "#" HEX_DIM " KNOWN# %u   #" HEX_DIM " NEW# %u",
        ndwLearning ? "LEARN" : "WATCH", (unsigned)ndwScans,
        (unsigned)ndwBaseCount, (unsigned)ndwNewCount);

    ndwRefreshList();

    if (!ndwLearning && ndwNewCount > 0 && ndwSel < ndwNewCount) {
        const NdwDev &d = ndwNew[ndwSel];
        uint32_t ageS = (millis() - d.firstMs) / 1000;
        lv_label_set_text_fmt(ndwDetail,
            "#" HEX_RED " NEW DEVICE#\n\n"
            "#" HEX_DIM " SSID#\n%s\n\n"
            "#" HEX_DIM " BSSID#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " CH# %u   #" HEX_DIM " RSSI# %d\n"
            "#" HEX_DIM " SEEN# %us ago",
            d.ssid, d.bssid[0], d.bssid[1], d.bssid[2], d.bssid[3], d.bssid[4], d.bssid[5],
            d.channel, d.rssi, (unsigned)ageS);
    } else {
        lv_label_set_text(ndwDetail,
            "#" HEX_DIM " CHANGE DETECTOR#\n\n"
            "LEARN builds a baseline of the access points around you. Press the wheel to lock it and switch to WATCH.\n\n"
            "WATCH flags any BSSID that wasn't in the baseline. Press again to fold the new ones in and keep learning.\n\n"
            "R resets. Receive only.");
    }
}

void ndwBuildUi()
{
    ndwScr = themeNewScreen();
    themeAddBgLeft(ndwScr);

    ndwHead = lv_label_create(ndwScr);
    lv_label_set_recolor(ndwHead, true);
    lv_obj_set_style_text_font(ndwHead, &lv_font_montserrat_20, 0);
    lv_obj_align(ndwHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(ndwScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(ndwScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    ndwInfo = lv_label_create(ndwScr);
    lv_label_set_recolor(ndwInfo, true);
    lv_obj_set_style_text_font(ndwInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(ndwInfo, COL_W);
    lv_obj_align(ndwInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(ndwScr, 5, 76, COL_W - 8, 30, 26, NDW_ROWS, ndwRowBox, ndwRowBar, ndwRowText);

    ndwHint = lv_label_create(ndwScr);
    lv_obj_set_style_text_font(ndwHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(ndwHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(ndwHint, "WHEEL SCROLL   PRESS MODE   R RESET");
    lv_obj_align(ndwHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(ndwScr);

    lv_obj_t *panel = lv_obj_create(ndwScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    ndwDetail = lv_label_create(panel);
    lv_label_set_recolor(ndwDetail, true);
    lv_obj_set_style_text_font(ndwDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(ndwDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(ndwDetail, MAP_W - 20);
}

static void ndwEnter()
{
    ndwBaseCount = 0;
    ndwNewCount = 0;
    ndwLearning = true;
    ndwSel = 0;
    ndwTop = 0;
    ndwScans = 0;
    lv_screen_load(ndwScr);
    ndwUpdateUi();
}

static void ndwLeave()
{
    if (ndwScanning) { WiFi.scanDelete(); ndwScanning = false; }
}

static bool ndwBack() { return false; }   // one page

static void ndwLoop(char c, int wheel, bool press)
{
    if (wheel && ndwNewCount > 0) {
        ndwSel = ((ndwSel + wheel) % ndwNewCount + ndwNewCount) % ndwNewCount;
        if (ndwSel < ndwTop) ndwTop = ndwSel;
        if (ndwSel >= ndwTop + NDW_ROWS) ndwTop = ndwSel - NDW_ROWS + 1;
    }

    if (press) {
        if (ndwLearning) {
            ndwLearning = false;                       // lock the baseline, start watching
            toast("#" HEX_GREEN " WATCHING#");
        } else {
            for (int i = 0; i < ndwNewCount; i++) ndwAddBase(ndwNew[i].bssid);   // accept the new ones
            ndwNewCount = 0;
            ndwSel = ndwTop = 0;
            ndwLearning = true;
            toast("#" HEX_CYAN " LEARNING#");
        }
    }
    if (c == 'r' || c == 'R') {
        ndwBaseCount = 0;
        ndwNewCount = 0;
        ndwSel = ndwTop = 0;
        ndwLearning = true;
        toast("#" HEX_YEL " RESET#");
    }

    if (!isWifiScanningActive()) {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
        ndwScanning = true;
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); ndwUpdateUi(); }
}

// ---------- PCAP Sniffer app (blue team) ----------
// Captures 802.11 management frames in promiscuous mode and writes them to an SD .pcap file for
// Wireshark / hcxpcapngtool. Receive only. See pcapsniff.cpp and pcap.h.

static File      psFile;
static bool      psActive = false;
static uint32_t  psFrames = 0, psBytes = 0;
static char      psName[32];
static lv_obj_t *psScr, *psHead, *psInfo, *psHint, *psDetail;

static void psOpenFile()
{
    psActive = false;
    psFrames = 0;
    psBytes = 0;
    if (!sdOk) return;
    SD.mkdir("/loot");
    for (int i = 1; i < 10000; i++) {
        snprintf(psName, sizeof(psName), "/loot/cap-%04d.pcap", i);
        if (!SD.exists(psName)) break;
    }
    psFile = SD.open(psName, FILE_WRITE);
    if (!psFile) return;
    uint8_t g[PCAP_GLOBAL_LEN];
    pcapGlobalHeader(g, PCAP_SNAP, PCAP_DLT_IEEE802_11);
    psFile.write(g, PCAP_GLOBAL_LEN);
    psActive = true;
}

static void psUpdateUi()
{
    if (!psActive)              lv_label_set_text(psHead, "#" HEX_RED " NO SD#");
    else if (pcapHopping())     lv_label_set_text_fmt(psHead, "#" HEX_CYAN " HOP CH %u#", pcapChannel());
    else                        lv_label_set_text_fmt(psHead, "#" HEX_YEL " LOCK CH %u#", pcapChannel());

    lv_label_set_text_fmt(psInfo,
        "#" HEX_DIM " FRAMES# %u   #" HEX_DIM " KB# %u\n#" HEX_DIM " DROPPED# %u",
        (unsigned)psFrames, (unsigned)(psBytes / 1024), (unsigned)pcapDropped());

    if (psActive)
        lv_label_set_text_fmt(psDetail,
            "#" HEX_CYAN " CAPTURING#\n\n#" HEX_DIM " FILE#\n%s\n\n"
            "Management frames to SD, snap %u bytes.\n\n"
            "Press to lock the channel; press again to hop 1-13.\n\nReceive only.",
            psName, (unsigned)PCAP_SNAP);
    else
        lv_label_set_text(psDetail, "#" HEX_RED " NO SD CARD#\n\nInsert an SD card to capture to /loot/cap-NNNN.pcap, then re-open this app.");
}

void psBuildUi()
{
    psScr = themeNewScreen();
    themeAddBgLeft(psScr);

    psHead = lv_label_create(psScr);
    lv_label_set_recolor(psHead, true);
    lv_obj_set_style_text_font(psHead, &lv_font_montserrat_20, 0);
    lv_obj_align(psHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(psScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(psScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    psInfo = lv_label_create(psScr);
    lv_label_set_recolor(psInfo, true);
    lv_obj_set_style_text_font(psInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(psInfo, COL_W);
    lv_obj_align(psInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    psHint = lv_label_create(psScr);
    lv_obj_set_style_text_font(psHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(psHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(psHint, "PRESS LOCK/HOP   BACK STOP");
    lv_obj_align(psHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(psScr);

    lv_obj_t *panel = lv_obj_create(psScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    psDetail = lv_label_create(panel);
    lv_label_set_recolor(psDetail, true);
    lv_obj_set_style_text_font(psDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(psDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(psDetail, MAP_W - 20);
}

static void psEnter()
{
    psOpenFile();
    if (psActive) pcapStart(0);
    lv_screen_load(psScr);
    psUpdateUi();
}

static void psLeave()
{
    pcapStop();
    if (psFile) { psFile.flush(); psFile.close(); }
    psActive = false;
}

static bool psBack() { return false; }

static void psLoop(char /*c*/, int /*wheel*/, bool press)
{
    if (!psActive) { psUpdateUi(); return; }

    if (press) {
        if (pcapHopping()) {
            pcapStart(pcapChannel());
            char t[32];
            snprintf(t, sizeof(t), "#" HEX_CYAN " LOCKED CH %u#", pcapChannel());
            toast(t);
        } else {
            pcapStart(0);
            toast("#" HEX_YEL " HOPPING#");
        }
    }

    PcapFrame f;
    int drained = 0;
    while (drained < 32 && pcapPoll(f)) {
        uint8_t h[PCAP_RECORD_LEN];
        uint32_t ms = millis();
        pcapRecordHeader(h, ms / 1000, (ms % 1000) * 1000, f.len, f.origLen);
        psFile.write(h, PCAP_RECORD_LEN);
        psFile.write(f.raw, f.len);
        psFrames++;
        psBytes += f.len + PCAP_RECORD_LEN;
        drained++;
    }
    pcapTick();

    static uint32_t lastFlush = 0, lastUi = 0;
    uint32_t now = millis();
    if (now - lastFlush > 1000) { lastFlush = now; psFile.flush(); }
    if (now - lastUi > 400) { lastUi = now; psUpdateUi(); }
}

// ---------- Beacon Anomaly app (blue team) ----------
// Watches nearby Wi-Fi for the signature of a beacon flood: a sudden crowd of access points, and many
// brand-new SSIDs appearing scan after scan. Wi-Fi scan based; receive only.

static const int      BA_FLOOD_APS = 40;   // this many APs in one scan looks like a flood
static const int      BA_FLOOD_NEW = 20;   // this many brand-new SSIDs in one scan looks like a flood
static uint32_t       baSeen[512];
static int            baSeenCount = 0;
static bool           baScanning = false;
static int            baLastCount = 0, baNewLast = 0, baPeakAps = 0;
static uint32_t       baScans = 0;
static bool           baFlood = false;
static uint32_t       baFloodToastMs = 0;
static lv_obj_t      *baScr, *baHead, *baInfo, *baHint, *baDetail;

static uint32_t baHash(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h ? h : 1;
}
static bool baSeenHas(uint32_t h)
{
    for (int i = 0; i < baSeenCount; i++) if (baSeen[i] == h) return true;
    return false;
}

static void baHandleScanResult()
{
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    baScanning = false;
    baScans++;
    int newCount = 0;
    for (int i = 0; i < n; i++) {
        String s = WiFi.SSID(i);
        if (!s.length()) continue;
        uint32_t h = baHash(uiSafe(s).c_str());
        if (baSeenHas(h)) continue;
        newCount++;
        if (baSeenCount < (int)(sizeof(baSeen) / sizeof(baSeen[0]))) baSeen[baSeenCount++] = h;
    }
    baLastCount = n > 0 ? n : 0;
    baNewLast = newCount;
    if (baLastCount > baPeakAps) baPeakAps = baLastCount;
    baFlood = baLastCount >= BA_FLOOD_APS || baNewLast >= BA_FLOOD_NEW;
    WiFi.scanDelete();
    if (baFlood && millis() - baFloodToastMs > 5000) {
        baFloodToastMs = millis();
        toast("#" HEX_RED " BEACON FLOOD#");
    }
}

static void baUpdateUi()
{
    lv_label_set_text(baHead, baFlood ? "#" HEX_RED " FLOOD#" : "#" HEX_GREEN " NORMAL#");
    lv_label_set_text_fmt(baInfo,
        "#" HEX_DIM " APS NOW# %u   #" HEX_DIM " PEAK# %u\n#" HEX_DIM " NEW/SCAN# %u   #" HEX_DIM " SCANS# %u",
        (unsigned)baLastCount, (unsigned)baPeakAps, (unsigned)baNewLast, (unsigned)baScans);
    lv_label_set_text_fmt(baDetail,
        "#%s %s#\n\n"
        "Flags a beacon flood by two signs:\n- over %u APs in one scan\n- over %u brand-new SSIDs in one scan\n\n"
        "#" HEX_DIM " SEEN SSIDS# %u\n\nReceive only.",
        baFlood ? HEX_RED : HEX_GREEN, baFlood ? "LIKELY FLOOD" : "LOOKS NORMAL",
        (unsigned)BA_FLOOD_APS, (unsigned)BA_FLOOD_NEW, (unsigned)baSeenCount);
}

void baBuildUi()
{
    baScr = themeNewScreen();
    themeAddBgLeft(baScr);

    baHead = lv_label_create(baScr);
    lv_label_set_recolor(baHead, true);
    lv_obj_set_style_text_font(baHead, &lv_font_montserrat_20, 0);
    lv_obj_align(baHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(baScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(baScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    baInfo = lv_label_create(baScr);
    lv_label_set_recolor(baInfo, true);
    lv_obj_set_style_text_font(baInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(baInfo, COL_W);
    lv_obj_align(baInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    baHint = lv_label_create(baScr);
    lv_obj_set_style_text_font(baHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(baHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(baHint, "WATCHING   BACK EXIT");
    lv_obj_align(baHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(baScr);

    lv_obj_t *panel = lv_obj_create(baScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    baDetail = lv_label_create(panel);
    lv_label_set_recolor(baDetail, true);
    lv_obj_set_style_text_font(baDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(baDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(baDetail, MAP_W - 20);
}

static void baEnter()
{
    baSeenCount = 0;
    baLastCount = 0;
    baNewLast = 0;
    baPeakAps = 0;
    baScans = 0;
    baFlood = false;
    lv_screen_load(baScr);
    baUpdateUi();
}

static void baLeave()
{
    if (baScanning) { WiFi.scanDelete(); baScanning = false; }
}

static bool baBack() { return false; }

static void baLoop(char /*c*/, int /*wheel*/, bool /*press*/)
{
    if (!isWifiScanningActive()) {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
        baScanning = true;
    }
    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); baUpdateUi(); }
}

// ---------- Station List app (blue team) ----------
// Passive map of which client is associated to which AP, read from the address fields of data frames
// in promiscuous mode. Receive only. Shared capture in rawcap.cpp, parsing in sta_parse.h.

static const int SL_ROWS = 4;
static const int SL_MAX  = 32;
struct SlSta { uint8_t client[6], bssid[6]; uint32_t count; uint8_t channel; uint32_t lastMs; };
static SlSta     slList[SL_MAX];
static int       slCount = 0, slSel = 0, slTop = 0;
static lv_obj_t *slScr, *slHead, *slInfo, *slHint;
static lv_obj_t *slRowBox[SL_ROWS], *slRowBar[SL_ROWS], *slRowText[SL_ROWS];
static lv_obj_t *slDetail;

static void slUpsert(const StaInfo &s, uint8_t ch)
{
    for (int i = 0; i < slCount; i++) {
        if (memcmp(slList[i].client, s.client, 6) == 0) {
            memcpy(slList[i].bssid, s.bssid, 6);
            slList[i].count++;
            slList[i].channel = ch;
            slList[i].lastMs = millis();
            return;
        }
    }
    int slot;
    if (slCount < SL_MAX) slot = slCount++;
    else { slot = 0; for (int i = 1; i < slCount; i++) if (slList[i].lastMs < slList[slot].lastMs) slot = i; }
    SlSta &t = slList[slot];
    memcpy(t.client, s.client, 6); memcpy(t.bssid, s.bssid, 6);
    t.count = 1; t.channel = ch; t.lastMs = millis();
}

static void slRefreshList()
{
    for (int r = 0; r < SL_ROWS; r++) {
        int idx = slTop + r;
        bool used = idx < slCount;
        if (used) {
            const SlSta &t = slList[idx];
            lv_label_set_text_fmt(slRowText[r], "#" HEX_CYAN " %02X%02X# >#" HEX_DIM " %02X%02X# x%u",
                t.client[4], t.client[5], t.bssid[4], t.bssid[5], (unsigned)t.count);
            lv_obj_set_style_border_opa(slRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(slRowText[r], slCount == 0 ? "NONE YET" : "");
            lv_obj_set_style_border_opa(slRowBox[r], slCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == slSel;
        lv_obj_set_style_bg_opa(slRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(slRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void slUpdateUi()
{
    if (rawcapHopping()) lv_label_set_text_fmt(slHead, "#" HEX_CYAN " HOP CH %u#", rawcapChannel());
    else                 lv_label_set_text_fmt(slHead, "#" HEX_YEL " LOCK CH %u#", rawcapChannel());
    lv_label_set_text_fmt(slInfo, "#" HEX_DIM " STATIONS# %u", (unsigned)slCount);
    slRefreshList();
    if (slCount > 0 && slSel < slCount) {
        const SlSta &t = slList[slSel];
        uint32_t ageS = (millis() - t.lastMs) / 1000;
        lv_label_set_text_fmt(slDetail,
            "#" HEX_CYAN " STATION#\n\n#" HEX_DIM " CLIENT#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " ON AP#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n#" HEX_DIM " CH# %u   #" HEX_DIM " FRAMES# %u\n#" HEX_DIM " LAST# %us ago",
            t.client[0],t.client[1],t.client[2],t.client[3],t.client[4],t.client[5],
            t.bssid[0],t.bssid[1],t.bssid[2],t.bssid[3],t.bssid[4],t.bssid[5],
            t.channel, (unsigned)t.count, (unsigned)ageS);
    } else {
        lv_label_set_text(slDetail,
            "#" HEX_DIM " WHO IS ON WHAT#\n\nLists client devices and the AP each is talking to, from data frames.\n\n"
            "Press to lock the channel; press again to hop 1-13. Receive only.");
    }
}

void slBuildUi()
{
    slScr = themeNewScreen();
    themeAddBgLeft(slScr);
    slHead = lv_label_create(slScr);
    lv_label_set_recolor(slHead, true);
    lv_obj_set_style_text_font(slHead, &lv_font_montserrat_20, 0);
    lv_obj_align(slHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(slScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(slScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);
    slInfo = lv_label_create(slScr);
    lv_label_set_recolor(slInfo, true);
    lv_obj_set_style_text_font(slInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(slInfo, COL_W);
    lv_obj_align(slInfo, LV_ALIGN_TOP_LEFT, 5, 38);
    themeRowList(slScr, 5, 76, COL_W - 8, 30, 26, SL_ROWS, slRowBox, slRowBar, slRowText);
    slHint = lv_label_create(slScr);
    lv_obj_set_style_text_font(slHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(slHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(slHint, "WHEEL SCROLL   PRESS LOCK/HOP");
    lv_obj_align(slHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);
    themeDivider(slScr);
    lv_obj_t *panel = lv_obj_create(slScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    slDetail = lv_label_create(panel);
    lv_label_set_recolor(slDetail, true);
    lv_obj_set_style_text_font(slDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(slDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(slDetail, MAP_W - 20);
}

static void slEnter() { slCount = 0; slSel = 0; slTop = 0; rawcapStart(WIFI_PROMIS_FILTER_MASK_DATA, 0); lv_screen_load(slScr); slUpdateUi(); }
static void slLeave() { rawcapStop(); }
static bool slBack() { return false; }

static void slLoop(char /*c*/, int wheel, bool press)
{
    if (wheel && slCount > 0) {
        slSel = ((slSel + wheel) % slCount + slCount) % slCount;
        if (slSel < slTop) slTop = slSel;
        if (slSel >= slTop + SL_ROWS) slTop = slSel - SL_ROWS + 1;
    }
    if (press) {
        if (rawcapHopping()) { rawcapStart(WIFI_PROMIS_FILTER_MASK_DATA, rawcapChannel()); toast("#" HEX_CYAN " LOCKED#"); }
        else                 { rawcapStart(WIFI_PROMIS_FILTER_MASK_DATA, 0); toast("#" HEX_YEL " HOPPING#"); }
    }
    RawFrame f;
    int drained = 0;
    while (drained < 48 && rawcapPoll(f)) { StaInfo s = staParse(f.raw, f.len); if (s.valid) slUpsert(s, f.channel); drained++; }
    rawcapTick();
    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); slUpdateUi(); }
}

// ---------- Karma Detect app (blue team) ----------
// Flags an AP that answers probe requests for many different SSIDs - the signature of a karma / Wi-Fi
// Pineapple style evil AP that pretends to be whatever network a client is looking for. Receive only.
// Shared capture in rawcap.cpp, parsing in karma_parse.h.

static const int KD_ROWS = 4;
static const int KD_MAX  = 16;
static const int KD_SSH  = 12;
static const int KARMA_THRESH = 4;
struct KdAp { uint8_t bssid[6]; uint32_t ssidHash[KD_SSH]; int ssidCount; char lastSsid[33]; uint32_t lastMs; };
static KdAp      kdList[KD_MAX];
static int       kdCount = 0, kdSel = 0, kdTop = 0;
static lv_obj_t *kdScr, *kdHead, *kdInfo, *kdHint;
static lv_obj_t *kdRowBox[KD_ROWS], *kdRowBar[KD_ROWS], *kdRowText[KD_ROWS];
static lv_obj_t *kdDetail;

static uint32_t kdHash(const char *s) { uint32_t h = 2166136261u; while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; } return h ? h : 1; }

static void kdUpsert(const ProbeResp &r)
{
    if (r.ssid[0] == 0) return;                     // wildcard response tells us nothing
    uint32_t h = kdHash(r.ssid);
    int idx = -1;
    for (int i = 0; i < kdCount; i++) if (memcmp(kdList[i].bssid, r.bssid, 6) == 0) { idx = i; break; }
    if (idx < 0) {
        if (kdCount < KD_MAX) idx = kdCount++;
        else { idx = 0; for (int i = 1; i < kdCount; i++) if (kdList[i].lastMs < kdList[idx].lastMs) idx = i; }
        memset(&kdList[idx], 0, sizeof(KdAp));
        memcpy(kdList[idx].bssid, r.bssid, 6);
    }
    KdAp &a = kdList[idx];
    bool seen = false;
    for (int i = 0; i < a.ssidCount && i < KD_SSH; i++) if (a.ssidHash[i] == h) { seen = true; break; }
    if (!seen && a.ssidCount < KD_SSH) a.ssidHash[a.ssidCount++] = h;
    snprintf(a.lastSsid, sizeof(a.lastSsid), "%s", r.ssid);
    a.lastMs = millis();
}

static int kdFlagged()
{
    int c = 0;
    for (int i = 0; i < kdCount; i++) if (kdList[i].ssidCount >= KARMA_THRESH) c++;
    return c;
}

static void kdRefreshList()
{
    for (int r = 0; r < KD_ROWS; r++) {
        int idx = kdTop + r;
        bool used = idx < kdCount;
        if (used) {
            const KdAp &a = kdList[idx];
            bool bad = a.ssidCount >= KARMA_THRESH;
            lv_label_set_text_fmt(kdRowText[r], "#%s %02X%02X# %d SSIDs",
                bad ? HEX_RED : HEX_CYAN, a.bssid[4], a.bssid[5], a.ssidCount);
            lv_obj_set_style_border_opa(kdRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(kdRowText[r], kdCount == 0 ? "NONE YET" : "");
            lv_obj_set_style_border_opa(kdRowBox[r], kdCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == kdSel;
        lv_obj_set_style_bg_opa(kdRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(kdRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void kdUpdateUi()
{
    int bad = kdFlagged();
    if (bad > 0) lv_label_set_text_fmt(kdHead, "#" HEX_RED " KARMA %d#", bad);
    else         lv_label_set_text(kdHead, "#" HEX_GREEN " CLEAR#");
    lv_label_set_text_fmt(kdInfo, "#" HEX_DIM " APS# %u   #" HEX_DIM " CH# %u", (unsigned)kdCount, rawcapChannel());
    kdRefreshList();
    if (kdCount > 0 && kdSel < kdCount) {
        const KdAp &a = kdList[kdSel];
        bool badv = a.ssidCount >= KARMA_THRESH;
        lv_label_set_text_fmt(kdDetail,
            "#%s %s#\n\n#" HEX_DIM " BSSID#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " DISTINCT SSIDS# %d\n#" HEX_DIM " LAST# %s\n\n%s",
            badv ? HEX_RED : HEX_CYAN, badv ? "LIKELY KARMA AP" : "NORMAL AP",
            a.bssid[0],a.bssid[1],a.bssid[2],a.bssid[3],a.bssid[4],a.bssid[5],
            a.ssidCount, a.lastSsid,
            badv ? "Answers to many network names - a real AP answers to one." : "Answering few names so far.");
    } else {
        lv_label_set_text(kdDetail,
            "#" HEX_DIM " EVIL-AP DETECTOR#\n\nWatches probe responses. An AP that answers for 4+ different SSIDs is flagged - that's how a karma / Pineapple AP lures clients.\n\nReceive only.");
    }
}

void kdBuildUi()
{
    kdScr = themeNewScreen();
    themeAddBgLeft(kdScr);
    kdHead = lv_label_create(kdScr);
    lv_label_set_recolor(kdHead, true);
    lv_obj_set_style_text_font(kdHead, &lv_font_montserrat_20, 0);
    lv_obj_align(kdHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(kdScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(kdScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);
    kdInfo = lv_label_create(kdScr);
    lv_label_set_recolor(kdInfo, true);
    lv_obj_set_style_text_font(kdInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(kdInfo, COL_W);
    lv_obj_align(kdInfo, LV_ALIGN_TOP_LEFT, 5, 38);
    themeRowList(kdScr, 5, 76, COL_W - 8, 30, 26, KD_ROWS, kdRowBox, kdRowBar, kdRowText);
    kdHint = lv_label_create(kdScr);
    lv_obj_set_style_text_font(kdHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(kdHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(kdHint, "WHEEL SCROLL   BACK EXIT");
    lv_obj_align(kdHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);
    themeDivider(kdScr);
    lv_obj_t *panel = lv_obj_create(kdScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    kdDetail = lv_label_create(panel);
    lv_label_set_recolor(kdDetail, true);
    lv_obj_set_style_text_font(kdDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(kdDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(kdDetail, MAP_W - 20);
}

static void kdEnter() { kdCount = 0; kdSel = 0; kdTop = 0; rawcapStart(WIFI_PROMIS_FILTER_MASK_MGMT, 0); lv_screen_load(kdScr); kdUpdateUi(); }
static void kdLeave() { rawcapStop(); }
static bool kdBack() { return false; }

static void kdLoop(char /*c*/, int wheel, bool /*press*/)
{
    if (wheel && kdCount > 0) {
        kdSel = ((kdSel + wheel) % kdCount + kdCount) % kdCount;
        if (kdSel < kdTop) kdTop = kdSel;
        if (kdSel >= kdTop + KD_ROWS) kdTop = kdSel - KD_ROWS + 1;
    }
    RawFrame f;
    int drained = 0;
    while (drained < 48 && rawcapPoll(f)) { ProbeResp r = probeRespParse(f.raw, f.len); if (r.valid) kdUpsert(r); drained++; }
    rawcapTick();
    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); kdUpdateUi(); }
}


// ---- scan accessors so main's loop() can finish a scan started by these apps ----
bool ndwIsScanning() { return ndwScanning; }
void ndwPollScan()   { ndwHandleScanResult(); }
bool baIsScanning()  { return baScanning; }
void baPollScan()    { baHandleScanResult(); }

const App appDeauthDet = {
    "DEAUTH DET", "DEAUTH FLOOD DETECTOR",
    "Listens for deauth / disassoc frames - what a deauth attack floods out to kick clients off Wi-Fi - and tallies them by sender. Hops channels 1-13 or locks to one. Receive only; nothing is transmitted.",
    deauthEnter, deauthLeave, deauthLoop, deauthBack
};
const App appProbeLog = {
    "PROBE LOG", "PROBE-REQUEST LOGGER",
    "Captures probe requests - the frames devices send looking for networks they know - and tallies them by client and requested SSID. New pairs save to /loot/probes.csv. Receive only.",
    probeEnter, probeLeave, probeLoop, probeBack
};
const App appNewDev = {
    "NEW DEV WATCH", "BASELINE + ALERT",
    "Learns the access points normally around you, then flags any new BSSID that appears - a change detector for your own airspace. Wi-Fi scan based; receive only.",
    ndwEnter, ndwLeave, ndwLoop, ndwBack
};
const App appPcapSniff = {
    "PCAP SNIFF", "FRAMES TO SD .PCAP",
    "Captures 802.11 management frames in promiscuous mode and writes them to /loot/cap-NNNN.pcap on the SD card for Wireshark / hcxpcapngtool. Hops 1-13 or locks a channel. Receive only.",
    psEnter, psLeave, psLoop, psBack
};
const App appBeaconAnom = {
    "BEACON ANOM", "BEACON-FLOOD DETECTOR",
    "Watches for the signature of a beacon flood - a sudden crowd of APs and many brand-new SSIDs scan after scan. The defensive counterpart to Beacon Flood. Receive only.",
    baEnter, baLeave, baLoop, baBack
};
const App appStationList = {
    "STATION LIST", "CLIENT-TO-AP MAP",
    "Passive map of which client device is associated to which access point, read from data frames. Hops 1-13 or locks a channel. Receive only.",
    slEnter, slLeave, slLoop, slBack
};
const App appKarmaDet = {
    "KARMA DETECT", "EVIL-AP DETECTOR",
    "Flags an AP that answers probe requests for many different SSIDs - the signature of a karma / Wi-Fi Pineapple AP impersonating networks. Receive only.",
    kdEnter, kdLeave, kdLoop, kdBack
};
