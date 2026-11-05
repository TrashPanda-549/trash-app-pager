#include "app_rogue.h"
#include "app_common.h"
#include <ctype.h>
#include <string.h>

struct RogueAlert {
    char     ssid[33];
    char     detail[64];
    uint8_t  severity;   // 1 = mismatch (amber), 2 = impersonator (pink)
    uint32_t lastMs;
};

struct RogueTarget {
    char    ssid[33];
    uint8_t bssid[6];
};

static const int   ROGUE_MAX = 30;
static const int   ROGUE_ROWS = 4;
static const int   TRUST_MAX = 32;
static const uint32_t PASSIVE_MS_PER_CH = 300;

static RogueAlert  rogueAlerts[ROGUE_MAX];
static int         rogueCount = 0, rogueSel = 0, rogueTop = 0;
static bool        rogueScanning = false;
static int         rogueApsThisScan = 0;
static RogueTarget trustedAPs[TRUST_MAX];
static int         trustedCount = 0;

static lv_obj_t *rogueScr, *rogueHead, *rogueInfo, *rogueHint;
static lv_obj_t *rogueRowBox[ROGUE_ROWS], *rogueRowBar[ROGUE_ROWS], *rogueRowText[ROGUE_ROWS];
static lv_obj_t *rogueDetail;

bool rogueIsScanning()
{
    return rogueScanning;
}

static bool eqCI(const char *a, const char *b)
{
    while (*a && *b) { if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false; a++; b++; }
    return *a == *b;
}

enum AuthBucket { AB_OPEN, AB_WEP, AB_WPA };
static AuthBucket authBucket(wifi_auth_mode_t m)
{
    if (m == WIFI_AUTH_OPEN) return AB_OPEN;
    if (m == WIFI_AUTH_WEP)  return AB_WEP;
    return AB_WPA;
}

