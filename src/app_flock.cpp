// COPS+ROBBERS: passive detector for Flock ALPR cameras ("cops") and Bluetooth card skimmers
// ("robbers"). Signatures, scores and CSV rows come from detect_signatures.{h,cpp}.
//
// Wi-Fi (Flock only): back-to-back passive scans (nothing is transmitted), each BSSID scored by
//        flockWifiScore() (OUI +40, SSID +50).
// BLE (Flock and skimmers): the shared passive scanner (ble.cpp) runs while the app is open and its
//        events are drained every loop pass: flockBleScore() (+40 on a name match) and
//        skimmerBleScore() (name +40, MAC prefix +50). BLE stays paused at the menu, so skimmers are
//        only detected inside the app.
// Every hit with a score > 0 is logged: "high" confidence at >= DETECT_SCORE_THRESHOLD (70: Flock
// OUI+SSID, skimmer name+MAC), "low" below that (any single signal).
//
// Log: /loot/cops/cops-YYYYMMDD-HHMMSS.csv, deliberately NOT /loot/wardrive/ (the WiGLE uploader
// scans that folder). One file for both detectors; the type/source columns say which. Hits are
// logged with or without a GPS fix:
//   - no fix          -> lat/lon columns left empty
//   - no GPS clock    -> file /loot/cops/cops-noclock-NNNN.csv (first unused number) and the
//                        timestamp column holds "uptime+<seconds>s" instead of a UTC date/time
// A device is logged (and pops up, see detect_alert.cpp) once when first seen and once more if it
// upgrades from low to high confidence; ordinary re-sightings only update the screen. The table is
// kept for the whole boot session and is shared with the menu's idle Wi-Fi scan hook.
//
// The layout below is a first pass. Positions, sizes, timings and on-screen strings are grouped at
// the top so they can be tuned without reading the logic.

#include "app_flock.h"
#include "app_common.h"
#include "ble.h"
#include "psram_alloc.h"
#include "detect_signatures.h"
#include "detect_alert.h"
#include <string.h>

// ---------------------------------------------------------------- layout (px) ----------
static const int FL_HEAD_X      = 5,   FL_HEAD_Y = 4;     // header line, left column
static const int FL_LIST_X      = 5;                      // hit list, left column
static const int FL_LIST_Y      = 38;                     // top of the first row
static const int FL_ROW_PITCH   = 27;                     // row-to-row distance
static const int FL_ROW_H       = 25;                     // row box height
static const int FL_ROWS        = 6;                      // rows visible at once
static const int FL_ROW_W       = COL_W - 8;
static const int FL_HINT_X      = 5,   FL_HINT_Y = -5;    // bottom-left hint (offset from bottom)
static const int FL_PANEL_PAD   = 10;                     // right panel inner padding
static const int FL_STATUS_Y    = 0;                      // status word, panel-relative
static const int FL_COUNTS_Y    = 32;                     // counters block (5 lines), panel-relative
static const int FL_STRONG_Y    = 118;                    // strongest-hit block (4 lines), panel-relative

#define FL_FONT_HEAD   lv_font_montserrat_20
#define FL_FONT_ROW    lv_font_montserrat_14
#define FL_FONT_HINT   lv_font_montserrat_12
#define FL_FONT_STATUS lv_font_montserrat_20
#define FL_FONT_PANEL  lv_font_montserrat_14

