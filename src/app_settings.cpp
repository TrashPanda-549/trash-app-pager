#include "app_settings.h"
#include "app_common.h"
#include "app_netrecon.h"
#include "app_flock.h"
#include "settings_backup.h"
#include "meshcore_node.h"
#include "wdupload.h"
#include <Preferences.h>

static Preferences prefs;
static const uint32_t PASSIVE_MS_PER_CH = 300;
const uint32_t SETTINGS_TIMEOUT_MS[] = {0, 15000, 30000, 60000, 120000, 300000};
static const char    *SETTINGS_TIMEOUT_LABEL[] = {"OFF", "15S", "30S", "60S", "2M", "5M"};
const int      SETTINGS_TIMEOUT_COUNT = sizeof(SETTINGS_TIMEOUT_MS) / sizeof(SETTINGS_TIMEOUT_MS[0]);
uint8_t   settingsBrightness = DEVICE_MAX_BRIGHTNESS_LEVEL;   // 1..16 on this board
int       settingsTimeoutIdx = 3;                              // default 60S

static int       setRow = 0;            // which settings row is highlighted: 0 brightness, 1 timeout, 2 wifi, 3 meshcore
static bool      setAdjusting = false;   // true while the wheel adjusts the highlighted row's value
static bool      setWifiConnecting = false;
static uint32_t  setWifiStartMs = 0;

// Scan-and-pick flow for the Wi-Fi row: press it to scan, pick an AP from the results, type a
// password if it needs one (the device's real keyboard types into an on-screen field - nothing
// virtual). A successful connection is saved to /loot/network.csv so it reconnects instantly next
// time, and so Net Recon picks up the same credentials.
enum SetWifiPhase { SWF_IDLE, SWF_SCANNING, SWF_LIST, SWF_PASSWORD };
struct SetApCand { char ssid[33]; bool open; int rssi; };
static const int    SETWIFI_MAX = 20;
static SetWifiPhase setWifiPhase = SWF_IDLE;
static bool          setWifiScanning = false;
static SetApCand     setWifiCands[SETWIFI_MAX];
static int           setWifiCandCount = 0, setWifiSel = 0, setWifiTop = 0;
static char          setWifiConnectSsid[33] = "";
static lv_obj_t      *setWifiTa;   // password entry field, shown only during SWF_PASSWORD

// MeshCore row: NODE NAME, CHANNEL NAME and CHANNEL KEY, each pressed into its own text edit on
// the same shared setWifiTa field (never both in use at once, so sharing it is fine).
enum SetMeshPhase { SMC_IDLE, SMC_LIST, SMC_NAME, SMC_CHNAME, SMC_CHPSK };
static SetMeshPhase setMeshPhase = SMC_IDLE;
static int           setMeshSel = 0;

// UPLOAD KEYS row: type the WiGLE name/token and the WDGWars key straight into the Pager (same shared
// text field, hidden as you type). Values are never shown back; the list only says SET or NOT SET.
// POWER opens a short list (shut down / sleep / restart). Each needs a second press within five seconds, so a
// stray press can't switch the Pager off.
static bool     setPowerList = false;
static int      setPowerSel = 0, setPowerArm = -1;
static uint32_t setPowerArmUntil = 0;
static const char *POWER_NAME[3] = {"SHUT DOWN", "SLEEP", "RESTART"};
static bool setThemeList = false;   // THEME opens a list of palettes; press applies one (the Pager then restarts)
static int  setThemeSel = 0;
enum SetKeyPhase { SUK_IDLE, SUK_LIST, SUK_EDIT };
static SetKeyPhase setKeyPhase = SUK_IDLE;
static int           setKeySel = 0;     // 0 WiGLE name, 1 WiGLE token, 2 WDGWars key
static const char *SET_KEY_LABEL[3] = {"WIGLE NAME", "WIGLE TOKEN", "WDGWARS KEY"};

bool mcNoteOn = true;

void mcNoteSave()
{
    Preferences p;
    p.begin("wd", false);
    p.putUChar("mcnote", mcNoteOn ? 1 : 0);
    p.end();
    if (sdOk) settingsBackupNow();
}


bool setWifiIsScanning()
{
    return setWifiScanning;
}

// ---------- Settings app ----------

static lv_obj_t *setScr, *setHead, *setHint;
static const int SET_ROWS = 5;     // rows on screen
static const int SET_TOTAL = 8;    // rows in the list; the window scrolls when you go past the fifth
static int       setTop = 0;       // first row shown
static uint32_t  restartAtMs = 0;  // set when a theme change needs a reboot to apply
static lv_obj_t *setRowBox[SET_ROWS], *setRowBar[SET_ROWS], *setRowText[SET_ROWS];
static lv_obj_t *setDetail;

void settingsSave()
{
    prefs.putUChar("bright", settingsBrightness);
    prefs.putUChar("timeout", (uint8_t)settingsTimeoutIdx);
}

