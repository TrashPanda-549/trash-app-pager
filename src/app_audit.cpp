// Audit Report, ported into the modular app layout. Scans Wi-Fi, classifies each AP's security and, on
// a press, writes a findings report to /loot/report-NNNN.txt. Receive only.
#include "app_audit.h"
#include "app_common.h"
#include <string.h>
static const uint32_t PASSIVE_MS_PER_CH = 300;   // passive dwell per channel during a scan

// ---------- Audit Report app (blue team) ----------
// Scans Wi-Fi, classifies each AP's security, and on a press writes a findings report to the SD card
// (/loot/report-NNNN.txt): every AP with its security, and counts of open / WEP / weak networks - a
// quick pentest deliverable. Receive only.

static const int AU_MAX = 48;
struct AuAp { char ssid[33]; uint8_t bssid[6]; uint8_t ch; int8_t rssi; uint8_t sec; };
static AuAp      auAps[AU_MAX];
static int       auCount = 0;
static bool      auScanning = false;
static int       auOpen = 0, auWep = 0, auWpa = 0, auWpa2 = 0, auWpa3 = 0;
static uint32_t  auScans = 0;
static char      auSaved[24];
static lv_obj_t *auScr, *auHead, *auInfo, *auHint, *auDetail;

static const char *AU_SEC[] = {"OPEN", "WEP", "WPA", "WPA2", "WPA3", "OTHER"};

static uint8_t auSec(wifi_auth_mode_t m)
{
    if (m == WIFI_AUTH_OPEN) return 0;
    if (m == WIFI_AUTH_WEP)  return 1;
    if (m == WIFI_AUTH_WPA_PSK) return 2;
    if (m == WIFI_AUTH_WPA2_PSK || m == WIFI_AUTH_WPA_WPA2_PSK) return 3;
    if (m == WIFI_AUTH_WPA3_PSK || m == WIFI_AUTH_WPA2_WPA3_PSK) return 4;
    return 5;
}

static void auHandleScanResult()
{
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    auScanning = false;
    auScans++;
    auCount = 0;
    auOpen = auWep = auWpa = auWpa2 = auWpa3 = 0;
    for (int i = 0; i < n && auCount < AU_MAX; i++) {
        uint8_t *b = WiFi.BSSID(i);
        if (!b) continue;
        AuAp &a = auAps[auCount++];
        String s = WiFi.SSID(i);
        snprintf(a.ssid, sizeof(a.ssid), "%s", s.length() ? uiSafe(s).c_str() : "(hidden)");
        memcpy(a.bssid, b, 6);
        a.ch = WiFi.channel(i);
        a.rssi = WiFi.RSSI(i);
        a.sec = auSec(WiFi.encryptionType(i));
        switch (a.sec) {
            case 0: auOpen++; break; case 1: auWep++; break; case 2: auWpa++; break;
            case 3: auWpa2++; break; case 4: auWpa3++; break; default: break;
        }
    }
    WiFi.scanDelete();
}

static void auWriteReport()
{
    if (!sdOk) { toast("#" HEX_RED " NO SD#"); return; }
    SD.mkdir("/loot");
    char path[32];
    for (int i = 1; i < 10000; i++) { snprintf(path, sizeof(path), "/loot/report-%04d.txt", i); if (!SD.exists(path)) break; }
    File f = SD.open(path, FILE_WRITE);
    if (!f) { toast("#" HEX_RED " WRITE FAILED#"); return; }
    f.printf("Trash App Wi-Fi audit report\n");
    if (instance.gps.date.isValid())
        f.printf("Date: %04u-%02u-%02u %02u:%02u UTC\n", instance.gps.date.year(), instance.gps.date.month(),
                 instance.gps.date.day(), instance.gps.time.hour(), instance.gps.time.minute());
    f.printf("APs: %d   OPEN: %d   WEP: %d   WPA: %d   WPA2: %d   WPA3: %d\n\n", auCount, auOpen, auWep, auWpa, auWpa2, auWpa3);
    f.printf("SSID,BSSID,CH,RSSI,SECURITY,NOTE\n");
    for (int i = 0; i < auCount; i++) {
        const AuAp &a = auAps[i];
        const char *note = (a.sec == 0 || a.sec == 1) ? "WEAK" : "";
        f.printf("%s,%02X:%02X:%02X:%02X:%02X:%02X,%u,%d,%s,%s\n",
                 a.ssid, a.bssid[0],a.bssid[1],a.bssid[2],a.bssid[3],a.bssid[4],a.bssid[5],
                 a.ch, a.rssi, AU_SEC[a.sec], note);
    }
    f.close();
    snprintf(auSaved, sizeof(auSaved), "%s", path + 6);   // drop "/loot/"
    char t[48]; snprintf(t, sizeof(t), "#" HEX_GREEN " SAVED %s#", auSaved); toast(t);
}