// ---------------------------------------------------------------- strings / colours --------
#define FL_STR_RUNNING  "SCANNING"
#define FL_STR_STOPPED  "STOPPED"
#define FL_STR_HINT     "G/S RUN  E NEW FILE  M SOUND"   // wheel scrolls the list
#define FL_STR_NO_HITS  "NO HITS YET"
#define FL_STR_COPS     "COPS NEARBY"       // a high Flock hit within FL_NEARBY_MS
#define FL_STR_ROBBERS  "ROBBER NEARBY"     // a high skimmer hit within FL_NEARBY_MS
#define FL_STR_LOWSIG   "LOW SIGNALS"       // only low-confidence hits within FL_NEARBY_MS
#define FL_STR_CLEAR    "ALL CLEAR"
#define FL_STR_HI       "HI"                // row confidence markers
#define FL_STR_LO       "LO"
#define FL_STR_WIFI     "WF"                // row tags: Flock over Wi-Fi / BLE, skimmer
#define FL_STR_BLE      "BT"
#define FL_STR_SKIM     "SK"
#define FL_LOG_DIR      "/loot/cops"
#define FL_LOG_PREFIX   "cops"
// Colour per detector (high confidence); low confidence always uses C_YEL / HEX_YEL.
#define FL_COP_C        C_RED
#define FL_COP_HEX      HEX_RED
#define FL_ROB_C        C_GREEN
#define FL_ROB_HEX      HEX_GREEN

// ---------------------------------------------------------------- timing / limits --------
static const uint16_t FL_DWELL_MS     = 250;    // passive dwell per Wi-Fi channel (~3.3 s a sweep)
static const uint32_t FL_SCAN_GAP_MS  = 500;    // pause between sweeps, extra air time for BLE
static const uint32_t FL_UI_MS        = 500;    // screen refresh
static const uint32_t FL_NEARBY_MS    = 30000;  // how long a hit keeps the status word lit
static const uint32_t FL_STRONG_MS    = 60000;  // "strongest current hit" looks back this far
static const size_t   FL_MAX_TRACKED  = 4000;   // dedup table cap (PSRAM); beyond it new MACs are skipped
static const int      FL_RECENT       = 64;     // hits kept in the on-screen list, newest first

// ---------------------------------------------------------------- state -------------------
struct FlockHit {
    uint8_t  mac[6];
    char     name[33];    // SSID or BLE name, raw (uiSafe() before display)
    int8_t   rssi;        // latest
    uint8_t  score;       // highest seen
    uint8_t  kind;        // DetectKind: DK_FLOCK or DK_SKIMMER
    bool     ble;
    char     why[12];     // match reason shown in the pop-up
    uint32_t lastMs;
};

// key: 48-bit MAC, bit 48 set for BLE, bit 49 set for a skimmer entry
static psram_unordered_map<uint64_t, FlockHit> flSeen;
static uint64_t flRecent[FL_RECENT];
static int      flRecentN = 0, flTop = 0;
static uint32_t flCopHigh = 0, flCopLow = 0, flRobHigh = 0, flRobLow = 0;
static uint32_t flScans = 0, flRows = 0, flUnlogged = 0;
static uint32_t flLastCopMs = 0, flLastRobMs = 0, flLastLowMs = 0;
static bool     flActive = false;     // the app is on screen
static bool     flRunning = false;    // scanning (G/S)
static bool     flScanning = false;   // a Wi-Fi scan of ours is in flight
static bool     flTableFull = false;
static uint32_t flScanDoneMs = 0;
static File     flFile;
static char     flPath[48];
static bool     flFileErr = false;

static lv_obj_t *flScr, *flHead, *flHint, *flStatus, *flCounts, *flStrong;
static lv_obj_t *flRowBox[FL_ROWS], *flRowBar[FL_ROWS], *flRowText[FL_ROWS];

bool flockIsScanning() { return flScanning; }

static uint64_t flKey(const uint8_t *mac, bool ble, uint8_t kind)
{
    uint64_t k = 0;
    for (int i = 0; i < 6; i++) k = (k << 8) | mac[i];
    if (ble) k |= 1ULL << 48;
    if (kind == DK_SKIMMER) k |= 1ULL << 49;
    return k;
}

static bool flIsHigh(int score) { return score >= DETECT_SCORE_THRESHOLD; }