void settingsLoad()
{
    prefs.begin("settings", false);
    settingsBrightness = prefs.getUChar("bright", DEVICE_MAX_BRIGHTNESS_LEVEL);
    if (settingsBrightness < 1 || settingsBrightness > DEVICE_MAX_BRIGHTNESS_LEVEL) settingsBrightness = DEVICE_MAX_BRIGHTNESS_LEVEL;
    settingsTimeoutIdx = prefs.getUChar("timeout", 3);
    if (settingsTimeoutIdx < 0 || settingsTimeoutIdx >= SETTINGS_TIMEOUT_COUNT) settingsTimeoutIdx = 3;
}

// Overwrites /loot/network.csv with one line - the same format Net Recon reads - so a connection
// made here reconnects instantly next time and Net Recon picks up the same credentials.
// Known networks: /loot/network.csv holds up to 5 lines of "SSID,PASSWORD". The first line is the one
// Net Recon and WD Upload use; the Pager also joins whichever known network is in range by itself.
struct KnownNet { char ssid[33]; char pass[65]; };
static const int KNOWN_MAX = 5;
static KnownNet knownNets[KNOWN_MAX];
static int      knownCount = 0;

static void knownLoad()
{
    knownCount = 0;
    if (!sdOk) return;
    File f = SD.open("/loot/network.csv", FILE_READ);
    if (!f) return;
    while (f.available() && knownCount < KNOWN_MAX) {
        String line = f.readStringUntil('\n');
        line.trim();
        int comma = line.indexOf(',');
        if (comma < 1) continue;
        KnownNet &k = knownNets[knownCount];
        snprintf(k.ssid, sizeof(k.ssid), "%s", line.substring(0, comma).c_str());
        snprintf(k.pass, sizeof(k.pass), "%s", line.substring(comma + 1).c_str());
        knownCount++;
    }
    f.close();
}

// Saves a network as the first line, keeping the others (and dropping an older line for the same SSID).
static void saveNetworkCreds(const char *ssid, const char *pass)
{
    if (!sdOk) return;
    knownLoad();
    KnownNet list[KNOWN_MAX];
    int n = 0;
    snprintf(list[n].ssid, sizeof(list[n].ssid), "%s", ssid);
    snprintf(list[n].pass, sizeof(list[n].pass), "%s", pass);
    n++;
    for (int i = 0; i < knownCount && n < KNOWN_MAX; i++)
        if (strcmp(knownNets[i].ssid, ssid) != 0) list[n++] = knownNets[i];
    SD.mkdir("/loot");
    SD.remove("/loot/network.csv");   // FILE_WRITE's append-vs-truncate behavior isn't worth trusting
    File f = SD.open("/loot/network.csv", FILE_WRITE);
    if (!f) return;
    for (int i = 0; i < n; i++) f.printf("%s,%s\n", list[i].ssid, list[i].pass);
    f.close();
}

// Auto-connect: from the main menu, when not connected, scan for the known networks and join the
// strongest one in range. Retries every minute. It never runs while an app is open (apps own the
// radio), and a Disconnect from Settings switches it off until you connect again or reboot.
enum AutoWifi { AW_IDLE, AW_SCANNING, AW_CONNECTING };
static AutoWifi awState = AW_IDLE;
static uint32_t awSince = 0, awNextTry = 0;
static bool     awUserOff = false;

void autoWifiStop()
{
    if (awState == AW_SCANNING) WiFi.scanDelete();
    awState = AW_IDLE;
}

void autoWifiTick()
{
    uint32_t now = millis();
    if (awUserOff || !sdOk) return;
    if (WiFi.status() == WL_CONNECTED) { awState = AW_IDLE; return; }

    if (awState == AW_IDLE) {
        if (now < awNextTry || isWifiScanningActive()) return;
        knownLoad();
        if (!knownCount) { awNextTry = now + 60000; return; }
        WiFi.scanNetworks(true, true, false, 120);
        awState = AW_SCANNING;
        awSince = now;
    } else if (awState == AW_SCANNING) {
        int n = WiFi.scanComplete();
        if (n == WIFI_SCAN_RUNNING) {
            if (now - awSince > 15000) { WiFi.scanDelete(); awState = AW_IDLE; awNextTry = now + 60000; }
            return;
        }
        int best = -1, bestRssi = -1000;
        for (int i = 0; i < n; i++) {
            flockIdleScanEntry(i);   // COPS+ROBBERS: Flock matches seen from the menu pop up and log
            String s = WiFi.SSID(i);
            for (int k = 0; k < knownCount; k++)
                if (s == knownNets[k].ssid && WiFi.RSSI(i) > bestRssi) { best = k; bestRssi = WiFi.RSSI(i); }
        }
        WiFi.scanDelete();
        if (best < 0) { awState = AW_IDLE; awNextTry = now + 30000; return; }   // none in range right now
        WiFi.disconnect();
        WiFi.begin(knownNets[best].ssid, knownNets[best].pass[0] ? knownNets[best].pass : nullptr);
        awState = AW_CONNECTING;
        awSince = now;
    } else {   // AW_CONNECTING
        if (now - awSince > 15000) { WiFi.disconnect(); awState = AW_IDLE; awNextTry = now + 60000; }
    }
}

