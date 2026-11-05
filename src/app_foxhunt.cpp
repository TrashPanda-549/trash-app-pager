#include "app_foxhunt.h"
#include "app_common.h"
#include "meshsniff.h"
#include "ble.h"
#include <string.h>

enum FoxKind : uint8_t { FOX_WIFI, FOX_BLE, FOX_MT, FOX_MC };
struct FoxCandidate {
    FoxKind  kind;
    char     id[20];
    char     name[33];
    int      rssi;
    uint32_t lastMs;
};

static const int FOX_MAX = 30;
static const int FOX_ROWS = 5;
static const int FOX_HIST = 24;
static const int FOX_RSSI_MIN = -95;
static const int FOX_RSSI_MAX = -35;
static const int FOX_RADAR_CX = MAP_W / 2;
static const int FOX_RADAR_CY = 66;
static const int FOX_RADAR_R = 54;
static const uint32_t FOX_SWEEP_PERIOD_MS = 2500;
static const uint32_t PASSIVE_MS_PER_CH = 300;

static FoxCandidate  foxCands[FOX_MAX];
static int           foxCandCount = 0, foxSel = 0, foxTop = 0;
static FoxCandidate  foxTarget;
static bool          foxHunting = false;
static bool          foxScanning = false;
static int           foxHistory[FOX_HIST];
static int           foxHistCount = 0;
static uint32_t      foxLastSeenMs = 0;

static lv_obj_t *foxScr, *foxHead, *foxHint;
static lv_obj_t *foxRowBox[FOX_ROWS], *foxRowBar[FOX_ROWS], *foxRowText[FOX_ROWS];
static lv_obj_t *foxSweep, *foxBlip, *foxDbmLabel, *foxTrendLabel, *foxAgeLabel, *foxRadarNote;
static lv_obj_t *foxHistBar[FOX_HIST];

bool foxIsScanning()
{
    return foxScanning;
}

struct FoxVendor { uint16_t id; const char *name; };
static const FoxVendor FOX_VENDORS[] = {
    {0x004C, "APPLE"}, {0x0006, "MICROSOFT"}, {0x00E0, "GOOGLE"}, {0x0075, "SAMSUNG"},
    {0x038F, "XIAOMI"}, {0x0157, "AMAZFIT"}, {0x0171, "AMAZON"}, {0x000F, "BROADCOM"},
    {0x0087, "GARMIN"}, {0x0002, "INTEL"}, {0x0059, "NORDIC"}, {0x00C4, "TILE"}, {0x0131, "FITBIT"},
};

static const char *foxVendorName(uint16_t company)
{
    for (auto &v : FOX_VENDORS) if (v.id == company) return v.name;
    return nullptr;
}

static const char *foxKindTag(FoxKind k)
{
    switch (k) { case FOX_WIFI: return "WF"; case FOX_BLE: return "BLE"; case FOX_MT: return "MT"; default: return "MC"; }
}

static void foxUpsert(FoxKind kind, const char *id, const char *name, int rssi)
{
    int slot = -1;
    for (int i = 0; i < foxCandCount; i++) {
        if (foxCands[i].kind == kind && strcmp(foxCands[i].id, id) == 0) { slot = i; break; }
    }
    if (slot < 0) {
        if (foxCandCount < FOX_MAX) {
            slot = foxCandCount++;
        } else {
            slot = 0;
            for (int i = 1; i < FOX_MAX; i++) if (foxCands[i].lastMs < foxCands[slot].lastMs) slot = i;
        }
        foxCands[slot].kind = kind;
        strncpy(foxCands[slot].id, id, sizeof(foxCands[slot].id) - 1);
    }
    strncpy(foxCands[slot].name, name, sizeof(foxCands[slot].name) - 1);
    foxCands[slot].rssi = rssi;
    foxCands[slot].lastMs = millis();

    if (foxHunting && foxTarget.kind == kind && strcmp(foxTarget.id, id) == 0) {
        foxTarget.rssi = rssi;
        foxLastSeenMs = millis();
        if (foxHistCount < FOX_HIST) {
            foxHistory[foxHistCount++] = rssi;
        } else {
            memmove(foxHistory, foxHistory + 1, sizeof(int) * (FOX_HIST - 1));
            foxHistory[FOX_HIST - 1] = rssi;
        }
    }
}