static void auUpdateUi()
{
    lv_label_set_text(auHead, "#" HEX_CYAN " AUDIT#");
    lv_label_set_text_fmt(auInfo, "#" HEX_DIM " APS# %u   #" HEX_DIM " SCANS# %u\n#" HEX_RED " WEAK# %u#" HEX_DIM " (open+wep)#",
        (unsigned)auCount, (unsigned)auScans, (unsigned)(auOpen + auWep));
    lv_label_set_text_fmt(auDetail,
        "#" HEX_DIM " SECURITY MIX#\n\n"
        "#" HEX_RED " OPEN# %d\n#" HEX_YEL " WEP# %d\n#" HEX_DIM " WPA# %d\n#" HEX_GREEN " WPA2# %d\n#" HEX_GREEN " WPA3# %d\n\n"
        "Press to save a report to\n/loot/%s\n\n%s",
        auOpen, auWep, auWpa, auWpa2, auWpa3,
        "report-NNNN.txt",
        auSaved[0] ? auSaved : "(none saved yet)");
}

void auBuildUi()
{
    auScr = themeNewScreen();
    themeAddBgLeft(auScr);
    auHead = lv_label_create(auScr);
    lv_label_set_recolor(auHead, true);
    lv_obj_set_style_text_font(auHead, &lv_font_montserrat_20, 0);
    lv_obj_align(auHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(auScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(auScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);
    auInfo = lv_label_create(auScr);
    lv_label_set_recolor(auInfo, true);
    lv_obj_set_style_text_font(auInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(auInfo, COL_W);
    lv_obj_align(auInfo, LV_ALIGN_TOP_LEFT, 5, 38);
    auHint = lv_label_create(auScr);
    lv_obj_set_style_text_font(auHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(auHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(auHint, "PRESS SAVE REPORT   BACK EXIT");
    lv_obj_align(auHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);
    themeDivider(auScr);
    lv_obj_t *panel = lv_obj_create(auScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    auDetail = lv_label_create(panel);
    lv_label_set_recolor(auDetail, true);
    lv_obj_set_style_text_font(auDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(auDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(auDetail, MAP_W - 20);
}

static void auEnter() { auCount = 0; auScans = 0; auOpen = auWep = auWpa = auWpa2 = auWpa3 = 0; auSaved[0] = 0; lv_screen_load(auScr); auUpdateUi(); }
static void auLeave() { if (auScanning) { WiFi.scanDelete(); auScanning = false; } }
static bool auBack() { return false; }

static void auLoop(char /*c*/, int /*wheel*/, bool press)
{
    if (press) auWriteReport();
    if (!isWifiScanningActive()) {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
        auScanning = true;
    }
    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); auUpdateUi(); }
}


bool auIsScanning() { return auScanning; }
void auPollScan()   { auHandleScanResult(); }

const App appAudit = {
    "AUDIT REPORT", "FINDINGS TO SD",
    "Scans Wi-Fi, classifies each AP's security, and on a press writes a findings report (open / WEP / weak networks and counts) to /loot/report-NNNN.txt. Receive only.",
    auEnter, auLeave, auLoop, auBack
};