void setWifiHandleScanResult()
{
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    setWifiScanning = false;
    setWifiCandCount = 0;
    netLoadCreds();   // so the already-known network, if in range, can be preselected and pre-filled
    int preselect = 0;
    for (int i = 0; i < n && setWifiCandCount < SETWIFI_MAX; i++) {
        String ssid = WiFi.SSID(i);
        if (!ssid.length()) continue;   // hidden/blank SSIDs can't be meaningfully picked by name
        int idx = setWifiCandCount++;
        strncpy(setWifiCands[idx].ssid, uiSafe(ssid).c_str(), sizeof(setWifiCands[idx].ssid) - 1);
        setWifiCands[idx].open = WiFi.encryptionType(i) == WIFI_AUTH_OPEN;
        setWifiCands[idx].rssi = WiFi.RSSI(i);
        if (netCredsOk && strcmp(netSsid, setWifiCands[idx].ssid) == 0) preselect = idx;
    }
    WiFi.scanDelete();
    setWifiSel = preselect;
    setWifiTop = setWifiSel >= 3 ? setWifiSel - 2 : 0;
    if (setWifiCandCount > 0) {
        setWifiPhase = SWF_LIST;
    } else {
        setWifiPhase = SWF_IDLE;
        toast("#" HEX_MAG " NO APS FOUND#");
    }
}

// Settings has several different headers depending on phase - route all of them through here so
// an active toast (set via toast()) temporarily overrides whichever one would otherwise show,
// same as every other app's own head/status label already does.
static void setHeadText(const char *txt)
{
    lv_label_set_text(setHead, millis() < toastUntil ? toastText : txt);
}