static void flRecentPush(uint64_t key)
{
    int at = flRecentN;
    for (int i = 0; i < flRecentN; i++) if (flRecent[i] == key) { at = i; break; }
    if (at == flRecentN && flRecentN < FL_RECENT) flRecentN++;
    if (at >= FL_RECENT) at = FL_RECENT - 1;           // list full: the oldest falls off
    for (int i = at; i > 0; i--) flRecent[i] = flRecent[i - 1];
    flRecent[0] = key;
}

static void flMacStr(const uint8_t *m, char *out, size_t n)
{
    snprintf(out, n, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

// ---------------------------------------------------------------- logging -----------------
static void flCloseFile()
{
    if (flFile) { flFile.flush(); flFile.close(); flFile = File(); }
    flPath[0] = 0;
}

static bool flOpenLog()
{
    if (flFile) return true;
    if (!sdOk) return false;
    SD.mkdir("/loot");
    SD.mkdir(FL_LOG_DIR);
    if (gpsClockValid()) {
        snprintf(flPath, sizeof(flPath), FL_LOG_DIR "/" FL_LOG_PREFIX "-%04u%02u%02u-%02u%02u%02u.csv",
                 instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
                 instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second());
    } else {
        for (unsigned n = 0; n < 10000; n++) {
            snprintf(flPath, sizeof(flPath), FL_LOG_DIR "/" FL_LOG_PREFIX "-noclock-%04u.csv", n);
            if (!SD.exists(flPath)) break;
        }
    }
    flFile = SD.open(flPath, FILE_WRITE);
    if (!flFile) { flFileErr = true; flPath[0] = 0; return false; }
    flFileErr = false;
    char hdr[96];
    size_t n = detectCsvHeader(hdr, sizeof(hdr));
    flFile.write((const uint8_t *)hdr, n);
    flFile.flush();
    return true;
}

static void flLogRow(const FlockHit &h)
{
    if (!flOpenLog()) { flUnlogged++; return; }
    char ts[24], lat[16] = "", lon[16] = "", mac[18];
    if (gpsClockValid()) {
        snprintf(ts, sizeof(ts), "%04u-%02u-%02u %02u:%02u:%02u",
                 instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
                 instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second());
    } else {
        snprintf(ts, sizeof(ts), "uptime+%lus", (unsigned long)(millis() / 1000));
    }
    if (fixGood()) {
        snprintf(lat, sizeof(lat), "%.6f", instance.gps.location.lat());
        snprintf(lon, sizeof(lon), "%.6f", instance.gps.location.lng());
    }
    flMacStr(h.mac, mac, sizeof(mac));
    bool rob = h.kind == DK_SKIMMER;
    char row[256];
    size_t n = detectCsvRow(row, sizeof(row), ts, mac, h.name, h.rssi, h.ble ? "ble" : "wifi", h.score, lat, lon,
                            rob ? "SKIMMER" : "FLOCK", rob ? "skimmer" : "flock");
    if (!n) { flUnlogged++; return; }
    flFile.write((const uint8_t *)row, n);
    flFile.flush();
    flRows++;
}

// ---------------------------------------------------------------- detection ---------------
// Pop-up (detect_alert.cpp) for a new hit or a low -> high upgrade.
static void flAlert(const FlockHit &h)
{
    DetectAlert a{};
    a.kind = (DetectKind)h.kind;
    a.ble = h.ble;
    a.score = h.score;
    a.rssi = h.rssi;
    memcpy(a.mac, h.mac, 6);
    strncpy(a.name, h.name, sizeof(a.name) - 1);
    strncpy(a.why, h.why, sizeof(a.why) - 1);
    alertShow(a);
}

static void flCount(uint8_t kind, bool high, int delta)
{
    uint32_t &c = kind == DK_SKIMMER ? (high ? flRobHigh : flRobLow) : (high ? flCopHigh : flCopLow);
    c += delta;
}

// Shared by the app's own scans, its BLE drain and the menu's idle Wi-Fi scan, so a device pops up
// and is logged once, and again only when it upgrades from low to high confidence.
static void flHandleHit(uint8_t kind, const uint8_t *mac, const char *name, int rssi, bool ble, int score,
                        const char *why)
{
    if (score <= 0) return;
    uint64_t key = flKey(mac, ble, kind);
    uint32_t now = millis();
    auto it = flSeen.find(key);
    FlockHit *h;
    if (it == flSeen.end()) {
        if (flSeen.size() >= FL_MAX_TRACKED) { flTableFull = true; return; }
        FlockHit n{};
        memcpy(n.mac, mac, 6);
        strncpy(n.name, name ? name : "", sizeof(n.name) - 1);
        n.rssi = (int8_t)rssi;
        n.score = (uint8_t)score;
        n.kind = kind;
        n.ble = ble;
        strncpy(n.why, why, sizeof(n.why) - 1);
        n.lastMs = now;
        h = &flSeen.emplace(key, n).first->second;
        flCount(kind, flIsHigh(score), 1);
        flRecentPush(key);
        flLogRow(*h);
        flAlert(*h);
    } else {
        h = &it->second;
        h->rssi = (int8_t)rssi;
        h->lastMs = now;
        if (name && name[0]) strncpy(h->name, name, sizeof(h->name) - 1);
        bool wasHigh = flIsHigh(h->score);
        if (score > h->score) { h->score = (uint8_t)score; strncpy(h->why, why, sizeof(h->why) - 1); }
        if (!wasHigh && flIsHigh(h->score)) {   // low -> high upgrade: log it again and alert
            flCount(kind, false, -1);
            flCount(kind, true, 1);
            flRecentPush(key);
            flLogRow(*h);
            flAlert(*h);
        }
    }
    if (!flIsHigh(h->score)) flLastLowMs = now;
    else if (kind == DK_SKIMMER) flLastRobMs = now;
    else flLastCopMs = now;
}

// One Wi-Fi scan result, already in WiFi's result list at index i.
static void flWifiEntry(int i)
{
    uint8_t *b = WiFi.BSSID(i);
    if (!b) return;
    char bssid[18];
    flMacStr(b, bssid, sizeof(bssid));
    String ssid = WiFi.SSID(i);
    bool oui = flockOuiMatch(bssid), name = isFlockSSID(ssid.c_str());
    if (!oui && !name) return;
    flHandleHit(DK_FLOCK, b, ssid.c_str(), WiFi.RSSI(i), false, flockWifiScore(bssid, ssid.c_str()),
                oui && name ? "OUI+SSID" : oui ? "OUI" : "SSID");
}

static void flBleEvent(const BleEvent &ev)
{
    int flock = flockBleScore(ev.name);
    if (flock > 0) flHandleHit(DK_FLOCK, ev.mac, ev.name, ev.rssi, true, flock, "BLE NAME");

    char mac[18];
    flMacStr(ev.mac, mac, sizeof(mac));
    bool nm = skimmerNameMatch(ev.name), pre = skimmerMacMatch(mac);
    if (nm || pre)
        flHandleHit(DK_SKIMMER, ev.mac, ev.name, ev.rssi, true, skimmerBleScore(mac, ev.name),
                    nm && pre ? "NAME+MAC" : nm ? "NAME" : "MAC");
}

void flockIdleScanEntry(int i) { flWifiEntry(i); }

void flockPollScan()
{
    if (!flScanning) return;
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    flScanning = false;
    flScanDoneMs = millis();
    if (flActive && n >= 0) {
        flScans++;
        for (int i = 0; i < n; i++) flWifiEntry(i);
    }
    WiFi.scanDelete();
}

static void flStartScanIfIdle()
{
    if (!flRunning || flScanning || isWifiScanningActive()) return;
    if (millis() - flScanDoneMs < FL_SCAN_GAP_MS) return;
    WiFi.scanNetworks(true, true, true, FL_DWELL_MS);   // async, show hidden, passive
    flScanning = true;
}

// ---------------------------------------------------------------- UI ----------------------
static void flRefreshList()
{
    int maxTop = flRecentN > FL_ROWS ? flRecentN - FL_ROWS : 0;
    if (flTop > maxTop) flTop = maxTop;
    if (flTop < 0) flTop = 0;
    for (int r = 0; r < FL_ROWS; r++) {
        int idx = flTop + r;
        const FlockHit *h = nullptr;
        if (idx < flRecentN) {
            auto it = flSeen.find(flRecent[idx]);
            if (it != flSeen.end()) h = &it->second;
        }
        if (!h) {
            lv_label_set_text(flRowText[r], (flRecentN == 0 && r == 0) ? FL_STR_NO_HITS : "");
            lv_obj_set_style_text_color(flRowText[r], lv_color_hex(C_DIM), 0);
            lv_obj_set_style_border_color(flRowBox[r], lv_color_hex(C_DIM), 0);
            lv_obj_set_style_border_opa(flRowBox[r], (flRecentN == 0 && r == 0) ? LV_OPA_30 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(flRowBox[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(flRowBar[r], LV_OPA_TRANSP, 0);
            continue;
        }
        bool hi = flIsHigh(h->score), rob = h->kind == DK_SKIMMER;
        uint32_t col = !hi ? C_YEL : rob ? FL_ROB_C : FL_COP_C;
        const char *hex = !hi ? HEX_YEL : rob ? FL_ROB_HEX : FL_COP_HEX;
        char label[24];
        if (h->name[0]) snprintf(label, sizeof(label), "%s", uiSafe(String(h->name)).c_str());
        else flMacStr(h->mac, label, sizeof(label));
        // Marker, tag and RSSI first so a long name only ever truncates its own tail.
        lv_label_set_text_fmt(flRowText[r], "#%s %s# #%s %s# %d %s", hex, hi ? FL_STR_HI : FL_STR_LO,
                              rob ? FL_ROB_HEX : HEX_CYAN, rob ? FL_STR_SKIM : h->ble ? FL_STR_BLE : FL_STR_WIFI,
                              (int)h->rssi, label);
        lv_obj_set_style_text_color(flRowText[r], lv_color_hex(hi ? C_TEXT : C_DIM), 0);
        lv_obj_set_style_border_color(flRowBox[r], lv_color_hex(hi ? col : C_DIM), 0);
        lv_obj_set_style_border_opa(flRowBox[r], hi ? LV_OPA_COVER : LV_OPA_30, 0);
        lv_obj_set_style_bg_color(flRowBox[r], lv_color_hex(col), 0);
        lv_obj_set_style_bg_opa(flRowBox[r], hi ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(flRowBar[r], lv_color_hex(col), 0);
        lv_obj_set_style_bg_opa(flRowBar[r], hi ? LV_OPA_COVER : LV_OPA_50, 0);
    }
}

static const char *flLogState()
{
    if (!sdOk) return "#" HEX_RED " NO SD#";
    if (flFileErr) return "#" HEX_RED " ERROR#";
    if (flTableFull) return "#" HEX_YEL " TABLE FULL#";
    if (flFile) return "#" HEX_GREEN " OPEN#";
    return "#" HEX_DIM " WAIT#";
}

static void flUpdateUi()
{
    uint32_t now = millis();
    const char *gps = fixGood() ? "#" HEX_GREEN " FIX#" : (gpsClockValid() ? "#" HEX_YEL " CLOCK#" : "#" HEX_MAG " NO FIX#");
    lv_label_set_text_fmt(flHead, "#%s %s#  %s%s", flRunning ? HEX_CYAN : HEX_MAG,
                          flRunning ? FL_STR_RUNNING : FL_STR_STOPPED, gps,
                          alertSoundOn() ? "" : "  #" HEX_YEL " MUTE#");
    flRefreshList();

    bool cop = flLastCopMs && now - flLastCopMs < FL_NEARBY_MS;
    bool rob = flLastRobMs && now - flLastRobMs < FL_NEARBY_MS;
    bool low = flLastLowMs && now - flLastLowMs < FL_NEARBY_MS;
    lv_label_set_text(flStatus, cop ? FL_STR_COPS : rob ? FL_STR_ROBBERS : low ? FL_STR_LOWSIG : FL_STR_CLEAR);
    lv_obj_set_style_text_color(flStatus, lv_color_hex(cop ? FL_COP_C : rob ? FL_ROB_C : low ? C_YEL : C_CYAN), 0);

    const char *file = flPath[0] ? strrchr(flPath, '/') + 1 : "";
    char lost[24] = "";   // rows that could not be written (no SD, open failed)
    if (flUnlogged) snprintf(lost, sizeof(lost), "  #" HEX_RED " LOST# %u", (unsigned)flUnlogged);
    lv_label_set_text_fmt(flCounts,
        "#" FL_COP_HEX " COPS#  #" HEX_DIM " HI# %u  #" HEX_DIM " LO# %u\n"
        "#" FL_ROB_HEX " ROBBERS#  #" HEX_DIM " HI# %u  #" HEX_DIM " LO# %u\n"
        "#" HEX_DIM " SCANS# %u  #" HEX_DIM " ROWS# %u%s\n"
        "#" HEX_DIM " GPS# %s  #" HEX_DIM " LOG# %s\n"
        "#" HEX_DIM " %s#",
        (unsigned)flCopHigh, (unsigned)flCopLow, (unsigned)flRobHigh, (unsigned)flRobLow,
        (unsigned)flScans, (unsigned)flRows, lost, gps, flLogState(), file);

    // Strongest hit heard within FL_STRONG_MS.
    const FlockHit *best = nullptr;
    for (int i = 0; i < flRecentN; i++) {
        auto it = flSeen.find(flRecent[i]);
        if (it == flSeen.end() || now - it->second.lastMs > FL_STRONG_MS) continue;
        if (!best || it->second.rssi > best->rssi) best = &it->second;
    }
    if (best) {
        bool hi = flIsHigh(best->score), r = best->kind == DK_SKIMMER;
        char macs[18];
        flMacStr(best->mac, macs, sizeof(macs));
        lv_label_set_text_fmt(flStrong,
            "#" HEX_DIM " STRONGEST NOW#\n#%s %s %s %u#  %d dB  %s\n%s\n#" HEX_DIM " %s#",
            !hi ? HEX_YEL : r ? FL_ROB_HEX : FL_COP_HEX, r ? "SKIMMER" : "FLOCK", hi ? "HI" : "LO",
            (unsigned)best->score, (int)best->rssi, best->ble ? "BLE" : "WIFI",
            best->name[0] ? uiSafe(String(best->name)).c_str() : "(no name)", macs);
    } else {
        lv_label_set_text(flStrong, "#" HEX_DIM " STRONGEST NOW#\nnothing in the last minute");
    }
}

void flockBuildUi()
{
    flScr = themeNewScreen();
    themeAddBgLeft(flScr);

    flHead = lv_label_create(flScr);
    lv_label_set_recolor(flHead, true);
    lv_obj_set_style_text_font(flHead, &FL_FONT_HEAD, 0);
    lv_label_set_long_mode(flHead, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(flHead, COL_W);
    lv_obj_align(flHead, LV_ALIGN_TOP_LEFT, FL_HEAD_X, FL_HEAD_Y);
    themeBar(flScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(flScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    themeRowList(flScr, FL_LIST_X, FL_LIST_Y, FL_ROW_W, FL_ROW_PITCH, FL_ROW_H, FL_ROWS, flRowBox, flRowBar, flRowText);
    for (int r = 0; r < FL_ROWS; r++) lv_obj_set_style_text_font(flRowText[r], &FL_FONT_ROW, 0);

    flHint = lv_label_create(flScr);
    lv_obj_set_style_text_font(flHint, &FL_FONT_HINT, 0);
    lv_obj_set_style_text_color(flHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(flHint, FL_STR_HINT);
    lv_obj_align(flHint, LV_ALIGN_BOTTOM_LEFT, FL_HINT_X, FL_HINT_Y);

    themeDivider(flScr);

    lv_obj_t *panel = lv_obj_create(flScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, FL_PANEL_PAD, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    flStatus = lv_label_create(panel);
    lv_obj_set_style_text_font(flStatus, &FL_FONT_STATUS, 0);
    lv_obj_set_pos(flStatus, 0, FL_STATUS_Y);

    flCounts = lv_label_create(panel);
    lv_label_set_recolor(flCounts, true);
    lv_obj_set_style_text_font(flCounts, &FL_FONT_PANEL, 0);
    lv_label_set_long_mode(flCounts, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(flCounts, MAP_W - 2 * FL_PANEL_PAD);
    lv_obj_set_pos(flCounts, 0, FL_COUNTS_Y);

    flStrong = lv_label_create(panel);
    lv_label_set_recolor(flStrong, true);
    lv_obj_set_style_text_font(flStrong, &FL_FONT_PANEL, 0);
    lv_label_set_long_mode(flStrong, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(flStrong, MAP_W - 2 * FL_PANEL_PAD);
    lv_obj_set_pos(flStrong, 0, FL_STRONG_Y);
}

// ---------------------------------------------------------------- app plumbing ------------
static void flStart()
{
    flRunning = true;
    bleSetPaused(false);
    toast("#" HEX_GREEN " SCANNING#");
}

static void flStop()
{
    flRunning = false;
    bleSetPaused(true);
    toast("#" HEX_MAG " STOPPED#");
}

// The hit table, list and counters cover the whole boot session (the menu's idle scan feeds them
// too), so entering the app again does not clear them or re-alert devices already seen.
static void flEnter()
{
    flTop = 0;
    flFileErr = false;
    flScanDoneMs = millis() - FL_SCAN_GAP_MS;
    flActive = true;
    lv_screen_load(flScr);
    flStart();
    flUpdateUi();
}

static void flLeave()
{
    flActive = false;
    flRunning = false;
    bleSetPaused(true);
    flCloseFile();
    // A scan still in flight is finished and discarded by flockPollScan() from loop().
}

static bool flBack() { return false; }

static void flLoop(char c, int wheel, bool)
{
    if (c == 'g' || c == 'G') { if (!flRunning) flStart(); }
    else if (c == 's' || c == 'S') { if (flRunning) flStop(); }
    else if (c == ' ') { if (flRunning) flStop(); else flStart(); }
    else if (c == 'e' || c == 'E') { flCloseFile(); toast("#" HEX_GREEN " FILE CLOSED#"); }
    else if (c == 'm' || c == 'M') {
        alertSetSound(!alertSoundOn());
        toast(alertSoundOn() ? "#" HEX_GREEN " ALERT SOUND ON#" : "#" HEX_YEL " ALERT SOUND MUTED#");
    }

    if (wheel) { flTop += wheel; flRefreshList(); }

    BleEvent ev;
    while (blePoll(ev)) {
        if (flRunning) flBleEvent(ev);   // drain anyway when stopped so stale events don't pile up
    }
    flStartScanIfIdle();
    flockPollScan();

    static uint32_t lastUi = 0;
    if (millis() - lastUi > FL_UI_MS) {
        lastUi = millis();
        flUpdateUi();
    }
}

const App appFlock = {
    "COPS+ROBBERS", "FLOCK + SKIMMER DETECTOR",
    "Passive. Cops: Flock ALPR cameras (Wi-Fi OUI/SSID, BLE name). Robbers: Bluetooth card skimmers (BLE name, MAC). HI = two signals, LO = one. Logs to /loot/cops/.",
    flEnter, flLeave, flLoop, flBack
};
