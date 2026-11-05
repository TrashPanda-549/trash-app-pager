#include "app_wifichans.h"
#include "app_common.h"

struct ChanStat { int count; int bestRssi; int open; int wep; int wpa2; int wpa3; };
static const int CHAN_MIN = 1, CHAN_MAX = 14;
static ChanStat chanStats[CHAN_MAX + 1];
static int      chanTotalAPs = 0;
static int      chanSel = 1;
static bool     chanScanning = false;

static lv_obj_t *chanScr, *chanHead, *chanInfo, *chanDetail, *chanHint;
static lv_obj_t *chanBar[CHAN_MAX + 1], *chanLabel1, *chanLabel6, *chanLabel11;
static const int CHAN_BAR_TOP = 26, CHAN_BAR_BOTTOM = MAP_H - 56;
static const uint32_t PASSIVE_MS_PER_CH = 300;

bool chanIsScanning()
{
    return chanScanning;
}

void chanPollScan()
{
    if (!chanScanning) return;
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    chanScanning = false;
    for (int c = CHAN_MIN; c <= CHAN_MAX; c++) chanStats[c] = ChanStat{0, -999, 0, 0, 0, 0};
    chanTotalAPs = n > 0 ? n : 0;

    for (int i = 0; i < n; i++) {
        int ch = WiFi.channel(i);
        if (ch < CHAN_MIN || ch > CHAN_MAX) continue;
        ChanStat &s = chanStats[ch];
        s.count++;
        int rssi = WiFi.RSSI(i);
        if (rssi > s.bestRssi) s.bestRssi = rssi;
        wifi_auth_mode_t a = WiFi.encryptionType(i);
        if (a == WIFI_AUTH_OPEN) s.open++;
        else if (a == WIFI_AUTH_WEP) s.wep++;
        else if (a == WIFI_AUTH_WPA3_PSK || a == WIFI_AUTH_WPA2_WPA3_PSK) s.wpa3++;
        else s.wpa2++;
    }
    WiFi.scanDelete();
}

static void chanUpdateUi()
{
    lv_label_set_text(chanHead, "#" HEX_CYAN " SCANNING#");

    int totalOpen = 0, totalWep = 0, totalWpa2 = 0, totalWpa3 = 0, quietest = CHAN_MIN;
    for (int c = CHAN_MIN; c <= CHAN_MAX; c++) {
        totalOpen += chanStats[c].open; totalWep += chanStats[c].wep;
        totalWpa2 += chanStats[c].wpa2; totalWpa3 += chanStats[c].wpa3;
        if (chanStats[c].count < chanStats[quietest].count) quietest = c;
    }
    lv_label_set_text_fmt(chanInfo,
        "#" HEX_DIM " APS# %u\n"
        "#" HEX_DIM " OPEN# %u   #" HEX_DIM " WEP# %u\n"
        "#" HEX_DIM " WPA2# %u   #" HEX_DIM " WPA3# %u\n\n"
        "#" HEX_GREEN " FEWEST APS# CH %d (%d)",
        (unsigned)chanTotalAPs, (unsigned)totalOpen, (unsigned)totalWep, (unsigned)totalWpa2, (unsigned)totalWpa3,
        quietest, chanStats[quietest].count);

    for (int c = CHAN_MIN; c <= CHAN_MAX; c++) {
        const ChanStat &s = chanStats[c];
        float pct = (s.bestRssi - (-95.0f)) / ((-35.0f) - (-95.0f));
        pct = s.count == 0 ? 0 : (pct < 0.05f ? 0.05f : (pct > 1 ? 1 : pct));
        int h = (int)((CHAN_BAR_BOTTOM - CHAN_BAR_TOP) * pct);
        lv_obj_set_height(chanBar[c], h < 2 ? 2 : h);
        lv_obj_align(chanBar[c], LV_ALIGN_TOP_LEFT, 10 + (c - 1) * (MAP_W - 20) / CHAN_MAX, CHAN_BAR_BOTTOM - (h < 2 ? 2 : h));
        uint32_t col = s.count == 0 ? C_DIM : (s.count <= 2 ? C_GREEN : (s.count <= 5 ? (uint32_t)0xfcee0a : C_MAG));
        lv_obj_set_style_bg_color(chanBar[c], lv_color_hex(col), 0);
        lv_obj_set_style_border_width(chanBar[c], c == chanSel ? 1 : 0, 0);
        lv_obj_set_style_border_color(chanBar[c], lv_color_hex(C_CYAN), 0);
    }

    const ChanStat &sel = chanStats[chanSel];
    lv_label_set_text_fmt(chanDetail,
        "#" HEX_CYAN " CH %d#   %d AP%s   %d DBM\n"
        "OPEN %d  WEP %d  WPA2 %d  WPA3 %d",
        chanSel, sel.count, sel.count == 1 ? "" : "S", sel.count ? sel.bestRssi : 0,
        sel.open, sel.wep, sel.wpa2, sel.wpa3);
}