static void settingsUpdateUi()
{
    if (setWifiPhase == SWF_PASSWORD) {
        lv_obj_clear_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
        setHeadText("#" HEX_CYAN " ENTER PASSWORD#");
        for (int r = 0; r < SET_ROWS; r++) {
            lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], LV_OPA_TRANSP, 0);
        }
        lv_label_set_text_fmt(setDetail, "#" HEX_CYAN " %s#", setWifiConnectSsid);
        lv_label_set_text(setHint, "TYPE ON THE KEYBOARD   ENTER CONNECTS   BACKSPACE DELETES");
        return;
    }
    lv_obj_add_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);

    if (setWifiPhase == SWF_SCANNING) {
        setHeadText("#" HEX_CYAN " SCANNING...#");
        for (int r = 0; r < SET_ROWS; r++) {
            lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], LV_OPA_TRANSP, 0);
        }
        lv_label_set_text(setDetail, "#" HEX_DIM " LOOKING FOR NEARBY APS...#");
        lv_label_set_text(setHint, "BACKSPACE CANCELS");
        return;
    }

    if (setWifiPhase == SWF_LIST) {
        setHeadText("#" HEX_CYAN " SELECT AP#");
        for (int r = 0; r < 3; r++) {
            int idx = setWifiTop + r;
            bool used = idx < setWifiCandCount;
            bool sel = used && idx == setWifiSel;
            if (used) {
                lv_label_set_text_fmt(setRowText[r], "#%s %s# %s", sel ? HEX_CYAN : HEX_DIM,
                    setWifiCands[idx].open ? "OPEN" : "LOCK", setWifiCands[idx].ssid);
            } else {
                lv_label_set_text(setRowText[r], "");
            }
            lv_obj_set_style_bg_opa(setRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        for (int r = 3; r < SET_ROWS; r++) {
            lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], LV_OPA_TRANSP, 0);
        }
        if (setWifiCandCount > 0) {
            const SetApCand &cand = setWifiCands[setWifiSel];
            lv_label_set_text_fmt(setDetail, "#" HEX_CYAN " %s#\n\n%s   %d dBm\n\n#" HEX_DIM " PRESS TO CONNECT#",
                cand.ssid, cand.open ? "OPEN NETWORK" : "SECURED - NEEDS A PASSWORD", cand.rssi);
        }
        lv_label_set_text(setHint, "WHEEL SELECT   PRESS CONNECT   BACKSPACE CANCELS");
        return;
    }

    if (setPowerList) {
        lv_obj_add_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
        setHeadText("#" HEX_CYAN " POWER#");
        bool armed = setPowerArm >= 0 && millis() < setPowerArmUntil;
        for (int r = 0; r < SET_ROWS; r++) {
            bool used = r < 3;
            bool sel = used && r == setPowerSel;
            if (used) lv_label_set_text_fmt(setRowText[r], "#%06X %s%s#", sel ? C_TEXT : C_DIM, POWER_NAME[r], (armed && setPowerArm == r) ? "   PRESS AGAIN" : "");
            else lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        lv_label_set_text(setDetail, setPowerSel == 0
            ? "#" HEX_DIM " SHUT DOWN#\n\nSwitches the Pager off completely. Press the power button, or plug in USB-C, to start it again. If USB-C is already plugged in, the Pager cannot switch itself off and will say so."
            : setPowerSel == 1
            ? "#" HEX_DIM " SLEEP#\n\nTurns the screen and radios off and sleeps. Press the BOOT button to wake it. Uses very little battery."
            : "#" HEX_DIM " RESTART#\n\nReboots the Pager into the app.");
        lv_label_set_text(setHint, "WHEEL SELECT   PRESS TWICE   BACK CANCELS");
        return;
    }

    if (setThemeList) {
        lv_obj_add_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
        setHeadText("#" HEX_CYAN " THEME#");
        for (int r = 0; r < SET_ROWS; r++) {
            bool used = r < themeCount();
            bool sel = used && r == setThemeSel;
            if (used) lv_label_set_text_fmt(setRowText[r], "#%06X %s%s#", sel ? C_TEXT : C_DIM, themeName(r), r == themeIndex() ? "   IN USE" : "");
            else lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        lv_label_set_text(setDetail, "#" HEX_DIM " PRESS TO APPLY#\n\nThe Pager restarts to\nswitch theme. Backspace\ncancels without changing\nanything.");
        lv_label_set_text(setHint, "WHEEL SELECT   PRESS APPLY   BACK CANCELS");   // short enough not to clip
        return;
    }

    if (setKeyPhase == SUK_EDIT) {
        lv_obj_clear_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
        char hdr[40];
        snprintf(hdr, sizeof(hdr), "#" HEX_CYAN " %s#", SET_KEY_LABEL[setKeySel]);
        setHeadText(hdr);
        for (int r = 0; r < SET_ROWS; r++) {
            lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], LV_OPA_TRANSP, 0);
        }
        lv_label_set_text(setDetail, "#" HEX_DIM " Shown while you type, never\nshown again. Enter on an empty\nfield clears this key.#");
        lv_label_set_text(setHint, "TYPE ON THE KEYBOARD   ENTER SAVES   BACKSPACE DELETES");
        return;
    }

    if (setKeyPhase == SUK_LIST) {
        lv_obj_add_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
        setHeadText("#" HEX_CYAN " UPLOAD KEYS#");
        for (int r = 0; r < SET_ROWS; r++) {
            bool used = r < 3;
            bool sel = used && r == setKeySel;
            if (used) lv_label_set_text_fmt(setRowText[r], "#%06X %s  %s#", sel ? C_TEXT : C_DIM, SET_KEY_LABEL[r], wdupKeySet(r) ? "SET" : "NOT SET");
            else lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        lv_label_set_text(setDetail,
            "#" HEX_DIM " PRESS TO TYPE A KEY#\n\nFor WD UPLOAD. WiGLE needs the\nAPI name and token from your\naccount page; WDGWars needs its\nAPI key. Saved in the Pager's\nmemory and backed up to the\nSD card.");
        lv_label_set_text(setHint, "WHEEL SELECT   PRESS EDIT   BACKSPACE CANCELS");
        return;
    }

    if (setMeshPhase == SMC_NAME || setMeshPhase == SMC_CHNAME || setMeshPhase == SMC_CHPSK) {
        lv_obj_clear_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
        const char *what = setMeshPhase == SMC_NAME ? "NODE NAME"
                          : setMeshPhase == SMC_CHNAME ? "CHANNEL NAME" : "CHANNEL KEY (BASE64)";
        char hdr[32];
        snprintf(hdr, sizeof(hdr), "#" HEX_CYAN " %s#", what);
        setHeadText(hdr);
        for (int r = 0; r < SET_ROWS; r++) {
            lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], LV_OPA_TRANSP, 0);
        }
        lv_label_set_text(setDetail, setMeshPhase == SMC_CHPSK
            ? "#" HEX_DIM " Base64, 16 or 32 bytes decoded#" : "");
        lv_label_set_text(setHint, "TYPE ON THE KEYBOARD   ENTER SAVES   BACKSPACE DELETES");
        return;
    }

    if (setMeshPhase == SMC_LIST) {
        lv_obj_add_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
        setHeadText("#" HEX_CYAN " MESHCORE#");
        char r0[40], r1[40], r2[48];
        snprintf(r0, sizeof(r0), "NODE NAME  %s", mcnNodeName());
        snprintf(r1, sizeof(r1), "CHANNEL NAME  %s", mcnChannelName());
        snprintf(r2, sizeof(r2), "CHANNEL KEY  %.12s...", mcnChannelPsk());
        const char *labels[3] = {r0, r1, r2};
        for (int r = 0; r < 3; r++) {
            bool sel = r == setMeshSel;
            lv_label_set_text_fmt(setRowText[r], "#%06X %s#", sel ? C_TEXT : C_DIM, labels[r]);
            lv_obj_set_style_bg_opa(setRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        for (int r = 3; r < SET_ROWS; r++) {
            lv_label_set_text(setRowText[r], "");
            lv_obj_set_style_bg_opa(setRowBox[r], LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(setRowBar[r], LV_OPA_TRANSP, 0);
        }
        lv_label_set_text(setDetail,
            "#" HEX_DIM " PRESS TO EDIT#\n\nNode name shows up as the\nsender on chat messages.\nChannel name + key together\npick which MeshCore channel\nthis device joins - change\nboth to match a private one,\nor leave as-is for the\ndefault public channel.");
        lv_label_set_text(setHint, "WHEEL SELECT   PRESS EDIT   BACKSPACE CANCELS");
        return;
    }

    // SWF_IDLE / SMC_IDLE: the normal 4-row view.
    lv_obj_add_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
    setHeadText("#" HEX_CYAN " SETTINGS#");

    char row0[32], row1[32], row2[40], row3[32], row4[40], row5[40], row6[40], row7[40];
    snprintf(row0, sizeof(row0), "BRIGHTNESS  %u/%u", settingsBrightness, (unsigned)DEVICE_MAX_BRIGHTNESS_LEVEL);
    snprintf(row1, sizeof(row1), "SCREEN TIMEOUT  %s", SETTINGS_TIMEOUT_LABEL[settingsTimeoutIdx]);
    if (WiFi.status() == WL_CONNECTED) snprintf(row2, sizeof(row2), "WI-FI  %s", WiFi.SSID().c_str());
    else if (setWifiConnecting) snprintf(row2, sizeof(row2), "WI-FI  CONNECTING...");
    else snprintf(row2, sizeof(row2), "WI-FI  OFF");
    snprintf(row3, sizeof(row3), "MESHCORE  %s", mcnChannelName());
    snprintf(row4, sizeof(row4), "UPLOAD KEYS  %d/3 SET", (int)wdupKeySet(0) + (int)wdupKeySet(1) + (int)wdupKeySet(2));
    snprintf(row5, sizeof(row5), "THEME  %s", themeName(themeIndex()));
    snprintf(row6, sizeof(row6), "MESH MENU NOTE  %s", mcNoteOn ? "ON" : "OFF");
    snprintf(row7, sizeof(row7), "POWER  OFF / SLEEP");
    const char *labels[SET_TOTAL] = {row0, row1, row2, row3, row4, row5, row6, row7};

    for (int r = 0; r < SET_ROWS; r++) {
        int idx = setTop + r;
        bool sel = idx == setRow;
        uint32_t col = sel && setAdjusting ? C_GREEN : (sel ? C_TEXT : C_DIM);
        lv_label_set_text_fmt(setRowText[r], "#%06X %s#", col, labels[idx]);
        lv_obj_set_style_bg_opa(setRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(setRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(setRowBox[r], lv_color_hex(sel && setAdjusting ? C_GREEN : C_DIM), 0);
    }

    if (setRow == 2) {
        if (WiFi.status() == WL_CONNECTED) {
            lv_label_set_text_fmt(setDetail,
                "#" HEX_GREEN " CONNECTED#\n\n#" HEX_DIM " SSID# %s\n#" HEX_DIM " IP# %s\n#" HEX_DIM " RSSI# %d dBm\n\n"
                "#" HEX_DIM " PRESS TO DISCONNECT#",
                WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), WiFi.RSSI());
        } else {
            lv_label_set_text(setDetail,
                "#" HEX_DIM " PRESS TO SCAN AND CONNECT#\n\nPicking a network saves it to\n/loot/network.csv, so it\nreconnects instantly next\ntime and Net Recon can use\nit too. Stays connected in\nthe background - leaving\nthis screen won't drop it.");
        }
    } else if (setRow == 3) {
        lv_label_set_text(setDetail, "#" HEX_DIM " PRESS TO EDIT#\n\nNode name and the channel\nthis device joins on MeshCore\nChat (see the MC Chat app).");
    } else if (setRow == 7) {
        lv_label_set_text(setDetail, "#" HEX_DIM " PRESS FOR POWER OPTIONS#\n\nSHUT DOWN switches the Pager off (it needs the power button, or USB-C, to start again). SLEEP wakes with the BOOT button. RESTART reboots it.");
    } else if (setRow == 6) {
        lv_label_set_text(setDetail, "#" HEX_DIM " PRESS TO TURN IT ON OR OFF#\n\nThe line on the main menu about MeshCore: unread DMs, and the warning that MeshCore is off so DMs sent meanwhile are missed. Off hides both.");
    } else if (setRow == 5) {
        lv_label_set_text_fmt(setDetail, "#" HEX_DIM " PRESS TO CHOOSE#\n\nNow: %s\n\n%d themes to pick from.\nThe Pager restarts to\napply the one you choose.", themeName(themeIndex()), themeCount());
    } else if (setRow == 4) {
        lv_label_set_text(setDetail, "#" HEX_DIM " PRESS TO EDIT#\n\nThe WiGLE name and token and\nthe WDGWars key that WD UPLOAD\nuses. Type them here instead\nof using SD text files.");
    } else {
        lv_label_set_text_fmt(setDetail, "#" HEX_DIM " %s#\n\nWHEEL SELECT\nPRESS %s",
            setRow == 0 ? "DISPLAY BRIGHTNESS" : "HOW LONG IDLE BEFORE\nTHE SCREEN DIMS",
            setAdjusting ? "AGAIN TO CONFIRM" : "TO ADJUST");
    }

    lv_label_set_text(setHint, setAdjusting ? "WHEEL ADJUSTS   PRESS CONFIRMS" : "WHEEL SELECT   PRESS ADJUSTS/EDITS");
}

void settingsBuildUi()
{
    setScr = themeNewScreen();
    themeAddBgLeft(setScr);

    setHead = lv_label_create(setScr);
    lv_label_set_recolor(setHead, true);
    lv_obj_set_style_text_font(setHead, &lv_font_montserrat_20, 0);
    lv_obj_align(setHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(setScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(setScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    themeRowList(setScr, 5, 44, COL_W - 8, 32, 27, SET_ROWS, setRowBox, setRowBar, setRowText);
    for (int r = 0; r < SET_ROWS; r++) lv_label_set_recolor(setRowText[r], true);

    setHint = lv_label_create(setScr);
    lv_obj_set_style_text_font(setHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(setHint, lv_color_hex(C_DIM), 0);
    lv_obj_align(setHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(setScr);

    lv_obj_t *panel = lv_obj_create(setScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    setDetail = lv_label_create(panel);
    lv_label_set_recolor(setDetail, true);
    lv_obj_set_style_text_font(setDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(setDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(setDetail, MAP_W - 20);

    setWifiTa = lv_textarea_create(panel);
    lv_obj_set_size(setWifiTa, MAP_W - 20, 40);
    lv_obj_set_pos(setWifiTa, 0, 40);
    lv_textarea_set_one_line(setWifiTa, true);
    lv_textarea_set_password_mode(setWifiTa, true);
    lv_textarea_set_max_length(setWifiTa, 63);
    lv_obj_set_style_text_font(setWifiTa, &lv_font_montserrat_16, 0);
    lv_obj_set_style_bg_color(setWifiTa, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(setWifiTa, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(setWifiTa, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_border_width(setWifiTa, 1, 0);
    lv_obj_set_style_text_color(setWifiTa, lv_color_hex(C_TEXT), 0);
    lv_obj_add_flag(setWifiTa, LV_OBJ_FLAG_HIDDEN);
}

static void settingsEnter()
{
    setRow = 0;
    setTop = 0;
    setAdjusting = false;
    setWifiPhase = SWF_IDLE;
    setMeshPhase = SMC_IDLE;
    setKeyPhase = SUK_IDLE;
    setThemeList = false;
    setPowerList = false;
    lv_screen_load(setScr);
    settingsUpdateUi();
}

// Deliberately does not disconnect Wi-Fi: unlike Net Recon, the point of connecting here is to
// have it available in the background, not just for this screen's own use.
static void settingsLeave() { if (sdOk) settingsBackupNow(); }   // brightness, timeout, MeshCore name/channel

static bool settingsBack()
{
    if (setWifiPhase == SWF_PASSWORD) {
        const char *cur = lv_textarea_get_text(setWifiTa);
        if (cur && cur[0]) lv_textarea_delete_char(setWifiTa);
        else setWifiPhase = SWF_LIST;
        settingsUpdateUi();
        return true;
    }
    if (setWifiPhase == SWF_SCANNING) {
        if (setWifiScanning) { WiFi.scanDelete(); setWifiScanning = false; }
        setWifiPhase = SWF_IDLE;
        settingsUpdateUi();
        return true;
    }
    if (setWifiPhase == SWF_LIST) {
        setWifiPhase = SWF_IDLE;
        settingsUpdateUi();
        return true;
    }
    if (setPowerList) {
        setPowerList = false;
        setPowerArm = -1;
        settingsUpdateUi();
        return true;
    }
    if (setThemeList) {
        setThemeList = false;
        settingsUpdateUi();
        return true;
    }
    if (setKeyPhase == SUK_EDIT) {
        const char *cur = lv_textarea_get_text(setWifiTa);
        if (cur && cur[0]) lv_textarea_delete_char(setWifiTa);
        else setKeyPhase = SUK_LIST;
        settingsUpdateUi();
        return true;
    }
    if (setKeyPhase == SUK_LIST) {
        setKeyPhase = SUK_IDLE;
        settingsUpdateUi();
        return true;
    }
    if (setMeshPhase == SMC_NAME || setMeshPhase == SMC_CHNAME || setMeshPhase == SMC_CHPSK) {
        const char *cur = lv_textarea_get_text(setWifiTa);
        if (cur && cur[0]) lv_textarea_delete_char(setWifiTa);
        else setMeshPhase = SMC_LIST;
        settingsUpdateUi();
        return true;
    }
    if (setMeshPhase == SMC_LIST) {
        setMeshPhase = SMC_IDLE;
        settingsUpdateUi();
        return true;
    }
    if (setAdjusting) {
        setAdjusting = false;
        settingsUpdateUi();
        return true;
    }
    return false;
}

// Does what POWER_NAME[which] says. Settings and the SD card backup are saved first.
static void powerAction(int which)
{
    if (sdOk) settingsBackupNow();
    if (which == 2) {
        toast("#" HEX_GREEN " RESTARTING#");
        settingsUpdateUi();
        lv_timer_handler();
        delay(300);
        ESP.restart();
    }
    instance.decrementBrightness(0, 5, false);   // fade the screen out, as the factory firmware does
    if (which == 1) {
        instance.sleep();                        // BOOT button wakes it; normally this never returns
        instance.setBrightness(settingsBrightness);
        return;
    }
    instance.ppm.shutdown();                     // opens the battery path; ignored while USB-C is plugged in
    delay(1000);
    instance.setBrightness(settingsBrightness);  // still running: USB-C power is keeping it alive
    toast("#" HEX_YEL " USB-C IS PLUGGED IN - UNPLUG TO SWITCH OFF#");
}

static void settingsLoop(char c, int wheel, bool press)
{
    bool activate = press || c == '\n' || c == '\r';

    if (setWifiPhase == SWF_PASSWORD) {
        if (c >= 0x20 && c <= 0x7E) lv_textarea_add_char(setWifiTa, c);
        if (activate) {
            const char *pw = lv_textarea_get_text(setWifiTa);
            WiFi.disconnect();
            WiFi.begin(setWifiConnectSsid, pw[0] ? pw : nullptr);
            saveNetworkCreds(setWifiConnectSsid, pw);
            awUserOff = false;
            setWifiConnecting = true;
            setWifiStartMs = millis();
            setWifiPhase = SWF_IDLE;
            toast("#" HEX_GREEN " CONNECTING...#");
        }
    } else if (setWifiPhase == SWF_LIST) {
        if (wheel && setWifiCandCount > 0) {
            setWifiSel = ((setWifiSel + wheel) % setWifiCandCount + setWifiCandCount) % setWifiCandCount;
            if (setWifiSel < setWifiTop) setWifiTop = setWifiSel;
            if (setWifiSel >= setWifiTop + 3) setWifiTop = setWifiSel - 3 + 1;
        }
        if (activate && setWifiCandCount > 0) {
            SetApCand &cand = setWifiCands[setWifiSel];
            if (cand.open) {
                WiFi.disconnect();
                WiFi.begin(cand.ssid, nullptr);
                saveNetworkCreds(cand.ssid, "");
                awUserOff = false;
                setWifiConnecting = true;
                setWifiStartMs = millis();
                setWifiPhase = SWF_IDLE;
                toast("#" HEX_GREEN " CONNECTING...#");
            } else {
                strncpy(setWifiConnectSsid, cand.ssid, sizeof(setWifiConnectSsid) - 1);
                netLoadCreds();
                lv_textarea_set_password_mode(setWifiTa, true);   // undo a possible mesh-field edit reusing this textarea
                lv_textarea_set_max_length(setWifiTa, 63);
                lv_textarea_set_text(setWifiTa, (netCredsOk && strcmp(netSsid, cand.ssid) == 0) ? netPass : "");
                setWifiPhase = SWF_PASSWORD;
            }
        }
    } else if (setWifiPhase == SWF_SCANNING) {
        // waiting on setWifiHandleScanResult(), called from the main loop's scan-drain dispatcher
    } else if (setPowerList) {
        if (wheel) { setPowerSel = ((setPowerSel + wheel) % 3 + 3) % 3; setPowerArm = -1; }
        if (activate) {
            if (setPowerArm == setPowerSel && millis() < setPowerArmUntil) {
                setPowerArm = -1;
                powerAction(setPowerSel);
            } else {
                setPowerArm = setPowerSel;
                setPowerArmUntil = millis() + 5000;
                toast("#" HEX_YEL " PRESS AGAIN TO CONFIRM#");
            }
        }
    } else if (setThemeList) {
        if (wheel) setThemeSel = ((setThemeSel + wheel) % themeCount() + themeCount()) % themeCount();
        if (activate) {
            setThemeList = false;
            if (setThemeSel != themeIndex()) {   // a different palette: save it and reboot into it
                themeSave(setThemeSel);
                if (sdOk) settingsBackupNow();
                char m[48];
                snprintf(m, sizeof(m), "#" HEX_GREEN " %s - RESTARTING#", themeName(setThemeSel));
                toast(m);
                restartAtMs = millis() + 1200;   // let the toast show first
            }
        }
    } else if (setKeyPhase == SUK_EDIT) {
        if (c >= 0x20 && c <= 0x7E) lv_textarea_add_char(setWifiTa, c);
        if (activate) {
            wdupSetKey(setKeySel, lv_textarea_get_text(setWifiTa));
            lv_textarea_set_text(setWifiTa, "");
            setKeyPhase = SUK_LIST;
            toast("#" HEX_GREEN " SAVED#");
            if (sdOk) settingsBackupNow();
        }
    } else if (setKeyPhase == SUK_LIST) {
        if (wheel) setKeySel = ((setKeySel + wheel) % 3 + 3) % 3;
        if (activate) {
            lv_textarea_set_password_mode(setWifiTa, false);   // typed visibly so a long token can be checked
            lv_textarea_set_max_length(setWifiTa, 127);
            lv_textarea_set_text(setWifiTa, "");
            setKeyPhase = SUK_EDIT;
        }
    } else if (setMeshPhase == SMC_NAME || setMeshPhase == SMC_CHNAME || setMeshPhase == SMC_CHPSK) {
        if (c >= 0x20 && c <= 0x7E) lv_textarea_add_char(setWifiTa, c);
        if (activate) {
            const char *val = lv_textarea_get_text(setWifiTa);
            if (setMeshPhase == SMC_NAME) {
                mcnSetNodeName(val);
                setMeshPhase = SMC_LIST;
            } else if (setMeshPhase == SMC_CHNAME) {
                if (mcnSetChannel(val, mcnChannelPsk())) setMeshPhase = SMC_LIST;
                else toast("#" HEX_MAG " CHANNEL KEY IS INVALID#");
            } else {   // SMC_CHPSK
                if (mcnSetChannel(mcnChannelName(), val)) { setMeshPhase = SMC_LIST; toast("#" HEX_GREEN " CHANNEL UPDATED#"); }
                else toast("#" HEX_MAG " NOT A VALID 16/32-BYTE KEY#");
            }
        }
    } else if (setMeshPhase == SMC_LIST) {
        if (wheel) setMeshSel = ((setMeshSel + wheel) % 3 + 3) % 3;
        if (activate) {
            lv_textarea_set_password_mode(setWifiTa, false);
            if (setMeshSel == 0) {
                lv_textarea_set_max_length(setWifiTa, 31);
                lv_textarea_set_text(setWifiTa, mcnNodeName());
                setMeshPhase = SMC_NAME;
            } else if (setMeshSel == 1) {
                lv_textarea_set_max_length(setWifiTa, 31);
                lv_textarea_set_text(setWifiTa, mcnChannelName());
                setMeshPhase = SMC_CHNAME;
            } else {
                lv_textarea_set_max_length(setWifiTa, 63);
                lv_textarea_set_text(setWifiTa, mcnChannelPsk());
                setMeshPhase = SMC_CHPSK;
            }
        }
    } else if (setAdjusting) {
        if (wheel) {
            if (setRow == 0) {
                int v = (int)settingsBrightness + wheel;
                settingsBrightness = v < 1 ? 1 : (v > DEVICE_MAX_BRIGHTNESS_LEVEL ? DEVICE_MAX_BRIGHTNESS_LEVEL : v);
                instance.setBrightness(settingsBrightness);
            } else if (setRow == 1) {
                settingsTimeoutIdx = ((settingsTimeoutIdx + wheel) % SETTINGS_TIMEOUT_COUNT + SETTINGS_TIMEOUT_COUNT) % SETTINGS_TIMEOUT_COUNT;
            }
        }
        if (activate) {
            setAdjusting = false;
            settingsSave();
        }
    } else {
        if (wheel) {
            setRow = ((setRow + wheel) % SET_TOTAL + SET_TOTAL) % SET_TOTAL;
            if (setRow < setTop) setTop = setRow;
            if (setRow >= setTop + SET_ROWS) setTop = setRow - SET_ROWS + 1;
        }
        if (activate) {
            if (setRow == 2) {
                if (WiFi.status() == WL_CONNECTED) {
                    WiFi.disconnect(true);
                    setWifiConnecting = false;
                    awUserOff = true;   // you turned it off: don't join again until you connect or reboot
                } else if (!setWifiConnecting && !isWifiScanningActive()) {
                    WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
                    setWifiScanning = true;
                    setWifiPhase = SWF_SCANNING;
                }
            } else if (setRow == 3) {
                setMeshSel = 0;
                setMeshPhase = SMC_LIST;
            } else if (setRow == 4) {
                setKeySel = 0;
                setKeyPhase = SUK_LIST;
            } else if (setRow == 5) {
                setThemeSel = themeIndex();
                setThemeList = true;
            } else if (setRow == 7) {
                setPowerSel = 0;
                setPowerArm = -1;
                setPowerList = true;
            } else if (setRow == 6) {
                mcNoteOn = !mcNoteOn;
                mcNoteSave();
                toast(mcNoteOn ? "#" HEX_GREEN " MESH MENU NOTE ON#" : "#" HEX_DIM " MESH MENU NOTE OFF#");
            } else {
                setAdjusting = true;
            }
        }
    }

    if (restartAtMs && millis() > restartAtMs) { settingsUpdateUi(); lv_timer_handler(); ESP.restart(); }

    if (setWifiConnecting) {
        if (WiFi.status() == WL_CONNECTED) { setWifiConnecting = false; toast("#" HEX_GREEN " CONNECTED#"); }
        else if (millis() - setWifiStartMs > 15000) { setWifiConnecting = false; WiFi.disconnect(); toast("#" HEX_MAG " CONNECT FAILED#"); }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) {
        lastUi = millis();
        settingsUpdateUi();
    }
}



const App appSettings = {
    "SETTINGS", "DISPLAY + WI-FI",
    "Screen brightness, screen timeout, and a basic Wi-Fi connect/disconnect using /loot/network.csv. Brightness and timeout are saved across reboots.",
    settingsEnter, settingsLeave, settingsLoop, settingsBack
};
