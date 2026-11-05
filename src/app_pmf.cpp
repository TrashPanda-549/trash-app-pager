// PMF Check, ported into the modular app layout. Reads each AP's beacon in promiscuous mode and reports
// its Protected Management Frames (802.11w) status - the deauth-hardening test for your own AP.
// Receive only. Shared capture in rawcap.cpp, parsing in rsn_parse.h.
#include "app_pmf.h"
#include "app_common.h"
#include "rawcap.h"
#include "rsn_parse.h"
#include <esp_wifi.h>
#include <string.h>

// ---------- PMF Check app (blue team) ----------
// Reads each AP's beacon and reports whether it uses 802.11w / Protected Management Frames - the only
// real defence against deauth. REQUIRED = hardened, CAPABLE = optional (clients can still be kicked),
// OFF = vulnerable. The deauth-hardening test for your own AP. Receive only. Parser in rsn_parse.h.

static const int PF_ROWS = 4;
static const int PF_MAX  = 24;
struct PfAp { uint8_t bssid[6]; char ssid[33]; uint8_t pmf; uint8_t channel; uint32_t lastMs; };  // pmf: 0 off, 1 capable, 2 required
static PfAp      pfList[PF_MAX];
static int       pfCount = 0, pfSel = 0, pfTop = 0;
static lv_obj_t *pfScr, *pfHead, *pfInfo, *pfHint;
static lv_obj_t *pfRowBox[PF_ROWS], *pfRowBar[PF_ROWS], *pfRowText[PF_ROWS];
static lv_obj_t *pfDetail;

static void pfUpsert(const PmfInfo &m, uint8_t ch)
{
    uint8_t pmf = !m.hasRsn ? 0 : (m.mfpr ? 2 : (m.mfpc ? 1 : 0));
    for (int i = 0; i < pfCount; i++) {
        if (memcmp(pfList[i].bssid, m.bssid, 6) == 0) {
            pfList[i].pmf = pmf; pfList[i].channel = ch; pfList[i].lastMs = millis();
            if (m.ssid[0]) snprintf(pfList[i].ssid, sizeof(pfList[i].ssid), "%s", m.ssid);
            return;
        }
    }
    int slot;
    if (pfCount < PF_MAX) slot = pfCount++;
    else { slot = 0; for (int i = 1; i < pfCount; i++) if (pfList[i].lastMs < pfList[slot].lastMs) slot = i; }
    PfAp &a = pfList[slot];
    memcpy(a.bssid, m.bssid, 6);
    snprintf(a.ssid, sizeof(a.ssid), "%s", m.ssid[0] ? m.ssid : "(hidden)");
    a.pmf = pmf; a.channel = ch; a.lastMs = millis();
}

static int pfHardened()
{
    int c = 0;
    for (int i = 0; i < pfCount; i++) if (pfList[i].pmf == 2) c++;
    return c;
}