void chanBuildUi()
{
    chanScr = themeNewScreen();
    themeAddBgLeft(chanScr);

    chanHead = lv_label_create(chanScr);
    lv_label_set_recolor(chanHead, true);
    lv_obj_set_style_text_font(chanHead, &lv_font_montserrat_20, 0);
    lv_obj_align(chanHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(chanScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(chanScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    chanInfo = lv_label_create(chanScr);
    lv_label_set_recolor(chanInfo, true);
    lv_obj_set_style_text_font(chanInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(chanInfo, COL_W);
    lv_obj_align(chanInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    chanHint = lv_label_create(chanScr);
    lv_obj_set_style_text_font(chanHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(chanHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(chanHint, "WHEEL SELECT CHANNEL");
    lv_obj_align(chanHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(chanScr);

    lv_obj_t *panel = lv_obj_create(chanScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(panel);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(C_DIM), 0);
    lv_label_set_text(title, "2.4 GHZ CHANNELS 1-14");
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 6);

    themeBar(panel, 10, CHAN_BAR_BOTTOM, MAP_W - 20, 1, C_DIM, LV_OPA_COVER);

    for (int c = CHAN_MIN; c <= CHAN_MAX; c++) {
        chanBar[c] = themeBar(panel, 10 + (c - 1) * (MAP_W - 20) / CHAN_MAX, CHAN_BAR_BOTTOM - 2,
                               (MAP_W - 20) / CHAN_MAX - 1, 2, C_DIM, LV_OPA_COVER);
    }
    auto chTick = [&](int c) {
        lv_obj_t *l = lv_label_create(panel);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(C_DIM), 0);
        lv_label_set_text_fmt(l, "%d", c);
        lv_obj_set_pos(l, 10 + (c - 1) * (MAP_W - 20) / CHAN_MAX, CHAN_BAR_BOTTOM + 4);
        return l;
    };
    chanLabel1 = chTick(1);
    chanLabel6 = chTick(6);
    chanLabel11 = chTick(11);

    chanDetail = lv_label_create(panel);
    lv_label_set_recolor(chanDetail, true);
    lv_obj_set_style_text_font(chanDetail, &lv_font_montserrat_14, 0);
    lv_obj_align(chanDetail, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void chanEnter()
{
    chanSel = 1;
    for (int c = CHAN_MIN; c <= CHAN_MAX; c++) chanStats[c] = ChanStat{0, -999, 0, 0, 0, 0};
    lv_screen_load(chanScr);
    chanUpdateUi();
}

static void chanLeave()
{
    if (chanScanning) { WiFi.scanDelete(); chanScanning = false; }
}

static bool chanBack() { return false; }

static void chanLoop(char /*c*/, int wheel, bool /*press*/)
{
    if (wheel) {
        chanSel += wheel;
        if (chanSel < CHAN_MIN) chanSel = CHAN_MAX;
        if (chanSel > CHAN_MAX) chanSel = CHAN_MIN;
    }
    if (!isWifiScanningActive()) {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
        chanScanning = true;
    }
    chanPollScan();

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 400) {
        lastUi = millis();
        chanUpdateUi();
    }
}

const App appWifiChans = {
    "WIFI CHANS", "CHANNEL ANALYZER",
    "Live per-channel view of 2.4 GHz: AP count, strongest signal and security mix (open/WEP/WPA2/WPA3), rebuilt every scan. Wheel selects a channel for its own detail line.",
    chanEnter, chanLeave, chanLoop, chanBack
};

