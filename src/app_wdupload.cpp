#include "app_wdupload.h"
#include "app_common.h"
#include "app_netrecon.h"
#include "wdupload.h"
#include "settings_backup.h"
#include <vector>
#include <sys/time.h>

static bool wdupGetNetwork(char *ssid, size_t ssidSz, char *pass, size_t passSz)
{
    netLoadCreds();
    if (!netCredsOk) return false;
    snprintf(ssid, ssidSz, "%s", netSsid);
    snprintf(pass, passSz, "%s", netPass);
    return true;
}

static void wdupWifiConnect(const char *ssid, const char *pass)
{
    WiFi.disconnect();
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, pass);
}

static void wdupWifiDisconnect()
{
    WiFi.disconnect();
}

static const int UP_MAX_JOBS = 60;
static void wdupPendingList(WdService s, size_t minBytes, std::vector<String> &out, int max)
{
    String names[UP_MAX_JOBS];
    int n = wdupCollect(s, minBytes, names, max);
    for (int i = 0; i < n; i++) out.push_back(names[i]);
}


enum UpPhase { UP_IDLE, UP_CONNECT, UP_CLOCK, UP_SEND, UP_DONE };
struct UpJob { WdService svc; std::vector<String> names; bool single; };

static lv_obj_t *upScr, *upHead, *upInfo, *upLogLabel;
static UpPhase   upPhase = UP_IDLE;
static std::vector<UpJob> upJobs;
static size_t    upIdx = 0;
static uint32_t  upSince = 0;
static int       upOk = 0, upFail = 0, upPendW = 0, upPendD = 0;
static bool      upAuthBad[2] = {false, false};
static String    upLines[9];

static size_t upMinBytes() { return strlen(WIGLE_HEADER) + 20; }

static void upLog(const String &s)
{
    for (int k = 8; k > 0; k--) upLines[k] = upLines[k - 1];
    upLines[0] = s;
}

static void upRefreshCounts()
{
    upPendW = sdOk && wdupHasKey(WDUP_WIGLE) ? wdupPending(WDUP_WIGLE, upMinBytes()) : 0;
    upPendD = sdOk && wdupHasKey(WDUP_WDG)   ? wdupPending(WDUP_WDG, upMinBytes())   : 0;
}

static void upSetClockFromGps()
{
    if (!gpsClockValid()) return;
    struct tm t = {};
    t.tm_year = ::instance.gps.date.year() - 1900;
    t.tm_mon  = ::instance.gps.date.month() - 1;
    t.tm_mday = ::instance.gps.date.day();
    t.tm_hour = ::instance.gps.time.hour();
    t.tm_min  = ::instance.gps.time.minute();
    t.tm_sec  = ::instance.gps.time.second();
    struct timeval tv = { mktime(&t), 0 };
    settimeofday(&tv, nullptr);
}

static void upFinish(const char *why)
{
    upPhase = UP_DONE;
    if (why) upLog(String("#" HEX_YEL " ") + why + "#");
    upRefreshCounts();
}

static void upStart()
{
    if (upPhase != UP_IDLE && upPhase != UP_DONE) return;
    if (!sdOk) { toast("#" HEX_MAG " NO SD CARD#"); return; }
    wdupImportKeys();
    if (sdOk) settingsBackupNow();

    upJobs.clear();
    upIdx = 0;
    upOk = upFail = 0;
    upAuthBad[0] = upAuthBad[1] = false;

    char ssid[33], pass[65];
    if (!wdupGetNetwork(ssid, sizeof(ssid), pass, sizeof(pass))) {
        upFinish("No Wi-Fi credentials in /loot/network.csv");
        return;
    }

    if (wdupHasKey(WDUP_WIGLE)) {
        UpJob j; j.svc = WDUP_WIGLE; j.single = false;
        wdupPendingList(WDUP_WIGLE, upMinBytes(), j.names, UP_MAX_JOBS);
        if (!j.names.empty()) upJobs.push_back(j);
    }
    if (wdupHasKey(WDUP_WDG)) {
        UpJob j; j.svc = WDUP_WDG; j.single = false;
        wdupPendingList(WDUP_WDG, upMinBytes(), j.names, UP_MAX_JOBS);
        if (!j.names.empty()) upJobs.push_back(j);
    }

    if (upJobs.empty()) {
        upFinish("Nothing pending, or no API keys");
        return;
    }

    upLog(String("#" HEX_CYAN " joining ") + uiSafe(String(ssid)) + "#");
    wdupWifiConnect(ssid, pass[0] ? pass : nullptr);
    upPhase = UP_CONNECT;
    upSince = millis();
}