static void rogueLoadTrusted()
{
    trustedCount = 0;
    if (!sdOk) return;
    File f = SD.open("/loot/trusted_aps.csv", FILE_READ);
    if (!f) return;
    while (f.available() && trustedCount < TRUST_MAX) {
        String line = f.readStringUntil('\n');
        line.trim();
        int comma = line.indexOf(',');
        if (comma < 1) continue;
        String ssid = line.substring(0, comma);
        String mac = line.substring(comma + 1);
        mac.trim();
        unsigned int b[6];
        if (sscanf(mac.c_str(), "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) continue;
        strncpy(trustedAPs[trustedCount].ssid, ssid.c_str(), sizeof(trustedAPs[trustedCount].ssid) - 1);
        for (int k = 0; k < 6; k++) trustedAPs[trustedCount].bssid[k] = (uint8_t)b[k];
        trustedCount++;
    }
    f.close();
}

static void rogueUpsert(const char *ssid, const char *detail, uint8_t severity)
{
    int slot = -1;
    for (int i = 0; i < rogueCount; i++) if (strcmp(rogueAlerts[i].ssid, ssid) == 0) { slot = i; break; }
    if (slot < 0) {
        if (rogueCount < ROGUE_MAX) {
            slot = rogueCount++;
        } else {
            slot = 0;
            for (int i = 1; i < ROGUE_MAX; i++) if (rogueAlerts[i].lastMs < rogueAlerts[slot].lastMs) slot = i;
        }
        strncpy(rogueAlerts[slot].ssid, ssid, sizeof(rogueAlerts[slot].ssid) - 1);
        rogueAlerts[slot].severity = 0;
    }
    if (severity >= rogueAlerts[slot].severity) {
        rogueAlerts[slot].severity = severity;
        strncpy(rogueAlerts[slot].detail, detail, sizeof(rogueAlerts[slot].detail) - 1);
    }
    rogueAlerts[slot].lastMs = millis();
}

void roguePollScan()
{
    if (!rogueScanning) return;
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    rogueScanning = false;
    rogueApsThisScan = n > 0 ? n : 0;

    for (int i = 0; i < n; i++) {
        String ssidS = WiFi.SSID(i);
        if (!ssidS.length()) continue;
        char ssid[33];
        strncpy(ssid, uiSafe(ssidS).c_str(), sizeof(ssid) - 1);
        ssid[sizeof(ssid) - 1] = 0;
        uint8_t *b = WiFi.BSSID(i);
        AuthBucket bucket = authBucket(WiFi.encryptionType(i));

        bool haveTrustedForSsid = false, bssidTrusted = false;
        for (int t = 0; t < trustedCount; t++) {
            if (!eqCI(trustedAPs[t].ssid, ssid)) continue;
            haveTrustedForSsid = true;
            if (memcmp(trustedAPs[t].bssid, b, 6) == 0) { bssidTrusted = true; break; }
        }
        if (haveTrustedForSsid && !bssidTrusted) {
            char detail[64];
            snprintf(detail, sizeof(detail), "BSSID %02X:%02X:%02X:%02X:%02X:%02X not in trusted list",
                     b[0], b[1], b[2], b[3], b[4], b[5]);
            rogueUpsert(ssid, detail, 2);
        }

        for (int j = 0; j < i; j++) {
            if (WiFi.SSID(j) != ssidS) continue;
            if (authBucket(WiFi.encryptionType(j)) != bucket) {
                rogueUpsert(ssid, "same SSID seen with different security", 1);
                break;
            }
        }
    }
    WiFi.scanDelete();
}

static void rogueRefreshList()
{
    for (int r = 0; r < ROGUE_ROWS; r++) {
        int idx = rogueTop + r;
        bool used = idx < rogueCount;
        if (used) {
            const RogueAlert &a = rogueAlerts[idx];
            const char *tag = a.severity == 2 ? "IMP" : "MIS";
            const char *col = a.severity == 2 ? HEX_MAG : HEX_YEL;
            lv_label_set_text_fmt(rogueRowText[r], "#%s %s# %s", col, tag, a.ssid);
            lv_obj_set_style_border_opa(rogueRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(rogueRowText[r], rogueCount == 0 ? "NO ALERTS" : "");
            lv_obj_set_style_border_opa(rogueRowBox[r], rogueCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == rogueSel;
        lv_obj_set_style_bg_opa(rogueRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(rogueRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void rogueUpdateUi()
{
    lv_label_set_text(rogueHead, "#" HEX_CYAN " SCANNING#");
    lv_label_set_text_fmt(rogueInfo,
        "#" HEX_DIM " ALERTS# %u   #" HEX_DIM " APS# %u\n"
        "#" HEX_DIM " TRUSTED# %u %s",
        (unsigned)rogueCount, (unsigned)rogueApsThisScan, (unsigned)trustedCount,
        trustedCount ? "LOADED" : "(NONE SET)");
    rogueRefreshList();

    if (rogueCount > 0 && rogueSel < rogueCount) {
        const RogueAlert &a = rogueAlerts[rogueSel];
        uint32_t ageS = (millis() - a.lastMs) / 1000;
        const char *sevName = a.severity == 2 ? "IMPERSONATOR" : "MISMATCH";
        uint32_t sevCol = a.severity == 2 ? C_MAG : 0xfcee0a;
        lv_label_set_text_fmt(rogueDetail,
            "#%06X %s#\n\n#" HEX_DIM " SSID# %s\n\n%s\n\n#" HEX_DIM " LAST SEEN# %us ago",
            sevCol, sevName, a.ssid, a.detail, (unsigned)ageS);
    } else {
        lv_label_set_text(rogueDetail,
            "#" HEX_DIM " WATCHING FOR#\n"
            "- an SSID seen with\n  mismatched security\n"
            "- a trusted SSID on an\n  unrecognized BSSID\n\n"
            "#" HEX_DIM " TRUSTED LIST#\nOptional. Put\n/loot/trusted_aps.csv\non the SD card:\none \"SSID,BSSID\" per line.");
    }
}

void rogueBuildUi()
{
    rogueScr = themeNewScreen();
    themeAddBgLeft(rogueScr);

    rogueHead = lv_label_create(rogueScr);
    lv_label_set_recolor(rogueHead, true);
    lv_obj_set_style_text_font(rogueHead, &lv_font_montserrat_20, 0);
    lv_obj_align(rogueHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(rogueScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(rogueScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    rogueInfo = lv_label_create(rogueScr);
    lv_label_set_recolor(rogueInfo, true);
    lv_obj_set_style_text_font(rogueInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(rogueInfo, COL_W);
    lv_obj_align(rogueInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(rogueScr, 5, 76, COL_W - 8, 30, 26, ROGUE_ROWS, rogueRowBox, rogueRowBar, rogueRowText);

    rogueHint = lv_label_create(rogueScr);
    lv_obj_set_style_text_font(rogueHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(rogueHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(rogueHint, "WHEEL SCROLL ALERTS");
    lv_obj_align(rogueHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(rogueScr);

    lv_obj_t *panel = lv_obj_create(rogueScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    rogueDetail = lv_label_create(panel);
    lv_label_set_recolor(rogueDetail, true);
    lv_obj_set_style_text_font(rogueDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(rogueDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(rogueDetail, MAP_W - 20);
}

static void rogueEnter()
{
    rogueCount = 0;
    rogueSel = 0;
    rogueTop = 0;
    rogueApsThisScan = 0;
    rogueLoadTrusted();
    lv_screen_load(rogueScr);
    rogueUpdateUi();
}

static void rogueLeave()
{
    if (rogueScanning) { WiFi.scanDelete(); rogueScanning = false; }
}

static bool rogueBack() { return false; }

static void rogueLoop(char /*c*/, int wheel, bool /*press*/)
{
    if (wheel && rogueCount > 0) {
        rogueSel = ((rogueSel + wheel) % rogueCount + rogueCount) % rogueCount;
        if (rogueSel < rogueTop) rogueTop = rogueSel;
        if (rogueSel >= rogueTop + ROGUE_ROWS) rogueTop = rogueSel - ROGUE_ROWS + 1;
    }
    if (!isWifiScanningActive()) {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
        rogueScanning = true;
    }
    roguePollScan();

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) {
        lastUi = millis();
        rogueUpdateUi();
    }
}

const App appRogueAp = {
    "ROGUE AP", "EVIL-TWIN DETECTOR",
    "Flags an SSID seen with mismatched security (open vs WEP vs WPA), and, with an optional trusted_aps.csv on the SD card, any trusted SSID appearing on an unrecognized BSSID. Passive only.",
    rogueEnter, rogueLeave, rogueLoop, rogueBack
};