static void pfRefreshList()
{
    for (int r = 0; r < PF_ROWS; r++) {
        int idx = pfTop + r;
        bool used = idx < pfCount;
        if (used) {
            const PfAp &a = pfList[idx];
            const char *lbl = a.pmf == 2 ? "REQ" : a.pmf == 1 ? "CAP" : "OFF";
            const char *col = a.pmf == 2 ? HEX_GREEN : a.pmf == 1 ? HEX_YEL : HEX_RED;
            lv_label_set_text_fmt(pfRowText[r], "#%s %s# %s", col, lbl, a.ssid);
            lv_obj_set_style_border_opa(pfRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(pfRowText[r], pfCount == 0 ? "SCANNING..." : "");
            lv_obj_set_style_border_opa(pfRowBox[r], pfCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == pfSel;
        lv_obj_set_style_bg_opa(pfRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(pfRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void pfUpdateUi()
{
    if (rawcapHopping()) lv_label_set_text_fmt(pfHead, "#" HEX_CYAN " HOP CH %u#", rawcapChannel());
    else                 lv_label_set_text_fmt(pfHead, "#" HEX_YEL " LOCK CH %u#", rawcapChannel());
    lv_label_set_text_fmt(pfInfo, "#" HEX_DIM " APS# %u   #" HEX_GREEN " PMF REQ# %d", (unsigned)pfCount, pfHardened());
    pfRefreshList();
    if (pfCount > 0 && pfSel < pfCount) {
        const PfAp &a = pfList[pfSel];
        const char *status = a.pmf == 2 ? "#" HEX_GREEN " REQUIRED#" : a.pmf == 1 ? "#" HEX_YEL " CAPABLE#" : "#" HEX_RED " OFF#";
        const char *verdict = a.pmf == 2 ? "Hardened against deauth."
                            : a.pmf == 1 ? "PMF optional - clients without it can still be deauthed."
                            : "No PMF - vulnerable to deauth. Enable 802.11w on the AP.";
        lv_label_set_text_fmt(pfDetail,
            "#" HEX_DIM " SSID#\n%s\n\n#" HEX_DIM " BSSID#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " PMF (802.11w)# %s\n#" HEX_DIM " CH# %u\n\n%s",
            a.ssid, a.bssid[0],a.bssid[1],a.bssid[2],a.bssid[3],a.bssid[4],a.bssid[5], status, a.channel, verdict);
    } else {
        lv_label_set_text(pfDetail,
            "#" HEX_DIM " DEAUTH HARDENING#\n\nReads each AP's beacon for 802.11w / Protected Management Frames.\n\n"
            "REQ = hardened, CAP = optional, OFF = can be deauthed. Press to lock a channel. Receive only.");
    }
}

void pfBuildUi()
{
    pfScr = themeNewScreen();
    themeAddBgLeft(pfScr);
    pfHead = lv_label_create(pfScr);
    lv_label_set_recolor(pfHead, true);
    lv_obj_set_style_text_font(pfHead, &lv_font_montserrat_20, 0);
    lv_obj_align(pfHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(pfScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(pfScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);
    pfInfo = lv_label_create(pfScr);
    lv_label_set_recolor(pfInfo, true);
    lv_obj_set_style_text_font(pfInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(pfInfo, COL_W);
    lv_obj_align(pfInfo, LV_ALIGN_TOP_LEFT, 5, 38);
    themeRowList(pfScr, 5, 76, COL_W - 8, 30, 26, PF_ROWS, pfRowBox, pfRowBar, pfRowText);
    pfHint = lv_label_create(pfScr);
    lv_obj_set_style_text_font(pfHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(pfHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(pfHint, "WHEEL SCROLL   PRESS LOCK/HOP");
    lv_obj_align(pfHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);
    themeDivider(pfScr);
    lv_obj_t *panel = lv_obj_create(pfScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    pfDetail = lv_label_create(panel);
    lv_label_set_recolor(pfDetail, true);
    lv_obj_set_style_text_font(pfDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(pfDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(pfDetail, MAP_W - 20);
}

static void pfEnter() { pfCount = 0; pfSel = 0; pfTop = 0; rawcapStart(WIFI_PROMIS_FILTER_MASK_MGMT, 0); lv_screen_load(pfScr); pfUpdateUi(); }
static void pfLeave() { rawcapStop(); }
static bool pfBack() { return false; }

static void pfLoop(char /*c*/, int wheel, bool press)
{
    if (wheel && pfCount > 0) {
        pfSel = ((pfSel + wheel) % pfCount + pfCount) % pfCount;
        if (pfSel < pfTop) pfTop = pfSel;
        if (pfSel >= pfTop + PF_ROWS) pfTop = pfSel - PF_ROWS + 1;
    }
    if (press) {
        if (rawcapHopping()) { rawcapStart(WIFI_PROMIS_FILTER_MASK_MGMT, rawcapChannel()); toast("#" HEX_CYAN " LOCKED#"); }
        else                 { rawcapStart(WIFI_PROMIS_FILTER_MASK_MGMT, 0); toast("#" HEX_YEL " HOPPING#"); }
    }
    RawFrame f;
    int drained = 0;
    while (drained < 48 && rawcapPoll(f)) { PmfInfo m = pmfParse(f.raw, f.len); if (m.valid) pfUpsert(m, f.channel); drained++; }
    rawcapTick();
    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); pfUpdateUi(); }
}


const App appPmf = {
    "PMF CHECK", "802.11w / DEAUTH HARDENING",
    "Reads each AP's beacon and reports Protected Management Frames (802.11w): REQUIRED = hardened against deauth, CAPABLE = optional, OFF = vulnerable. The deauth-hardening test for your own AP. Receive only.",
    pfEnter, pfLeave, pfLoop, pfBack
};