static void upCancel()
{
    if (upPhase == UP_IDLE || upPhase == UP_DONE) return;
    wdupWifiDisconnect();
    upFinish("Cancelled");
}

static void upUpdateUi()
{
    const char *st = upPhase == UP_IDLE    ? "IDLE"
                   : upPhase == UP_CONNECT ? "CONNECTING"
                   : upPhase == UP_CLOCK   ? "SYNCING CLOCK"
                   : upPhase == UP_SEND    ? "SENDING" : "DONE";
    uint32_t col = upPhase == UP_DONE ? C_GREEN : (upPhase == UP_IDLE ? C_DIM : C_CYAN);
    lv_label_set_text_fmt(upHead, "#%06X %s#", col, st);

    int totalPending = 0;
    for (auto &j : upJobs) totalPending += j.names.size();

    char ssid[33], pass[65];
    bool haveNet = wdupGetNetwork(ssid, sizeof(ssid), pass, sizeof(pass));
    lv_label_set_text_fmt(upInfo,
        "#" HEX_DIM " WI-FI# %s  (%s)\n"
        "#" HEX_DIM " WIGLE KEY# %s   #" HEX_DIM " WDGWARS KEY# %s\n"
        "#" HEX_DIM " PENDING# WiGLE %d   WDGWars %d\n"
        "#" HEX_DIM " THIS RUN# OK %d   FAIL %d   REMAIN %d",
        haveNet ? uiSafe(String(ssid)).c_str() : "none",
        WiFi.status() == WL_CONNECTED ? "ONLINE" : "OFFLINE",
        wdupHasKey(WDUP_WIGLE) ? "OK" : "NONE",
        wdupHasKey(WDUP_WDG)   ? "OK" : "NONE",
        upPendW, upPendD,
        upOk, upFail, totalPending);

    String log;
    for (int k = 0; k < 9; k++) if (upLines[k].length()) log += upLines[k] + "\n";
    lv_label_set_text(upLogLabel, log.c_str());
}