void foxPollScan()
{
    if (!foxScanning) return;
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    foxScanning = false;
    for (int i = 0; i < n; i++) {
        uint8_t *b = WiFi.BSSID(i);
        char id[20];
        snprintf(id, sizeof(id), "%02X:%02X:%02X:%02X:%02X:%02X", b[0], b[1], b[2], b[3], b[4], b[5]);
        String ssid = WiFi.SSID(i);
        foxUpsert(FOX_WIFI, id, uiSafe(ssid.length() ? ssid : String("<hidden>")).c_str(), WiFi.RSSI(i));
    }
    WiFi.scanDelete();
}

static int foxRssiPct(int rssi)
{
    int pct = (rssi - FOX_RSSI_MIN) * 100 / (FOX_RSSI_MAX - FOX_RSSI_MIN);
    return pct < 0 ? 0 : (pct > 100 ? 100 : pct);
}

static uint32_t foxRssiColor(int rssi)
{
    int pct = foxRssiPct(rssi);
    return pct < 33 ? C_MAG : (pct < 66 ? C_YEL : C_GREEN);
}

static void foxLock(int idx)
{
    foxTarget = foxCands[idx];
    foxHunting = true;
    foxHistCount = 0;
    foxLastSeenMs = foxTarget.lastMs;
}