void upBuildUi()
{
    upScr = themeNewScreen();
    themeAddBgLeft(upScr);

    upHead = lv_label_create(upScr);
    lv_label_set_recolor(upHead, true);
    lv_obj_set_style_text_font(upHead, &lv_font_montserrat_20, 0);
    lv_obj_align(upHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(upScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(upScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    upInfo = lv_label_create(upScr);
    lv_label_set_recolor(upInfo, true);
    lv_obj_set_style_text_font(upInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(upInfo, COL_W);
    lv_obj_align(upInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    lv_obj_t *hint = lv_label_create(upScr);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(hint, "U / PRESS = START   S = CANCEL");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(upScr);

    lv_obj_t *panel = lv_obj_create(upScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 8, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    upLogLabel = lv_label_create(panel);
    lv_label_set_recolor(upLogLabel, true);
    lv_obj_set_style_text_font(upLogLabel, &lv_font_montserrat_12, 0);
    lv_label_set_long_mode(upLogLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(upLogLabel, MAP_W - 16);
    lv_obj_align(upLogLabel, LV_ALIGN_TOP_LEFT, 0, 0);
}

static void upEnter()
{
    if (!upScr) upBuildUi();
    upPhase = UP_IDLE;
    for (int k = 0; k < 9; k++) upLines[k] = "";
    wdupImportKeys();
    upRefreshCounts();
    lv_screen_load(upScr);
    upUpdateUi();
    if (upAutoStart) { upAutoStart = false; upStart(); }
}

static void upLeave()
{
    upCancel();
}

static bool upBack() { return false; }

static void upLoop(char c, int, bool press)
{
    if (c == 'u' || c == 'U' || press) upStart();
    else if (c == 's' || c == 'S') upCancel();

    if (upPhase == UP_CONNECT) {
        if (WiFi.status() == WL_CONNECTED) {
            upLog(String("#" HEX_GREEN " connected# ") + WiFi.localIP().toString());
            upSetClockFromGps();
            configTime(0, 0, "pool.ntp.org", "time.google.com");
            upPhase = UP_CLOCK;
            upSince = millis();
        } else if (millis() - upSince > 20000) {
            upFinish("Wi-Fi connection timed out");
        }
    } else if (upPhase == UP_CLOCK) {
        time_t now = time(nullptr);
        if (now > 1735689600) {
            upLog("#" HEX_GREEN " clock set#");
            upPhase = UP_SEND;
            upIdx = 0;
        } else if (millis() - upSince > 10000) {
            upLog("#" HEX_YEL " NTP timed out# trying anyway");
            upPhase = UP_SEND;
            upIdx = 0;
        }
    } else if (upPhase == UP_SEND) {
        while (upIdx < upJobs.size() && upJobs[upIdx].names.empty()) upIdx++;
        if (upIdx >= upJobs.size()) {
            wdupWifiDisconnect();
            upFinish(upFail ? "Finished with errors" : "All uploads complete");
        } else {
            UpJob &j = upJobs[upIdx];
            int si = j.svc == WDUP_WIGLE ? 0 : 1;
            if (upAuthBad[si]) {
                upFail += j.names.size();
                j.names.clear();
            } else {
                bool merge = !j.single && j.names.size() > 1;
                int took = 1;
                String sendName;
                if (merge) {
                    sendName = j.svc == WDUP_WIGLE ? "merged_wigle.csv" : "merged_wdg.csv";
                    took = wdupMerge(j.names.data(), (int)j.names.size(), sendName, 40 * 1024 * 1024);
                    if (took <= 1) { merge = false; sendName = j.names[0]; took = 1; }
                } else {
                    sendName = j.names[0];
                }

                const char *tag = (j.svc == WDUP_WIGLE ? "WiGLE: " : "WDGWars: ");
                String fn = sendName;
                int sl = fn.lastIndexOf('/');
                if (sl >= 0) fn = fn.substring(sl + 1);

                upUpdateUi();
                lv_label_set_text(upLogLabel, (String("#" HEX_CYAN " sending...# ") + tag).c_str());
                lv_timer_handler();
                String msg;
                bool ok = wdupUpload(j.svc, sendName, msg, !merge);
                if (merge) wdupRemove(sendName);
                if (ok) {
                    if (merge) for (int k = 0; k < took; k++) wdupMarkUploaded(j.svc, j.names[k]);
                    j.names.erase(j.names.begin(), j.names.begin() + took);
                    upOk += took;
                } else {
                    bool fatal = msg.indexOf("bad API") >= 0 || msg.indexOf("rate limit") >= 0;
                    if (fatal) upAuthBad[si] = true;
                    if (merge && !fatal) j.single = true;
                    else { j.names.erase(j.names.begin()); upFail++; }
                }
                upLog(String(ok ? "#" HEX_GREEN " OK# " : "#" HEX_MAG " FAIL# ") + uiSafe(tag) + (ok ? "" : " " + uiSafe(msg)));
            }
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) { lastUi = millis(); upUpdateUi(); }
}

const App appWdUpload = {
    "WD UPLOAD", "WIGLE + WDGWARS",
    "Uploads finished wardrive, BLE and core CSVs to WiGLE and WDGWars over HTTPS, once each, using the Wi-Fi in /loot/network.csv. Put API keys in /loot text files; see the README.",
    upEnter, upLeave, upLoop, upBack
};