static void foxRefreshList()
{
    for (int r = 0; r < FOX_ROWS; r++) {
        bool hunting_row0 = foxHunting && r == 0;
        int idx = foxTop + r;
        bool used = hunting_row0 || (!foxHunting && idx < foxCandCount);
        const FoxCandidate *c = hunting_row0 ? &foxTarget : (used ? &foxCands[idx] : nullptr);
        if (used) {
            lv_label_set_text_fmt(foxRowText[r], "#%s %s# %s", HEX_DIM, foxKindTag(c->kind), c->name);
            lv_obj_set_style_border_opa(foxRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(foxRowText[r], foxHunting ? "" : (foxCandCount == 0 ? "SCANNING..." : ""));
            lv_obj_set_style_border_opa(foxRowBox[r], foxHunting ? LV_OPA_TRANSP : LV_OPA_30, 0);
        }
        bool sel = !foxHunting && used && idx == foxSel;
        lv_obj_set_style_bg_opa(foxRowBox[r], sel || hunting_row0 ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(foxRowBar[r], sel || hunting_row0 ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void foxUpdateUi()
{
    if (!foxHunting) {
        lv_label_set_text(foxHead, "#" HEX_CYAN " SELECT TARGET#");
        if (foxCandCount > FOX_ROWS) {
            lv_label_set_text_fmt(foxHint, "%d / %d   WHEEL SELECT   PRESS LOCK ON", foxSel + 1, foxCandCount);
        } else {
            lv_label_set_text(foxHint, "WHEEL SELECT   PRESS LOCK ON");
        }
        lv_obj_clear_flag(foxHint, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(foxSweep, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(foxBlip, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(foxDbmLabel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(foxTrendLabel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(foxAgeLabel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(foxRadarNote, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < FOX_HIST; i++) lv_obj_add_flag(foxHistBar[i], LV_OBJ_FLAG_HIDDEN);
        foxRefreshList();
        return;
    }

    lv_label_set_text_fmt(foxHead, "#%s TRACKING %s#: %s", HEX_MAG, foxKindTag(foxTarget.kind), foxTarget.name);
    lv_obj_add_flag(foxHint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(foxSweep, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(foxBlip, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(foxDbmLabel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(foxTrendLabel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(foxAgeLabel, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(foxRadarNote, LV_OBJ_FLAG_HIDDEN);
    foxRefreshList();

    bool stale = millis() - foxLastSeenMs > 5000;
    int pct = stale ? 0 : foxRssiPct(foxTarget.rssi);
    uint32_t col = stale ? C_DIM : foxRssiColor(foxTarget.rssi);

    int blipR = FOX_RADAR_R * (100 - pct) / 100;
    lv_obj_set_pos(foxBlip, FOX_RADAR_CX - 4, FOX_RADAR_CY - blipR - 4);
    lv_obj_set_style_bg_color(foxBlip, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(foxBlip, stale ? LV_OPA_40 : LV_OPA_COVER, 0);

    lv_label_set_text_fmt(foxDbmLabel, "#%06X %s#", col, stale ? "NO SIGNAL" : (String(foxTarget.rssi) + " DBM").c_str());

    const char *trend = "STEADY"; uint32_t trendCol = C_DIM;
    if (!stale && foxHistCount >= 4) {
        int sum = 0;
        for (int i = 0; i < foxHistCount - 1; i++) sum += foxHistory[i];
        float avg = (float)sum / (foxHistCount - 1);
        if (foxTarget.rssi > avg + 2) { trend = "WARMER"; trendCol = C_GREEN; }
        else if (foxTarget.rssi < avg - 2) { trend = "COLDER"; trendCol = C_MAG; }
    }
    lv_label_set_text_fmt(foxTrendLabel, "#%06X %s#", trendCol, trend);

    uint32_t ageS = (millis() - foxLastSeenMs) / 1000;
    lv_label_set_text_fmt(foxAgeLabel, "#" HEX_DIM " LAST SEEN# %us ago", (unsigned)ageS);

    int barMaxH = 60;
    int emptySlots = FOX_HIST - foxHistCount;
    for (int i = 0; i < FOX_HIST; i++) {
        if (i < emptySlots) { lv_obj_add_flag(foxHistBar[i], LV_OBJ_FLAG_HIDDEN); continue; }
        int sample = foxHistory[i - emptySlots];
        lv_obj_clear_flag(foxHistBar[i], LV_OBJ_FLAG_HIDDEN);
        int h = barMaxH * foxRssiPct(sample) / 100;
        lv_obj_set_height(foxHistBar[i], h < 2 ? 2 : h);
        lv_obj_align(foxHistBar[i], LV_ALIGN_BOTTOM_LEFT, i * (MAP_W - 20) / FOX_HIST, -24);
        lv_obj_set_style_bg_color(foxHistBar[i], lv_color_hex(foxRssiColor(sample)), 0);
    }
}

void foxBuildUi()
{
    foxScr = themeNewScreen();
    themeAddBgLeft(foxScr);

    foxHead = lv_label_create(foxScr);
    lv_label_set_recolor(foxHead, true);
    lv_obj_set_style_text_font(foxHead, &lv_font_montserrat_18, 0);
    lv_label_set_long_mode(foxHead, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(foxHead, COL_W);
    lv_obj_align(foxHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(foxScr, 5, 28, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(foxScr, 125, 28, 120, 1, C_MAG, LV_OPA_50);

    for (int r = 0; r < FOX_ROWS; r++) {
        int y = 36 + r * 32;
        foxRowBox[r] = lv_obj_create(foxScr);
        lv_obj_remove_style_all(foxRowBox[r]);
        lv_obj_set_size(foxRowBox[r], COL_W - 8, 26);
        lv_obj_set_pos(foxRowBox[r], 5, y);
        lv_obj_set_style_bg_color(foxRowBox[r], lv_color_hex(C_MAG), 0);
        lv_obj_set_style_border_color(foxRowBox[r], lv_color_hex(C_DIM), 0);
        lv_obj_set_style_border_width(foxRowBox[r], 1, 0);
        foxRowBar[r] = themeBar(foxRowBox[r], 0, 0, 3, 26, C_CYAN, LV_OPA_TRANSP);
        foxRowText[r] = lv_label_create(foxRowBox[r]);
        lv_label_set_recolor(foxRowText[r], true);
        lv_label_set_long_mode(foxRowText[r], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(foxRowText[r], COL_W - 8 - 14);
        lv_obj_align(foxRowText[r], LV_ALIGN_LEFT_MID, 8, 0);
    }

    foxHint = lv_label_create(foxScr);
    lv_obj_set_style_text_font(foxHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(foxHint, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(foxHint, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(foxHint, COL_W - 10);
    lv_label_set_text(foxHint, "WHEEL SELECT   PRESS LOCK ON");
    lv_obj_align(foxHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(foxScr);

    lv_obj_t *panel = lv_obj_create(foxScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    static const int ringR[3] = {FOX_RADAR_R, 37, 20};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *ring = lv_obj_create(panel);
        lv_obj_remove_style_all(ring);
        lv_obj_set_size(ring, ringR[i] * 2, ringR[i] * 2);
        lv_obj_set_pos(ring, FOX_RADAR_CX - ringR[i], FOX_RADAR_CY - ringR[i]);
        lv_obj_set_style_radius(ring, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(ring, lv_color_hex(C_DIM), 0);
        lv_obj_set_style_border_width(ring, 1, 0);
        lv_obj_set_style_border_opa(ring, LV_OPA_50, 0);
    }
    lv_obj_t *centerDot = lv_obj_create(panel);
    lv_obj_remove_style_all(centerDot);
    lv_obj_set_size(centerDot, 6, 6);
    lv_obj_set_pos(centerDot, FOX_RADAR_CX - 3, FOX_RADAR_CY - 3);
    lv_obj_set_style_radius(centerDot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(centerDot, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_bg_opa(centerDot, LV_OPA_COVER, 0);

    foxSweep = lv_obj_create(panel);
    lv_obj_remove_style_all(foxSweep);
    lv_obj_set_size(foxSweep, 2, FOX_RADAR_R);
    lv_obj_set_pos(foxSweep, FOX_RADAR_CX - 1, FOX_RADAR_CY - FOX_RADAR_R);
    lv_obj_set_style_bg_color(foxSweep, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_bg_opa(foxSweep, LV_OPA_70, 0);
    lv_obj_set_style_transform_pivot_x(foxSweep, 1, 0);
    lv_obj_set_style_transform_pivot_y(foxSweep, FOX_RADAR_R, 0);

    foxBlip = lv_obj_create(panel);
    lv_obj_remove_style_all(foxBlip);
    lv_obj_set_size(foxBlip, 8, 8);
    lv_obj_set_style_radius(foxBlip, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(foxBlip, lv_color_hex(C_MAG), 0);
    lv_obj_set_style_bg_opa(foxBlip, LV_OPA_COVER, 0);

    foxRadarNote = lv_label_create(panel);
    lv_obj_set_style_text_font(foxRadarNote, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(foxRadarNote, lv_color_hex(C_DIM), 0);
    lv_label_set_text(foxRadarNote, "SIGNAL ONLY - NO BEARING");
    lv_obj_align(foxRadarNote, LV_ALIGN_TOP_MID, 0, 172);

    foxDbmLabel = lv_label_create(panel);
    lv_label_set_recolor(foxDbmLabel, true);
    lv_obj_set_style_text_font(foxDbmLabel, &lv_font_montserrat_16, 0);
    lv_obj_align(foxDbmLabel, LV_ALIGN_TOP_MID, 0, 132);

    foxTrendLabel = lv_label_create(panel);
    lv_label_set_recolor(foxTrendLabel, true);
    lv_obj_set_style_text_font(foxTrendLabel, &lv_font_montserrat_16, 0);
    lv_obj_align(foxTrendLabel, LV_ALIGN_TOP_MID, 0, 152);

    foxAgeLabel = lv_label_create(panel);
    lv_label_set_recolor(foxAgeLabel, true);
    lv_obj_set_style_text_font(foxAgeLabel, &lv_font_montserrat_12, 0);
    lv_obj_align(foxAgeLabel, LV_ALIGN_BOTTOM_MID, 0, -6);

    for (int i = 0; i < FOX_HIST; i++) {
        foxHistBar[i] = themeBar(panel, 10 + i * (MAP_W - 20) / FOX_HIST, MAP_H - 26, (MAP_W - 20) / FOX_HIST - 1, 2, C_DIM, LV_OPA_COVER);
        lv_obj_add_flag(foxHistBar[i], LV_OBJ_FLAG_HIDDEN);
    }
}

static void foxEnter()
{
    foxCandCount = 0;
    foxSel = 0;
    foxTop = 0;
    foxHunting = false;
    foxHistCount = 0;
    lv_screen_load(foxScr);
    RadioArbiter::instance().acquire(RADIO_OWNER_MESHSNIFF);
    meshSetPaused(false);
    bleSetPaused(false);
    foxUpdateUi();
}

static void foxLeave()
{
    meshSetPaused(true);
    bleSetPaused(true);
    RadioArbiter::instance().release(RADIO_OWNER_MESHSNIFF);
    if (foxScanning) { WiFi.scanDelete(); foxScanning = false; }
}

static bool foxBack()
{
    if (!foxHunting) return false;
    foxHunting = false;
    foxTop = 0;
    foxUpdateUi();
    return true;
}

static void foxLoop(char c, int wheel, bool press)
{
    if (!foxHunting) {
        if (wheel && foxCandCount > 0) {
            foxSel = ((foxSel + wheel) % foxCandCount + foxCandCount) % foxCandCount;
            if (foxSel < foxTop) foxTop = foxSel;
            if (foxSel >= foxTop + FOX_ROWS) foxTop = foxSel - FOX_ROWS + 1;
        }
        if ((press || c == '\n' || c == '\r') && foxCandCount > 0) {
            foxLock(foxSel);
        } else if (!isWifiScanningActive()) {
            WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
            foxScanning = true;
        }
    } else if (press || c == '\n' || c == '\r' || c == 'g' || c == 'G') {
        foxHunting = false;
        foxTop = 0;
    }
    foxPollScan();

    MeshEvent mev;
    if (meshPoll(mev) && mev.isNode) {
        const char *name = mev.name[0] ? mev.name : mev.nodeId;
        foxUpsert(mev.meshtastic ? FOX_MT : FOX_MC, mev.nodeId, uiSafe(String(name)).c_str(), (int)mev.rssi);
    }
    BleEvent bev;
    while (blePoll(bev)) {
        char id[20];
        snprintf(id, sizeof(id), "%02X:%02X:%02X:%02X:%02X:%02X", bev.mac[0], bev.mac[1], bev.mac[2], bev.mac[3], bev.mac[4], bev.mac[5]);
        const char *bleName = id;
        char vendorBuf[16];
        if (bev.name[0]) {
            bleName = bev.name;
        } else if (bev.company) {
            const char *v = foxVendorName(bev.company);
            if (v) bleName = v;
            else { snprintf(vendorBuf, sizeof(vendorBuf), "ID:%04X", bev.company); bleName = vendorBuf; }
        }
        foxUpsert(FOX_BLE, id, uiSafe(String(bleName)).c_str(), bev.rssi);
    }

    if (foxHunting) {
        int32_t angle = (int32_t)((millis() % FOX_SWEEP_PERIOD_MS) * 3600 / FOX_SWEEP_PERIOD_MS);
        lv_obj_set_style_transform_rotation(foxSweep, angle, 0);
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) {
        lastUi = millis();
        foxUpdateUi();
    }
}

const App appFoxHunt = {
    "FOX HUNT", "SIGNAL LOCATOR",
    "Pick a Wi-Fi, BLE or mesh device from what's nearby, then track it on a radar: a spinning sweep (searching animation, not a real bearing) and a blip whose distance shows signal strength, plus a WARMER/COLDER trend and history. No audio beeper yet; visual only.",
    foxEnter, foxLeave, foxLoop, foxBack
};

