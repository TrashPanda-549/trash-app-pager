// LILYGO T-LoRa-Pager: main menu plus apps. The first app is a passive wardriving logger.
// Wi-Fi: listens for 2.4 GHz beacons (no probe requests, no connections), tags each
//        network with the on-board GPS position and writes WiGLE CSV v1.6 to SD.
// Mesh:  listens for Meshtastic and MeshCore packets on the SX1262 (receive only) and
//        writes one CSV row per packet with signal strength and position.
//
// Menu:     wheel = select, wheel press / Enter / number key = open. Backspace returns to the menu.
// Wardrive: G start, S stop (Space toggles), M mesh mode (ALL / MT / MC / OFF), E export, wheel = zoom.
// To add a function, write its enter/leave/loop functions and add a row to APPS at the bottom.

#include <Arduino.h>
#include <LilyGoLib.h>
#include <LV_Helper.h>
#include <WiFi.h>
#include <SD.h>
#include <math.h>
#include <ctype.h>
#include <esp_heap_caps.h>
#include "ping/ping_sock.h"
#include <lwip/ip_addr.h>
#include <lwip/ip4_addr.h>
#include <unordered_map>
#include <atomic>
#include <Preferences.h>
#include "meshsniff.h"
#include "meshcore_node.h"
#include "ble.h"
#include "pmkid.h"
#include "radio_arbiter.h"
#include "wdcore.h"
#include "wdupload.h"
#include "settings_backup.h"
#include "wigle_auth.h"
#include "mc_util.h"
#include <vector>

#include "theme_hook.h"   // routes lv_label_set_text* through the theme (must come after lvgl.h)

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif
#include "splash.h"
#include <esp_wifi.h>
#include "theme.h"
#include "app.h"
#include "menu.h"

#define SerialGPS Serial1

#include "app_common.h"
#include "bg_worker.h"
#include "app_wardrive.h"
#include "app_ble.h"
#include "app_foxhunt.h"
#include "app_rogue.h"
#include "app_subghz.h"
#include "app_wifichans.h"
#include "app_nfc.h"
#include "app_netrecon.h"
#include "app_pmkid.h"
#include "app_mc.h"
#include "app_wdcore.h"
#include "app_wdupload.h"
#include "app_settings.h"
#include "app_help.h"
#include "app_wifiaudit.h"
#include "app_wifiwar.h"
#include "app_bleaudit.h"
#include "app_pmf.h"
#include "app_audit.h"
#include "app_flock.h"
#include "detect_alert.h"
#include "app_survscan.h"
#include "deauthdet.h"   // deauthBegin()
#include "probelog.h"    // probeBegin()
#include "pcapsniff.h"   // pcapBegin()
#include "rawcap.h"      // rawcapBegin()
#include "survsniff.h"   // survSniffBegin()

static uint32_t lastInputMs = 0;
static bool     screenDimmed = false;

static void feedGps()
{
    while (SerialGPS.available()) {
        gpsLock();
        instance.gps.encode(SerialGPS.read());
        gpsUnlock();
    }
}


static std::atomic<int>  wheelDelta{0};
static std::atomic<bool> wheelPress{false};

// getRotary() waits up to 50 ms for an event, so it runs in its own task and hands the clicks to loop().
static void wheelTask(void *)
{
    bool lastBtn = false;
    for (;;) {
        RotaryMsg_t m = instance.getRotary();
        if (m.dir == ROTARY_DIR_UP) wheelDelta++;
        else if (m.dir == ROTARY_DIR_DOWN) wheelDelta--;
        if (m.centerBtnPressed && !lastBtn) wheelPress = true;
        lastBtn = m.centerBtnPressed;
    }
}


// PCAP writing helpers (used by PMKID app and available globally)
static void pcapWriteU32LE(File &f, uint32_t v) { uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; f.write(b, 4); }
static void pcapWriteU16LE(File &f, uint16_t v) { uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; f.write(b, 2); }

void pcapWriteGlobalHeader(File &f)
{
    pcapWriteU32LE(f, 0xa1b2c3d4);   // magic (native byte order)
    pcapWriteU16LE(f, 2);            // version major
    pcapWriteU16LE(f, 4);            // version minor
    pcapWriteU32LE(f, 0);            // thiszone
    pcapWriteU32LE(f, 0);            // sigfigs
    pcapWriteU32LE(f, 65535);        // snaplen
    pcapWriteU32LE(f, 127);          // linktype: LINKTYPE_IEEE802_11_RADIOTAP
}

void pcapWriteFrame(File &f, const uint8_t *raw, uint32_t len)
{
    static const uint8_t radiotap[8] = {0, 0, 8, 0, 0, 0, 0, 0};
    uint32_t total = 8 + len;
    pcapWriteU32LE(f, millis() / 1000);
    pcapWriteU32LE(f, 0);
    pcapWriteU32LE(f, total);
    pcapWriteU32LE(f, total);
    f.write(radiotap, 8);
    f.write(raw, len);
}

bool isWifiScanningActive()
{
    return wardriveIsScanning() || foxIsScanning() || rogueIsScanning() || chanIsScanning() || pmkIsScanning() || setWifiIsScanning()
        || ndwIsScanning() || baIsScanning() || asIsScanning() || etIsScanning() || dcIsScanning() || ptIsScanning() || auIsScanning() || flockIsScanning();
}

// ---------- App registry: add a row here for each new function, and to a category below ----------

// Must stay in the same order as APPS[] below - used to build the category index lists without
// hardcoding positions twice.
enum AppIdx {
    APP_WARDRIVE, APP_BLE_SCAN, APP_FOX_HUNT, APP_ROGUE_AP, APP_SUBGHZ_VIEW,
    APP_WIFI_CHANS, APP_NFC_INSPECT, APP_NET_RECON, APP_PMKID_CAP, APP_MC_CHAT, APP_WD_CORE, APP_WD_UPLOAD, APP_SETTINGS, APP_HELP,
    APP_DEAUTH_DET, APP_PROBE_LOG, APP_NEW_DEV, APP_AP_STRESS, APP_BEACON_FLOOD,
    APP_EVIL_TWIN, APP_PCAP_SNIFF, APP_BEACON_ANOM, APP_BLE_TRACK, APP_DEAUTH_CAP, APP_PW_TEST,
    APP_STATION_LIST, APP_KARMA_DET, APP_AUDIT_REP, APP_PMF_CHECK, APP_BLE_AUDIT, APP_FLOCK, APP_SURV_SCAN,
    APP_IDX_COUNT   // keep last: the number of AppIdx values
};

static const App APPS[] = {
    appWardrive,
    appBle,
    appFoxHunt,
    appRogueAp,
    appSubghz,
    appWifiChans,
    appNfc,
    appNetRecon,
    appPmkid,
    appMcChat,
    appWdCore,
    appWdUpload,
    appSettings,
    appHelp,
    appDeauthDet,
    appProbeLog,
    appNewDev,
    appApStress,
    appBeaconFlood,
    appEvilTwin,
    appPcapSniff,
    appBeaconAnom,
    appBleTracker,
    appDeauthCap,
    appPwTest,
    appStationList,
    appKarmaDet,
    appAudit,
    appPmf,
    appBleAudit,
    appFlock,
    appSurvScan,
};
static const int APP_COUNT = sizeof(APPS) / sizeof(APPS[0]);
// Guard against the enum and the table drifting apart: every AppIdx needs its APPS[] entry, in order.
static_assert(APP_COUNT == APP_IDX_COUNT,
              "APPS[] and the AppIdx enum are out of sync - add or remove the app in BOTH");

// Main menu categories. To add a function to a category, add its AppIdx to the matching array.
static const int CAT_WIFI[]      = {APP_WARDRIVE, APP_WD_CORE, APP_WD_UPLOAD, APP_WIFI_CHANS, APP_NET_RECON};
static const int CAT_BLE_MESH[]  = {APP_BLE_SCAN, APP_BLE_AUDIT, APP_FOX_HUNT, APP_MC_CHAT};
static const int CAT_RADIO_NFC[] = {APP_SUBGHZ_VIEW, APP_NFC_INSPECT};
static const int CAT_BLUE[]      = {APP_DEAUTH_DET, APP_PROBE_LOG, APP_NEW_DEV, APP_BEACON_ANOM, APP_BLE_TRACK, APP_SURV_SCAN, APP_PCAP_SNIFF, APP_STATION_LIST, APP_KARMA_DET, APP_AUDIT_REP, APP_PMF_CHECK, APP_ROGUE_AP, APP_FLOCK};
static const int CAT_RED[]       = {APP_AP_STRESS, APP_DEAUTH_CAP, APP_PW_TEST, APP_BEACON_FLOOD, APP_EVIL_TWIN, APP_PMKID_CAP};
static const int CAT_SETTINGS[]  = {APP_SETTINGS};
static const int CAT_HELP[]      = {APP_HELP};

static const MenuCategory CATEGORIES[] = {
    {"WI-FI", "WI-FI AUDIT TOOLS",
     "Wardriving, Wi-Fi channel analysis and network recon. Rogue AP detection is under Blue Team; PMKID capture under Red Team.",
     CAT_WIFI, sizeof(CAT_WIFI) / sizeof(CAT_WIFI[0])},
    {"BLE & MESH", "BLUETOOTH + LORA MESH",
     "BLE device scanning, cross-radio signal tracking, and a real MeshCore chat node.",
     CAT_BLE_MESH, sizeof(CAT_BLE_MESH) / sizeof(CAT_BLE_MESH[0])},
    {"RADIO & NFC", "SUB-GHZ + NFC",
     "Sub-GHz energy detection and NFC tag inspection.",
     CAT_RADIO_NFC, sizeof(CAT_RADIO_NFC) / sizeof(CAT_RADIO_NFC[0])},
    {"BLUE TEAM", "DEFENSE + MONITORING",
     "Watch for attacks on your own networks: deauth-flood detection, probe-request logging, new-device alerting and rogue / evil-twin AP detection. Receive only.",
     CAT_BLUE, sizeof(CAT_BLUE) / sizeof(CAT_BLUE[0])},
    {"RED TEAM", "AUTHORIZED ATTACKS",
     "Active tests that TRANSMIT: deauth resilience, beacon flooding and PMKID / handshake capture. Only for a network you own or are authorized to test; each gates behind a confirm.",
     CAT_RED, sizeof(CAT_RED) / sizeof(CAT_RED[0])},
    {"SETTINGS", "DEVICE SETTINGS",
     "Brightness, screen timeout, Wi-Fi, MeshCore, upload keys and themes.",
     CAT_SETTINGS, sizeof(CAT_SETTINGS) / sizeof(CAT_SETTINGS[0])},
    {"HELP", "KEYS FOR EACH APP",
     "A page per app listing its keys and what the on-screen counters mean.",
     CAT_HELP, sizeof(CAT_HELP) / sizeof(CAT_HELP[0])},
};
static const int CATEGORY_COUNT = sizeof(CATEGORIES) / sizeof(CATEGORIES[0]);

static int activeApp = -1;   // -1 = main menu

// Shown while the rest of setup() runs, so the boot time is spent on this instead of adding to it.
// Held for at least SPLASH_MIN_MS so a fast boot doesn't flash it by unnoticed.
static const uint32_t SPLASH_MIN_MS = 700;

// Same layout every other screen uses: 249x222 art on the left, a divider, a panel on the right -
// so the boot screen reads as part of the same system instead of a one-off splash design.
/*
 *                          ▄▄▄      ▄▄▄▀▀█▄                   
 *            ▄▄▄▄    ▄▀▀▄ █▀ ██▄▄█▀▀     █▀                   
 *      ▄▄█▀▀▀    ▀▀▄▄█  ██   ▀▀  ▄▄▄  ▄██▄█▀▀▄                
 *   ▄█▀  ▄▄▄█▀▀▀█▄  ██       ▄▄█▀██  ▄██▀    █                
 *  █▀ ▄▄██▄█▀▀▀▀▀          ▀█▄  ▄█  ██▀ ▄██  ▀▀█▄             
 * █   ▀▀   ▄▄▄▄▄▀▀▀▀▀▀▀▀▀▄▄▄  ▀▄█  ██  ▄█▀     █   ▄▄▀▀▀▀▀▀█▄ 
 *  ▀█▄▄██▀▀▀█               █  ▀  ▄█  ██▀ ▄█  █   █▀▄▄█▀▀█▄ ▀█
 *     ▄▀  ▄█▀              ▄█     █  █▀  ▄▀█  █  █ █▀    ▄▀  █
 *     █  ██            ▄▄▀▀  ▄▄  ██    ▄█  ▀▄ █  ▀▄ ▀█  ▄▀  █ 
 *     ▀█  ▀█▄▄▄▄▄▄▄▄▀▀▀   ▄▄▀▀█  ██    ▀▀▄▄ █▄▀█   ▀▀▀▄█  ▄█▀ 
 *       ▀▄▄         ▄▄▄▀▀▀    █  █▀  ██▄  ▀▀▄█ █  ▄▄█▀  ▄█▀   
 *          ▀▀▀▀▀▀▀▀▀          █  ▀  ▀█ █▄██▄▄▄▄█▀▀▀ ▄▄█▀      
 *                       ▄▄▄▄▄▄██▄▄▄  █▄▄█▀▀▀▀   ▄▄█▀▀         
 *                      █▄▄█▀▀▀▀▀███▄▄▄▄▄▄▄██▀▀▀▀
 */
static void showSplash()
{
    lv_obj_t *scr = themeNewScreen();

    static lv_image_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    dsc.header.magic  = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf     = LV_COLOR_FORMAT_RGB565;
    dsc.header.w      = SPLASH_W;
    dsc.header.h      = SPLASH_H;
    dsc.header.stride = SPLASH_W * 2;
    dsc.data_size     = sizeof(splash_data);
    dsc.data          = splash_data;
    lv_obj_t *img = lv_image_create(scr);
    lv_image_set_src(img, &dsc);
    lv_obj_set_pos(img, 0, 0);
    themeTintArt(img);

    themeDivider(scr);

    lv_obj_t *panel = lv_obj_create(scr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    lv_obj_t *title = lv_label_create(panel);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(C_CYAN), 0);
    lv_label_set_long_mode(title, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(title, MAP_W - 20);
    lv_obj_set_pos(title, 10, 75);
    lv_label_set_text(title, "TRASH APP");   // one line at this font/width, ~30px tall

    themeBar(panel, 10, 113, 60, 2, C_MAG, LV_OPA_COVER);

    lv_obj_t *sub = lv_label_create(panel);
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(C_DIM), 0);
    lv_label_set_text(sub, "LILYGO T-LORA-PAGER");
    lv_obj_set_pos(sub, 10, 125);

    lv_screen_load(scr);
    lv_timer_handler();   // force a render now, before the slower init work below runs
}

// Screen mirror + remote mouse: tools/screen_mirror.py talks to this over the USB-C serial
// connection with tiny single-byte-opcode commands:
//   0x01            snapshot request - reply is a 14-byte header (magic "SNAP", width, height,
//                    stride, data size, all little-endian) then the raw RGB565 framebuffer of
//                    whatever's on screen right now.
//   0x02 <int8 d>    wheel delta - acts exactly like turning the physical scroll wheel d clicks.
//   0x03             press - acts exactly like clicking the physical wheel button.
//   0x04             backspace - acts exactly like the physical keyboard's Backspace key (step
//                    back a page, or stop whatever app is running, same as always).
//   0x05 <char>       key - acts exactly like typing that character on the physical keyboard
//                    (e.g. 'g'/'s' to start/stop Wardrive, same hotkeys every app already has).
// Mouse scroll in the viewer window (or the PC's Up/Down/Left/Right arrow keys) maps to 0x02, a
// left click or Enter maps to 0x03, Backspace maps to 0x04 - there's no touch panel on this board,
// so a click-by-screen-position pointer wouldn't mean anything; scroll+click+back is the actual
// native input model every app and the menu already understand. 0x05 piggybacks the same per-app
// hotkeys (G/S/M/E/B/...) the physical keyboard already drives.
static int  remoteWheelDelta = 0;
static bool remotePress = false;
static bool remoteBackspace = false;
static char remoteChar = 0;

static void sendSnapshot()
{
    lv_draw_buf_t *buf = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    uint8_t hdr[14] = {'S', 'N', 'A', 'P', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    if (buf) {
        uint16_t w = buf->header.w, h = buf->header.h, stride = buf->header.stride;
        uint32_t sz = buf->data_size;
        hdr[4]  = (uint8_t)(w & 0xFF);      hdr[5]  = (uint8_t)(w >> 8);
        hdr[6]  = (uint8_t)(h & 0xFF);      hdr[7]  = (uint8_t)(h >> 8);
        hdr[8]  = (uint8_t)(stride & 0xFF); hdr[9]  = (uint8_t)(stride >> 8);
        hdr[10] = (uint8_t)(sz & 0xFF);     hdr[11] = (uint8_t)(sz >> 8);
        hdr[12] = (uint8_t)(sz >> 16);      hdr[13] = (uint8_t)(sz >> 24);
        Serial.write(hdr, sizeof(hdr));
        Serial.write(buf->data, sz);
        Serial.flush();
        lv_draw_buf_destroy(buf);
    } else {
        Serial.write(hdr, sizeof(hdr));   // zeroed width/height tells the PC side to skip this frame
    }
}

static void handleSerialMirror()
{
    while (Serial.available()) {
        int op = Serial.peek();
        int need = (op == 0x02 || op == 0x05) ? 2 : 1;   // wheel delta and key both carry one payload byte
        if (Serial.available() < need) break;   // rest of the command hasn't arrived yet - try next pass
        Serial.read();

        if (op == 0x01) {
            sendSnapshot();
        } else if (op == 0x02) {
            remoteWheelDelta += (int8_t)Serial.read();
        } else if (op == 0x03) {
            remotePress = true;
        } else if (op == 0x04) {
            remoteBackspace = true;
        } else if (op == 0x05) {
            remoteChar = (char)Serial.read();
        }
        // unknown opcodes are just dropped
    }
}

void setup()
{
    Serial.begin(115200);
    instance.begin();
    beginLvglHelper(instance);

    // The SD card is mounted before any setting is read: a freshly flashed Pager has empty flash, and
    // this is where its settings, keys and MeshCore identity come back from the card's backup.
    sdOk = instance.installSD();
    if (sdOk) settingsRestoreIfEmpty();
    themeLoad();            // the saved palette, before any screen is built
    settingsLoad();
    scanModeLoad();
    alertBegin();           // COPS+ROBBERS pop-up: saved alert-sound setting
    instance.setBrightness(settingsBrightness);

    showSplash();
    uint32_t splashStart = millis();

    wardriveBuildUi();
    bleBuildUi();
    foxBuildUi();
    rogueBuildUi();
    subghzBuildUi();
    chanBuildUi();
    nfcBuildUi();
    netBuildUi();
    pmkBuildUi();
    settingsBuildUi();
    mcBuildUi();
    deauthBuildUi();
    probeBuildUi();
    ndwBuildUi();
    asBuildUi();
    bfBuildUi();
    etBuildUi();
    psBuildUi();
    baBuildUi();
    btBuildUi();
    dcBuildUi();
    ptBuildUi();
    slBuildUi();
    kdBuildUi();
    auBuildUi();
    pfBuildUi();
    bauBuildUi();
    flockBuildUi();
    svBuildUi();
    menuBuild(APPS, APP_COUNT, CATEGORIES, CATEGORY_COUNT);

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();

    meshBegin();
    meshSetPaused(true);   // the radio only listens while Wardrive is running
    bleBegin();
    bleSetPaused(true);    // the BLE radio only listens while the BLE Scan app is running
    pmkBegin();
    deauthBegin();
    probeBegin();
    pcapBegin();
    rawcapBegin();
    survSniffBegin();
    mcnBegin();            // loads/creates the MeshCore node identity; doesn't touch the radio yet
    if (sdOk) settingsBackupNow();   // refresh the card's copy, including a MeshCore identity made just now

    bgWorkerInit();
    xTaskCreate(wheelTask, "wheel", 3072, nullptr, 1, nullptr);

    uint32_t elapsed = millis() - splashStart;
    if (elapsed < SPLASH_MIN_MS) delay(SPLASH_MIN_MS - elapsed);
    menuShow();
}

void loop()
{
    instance.loop();
    feedGps();
    handleSerialMirror();

    char c = 0;
    if (instance.kb.getKey(&c) != KB_PRESSED) c = 0;
    // Remote input never stomps a genuine simultaneous physical keypress.
    if (c == 0 && remoteBackspace) c = 0x08;
    else if (c == 0 && remoteChar) c = remoteChar;
    int wheel = wheelDelta.exchange(0) + remoteWheelDelta;
    bool press = wheelPress.exchange(false) || remotePress;
    remoteWheelDelta = 0;
    remotePress = false;
    remoteBackspace = false;
    remoteChar = 0;

    // Screen timeout: dim on idle, and let the first input afterward just wake the screen back up
    // rather than also acting on whatever menu/app is showing underneath.
    bool hadInput = c != 0 || wheel != 0 || press;
    if (hadInput) lastInputMs = millis();
    uint32_t timeoutMs = SETTINGS_TIMEOUT_MS[settingsTimeoutIdx];
    static uint8_t kbBrightnessSaved = 255;
    if (screenDimmed) {
        if (hadInput) {
            instance.setBrightness(settingsBrightness);
            instance.kb.setBrightness(kbBrightnessSaved);
            screenDimmed = false;
            c = 0; wheel = 0; press = false;
        }
    } else if (timeoutMs > 0 && millis() - lastInputMs > timeoutMs) {
        instance.setBrightness(0);
        kbBrightnessSaved = instance.kb.getBrightness();
        instance.kb.setBrightness(0);
        screenDimmed = true;
    }

    // A detection pop-up (detect_alert.cpp) is dismissed by the first key, wheel turn or press, and
    // that input stops here instead of also reaching the menu or app underneath.
    if (alertActive() && (c != 0 || wheel != 0 || press)) {
        alertDismiss();
        c = 0; wheel = 0; press = false;
    }
    alertTick();

    if (wardriveIsScanning()) wardriveHandleScanResult();        // let a Wi-Fi scan finish even after leaving Wardrive
    if (foxIsScanning()) foxPollScan();      // same, for Fox Hunt's own scan
    if (rogueIsScanning()) roguePollScan();  // same, for the Rogue AP detector's own scan
    if (chanIsScanning()) chanPollScan();    // same, for the Channel Analyzer's own scan
    if (pmkIsScanning()) pmkPollScan();      // same, for the PMKID capture app's target picker
    if (setWifiIsScanning()) setWifiHandleScanResult(); // same, for Settings' Wi-Fi AP picker
    if (ndwIsScanning()) ndwPollScan();      // New Device Watch baseline/watch scan
    if (asIsScanning()) asPollScan();        // AP Stress target picker
    if (etIsScanning()) etPollScan();        // Evil Twin SSID picker
    if (baIsScanning()) baPollScan();        // Beacon Anomaly detector scan
    if (dcIsScanning()) dcPollScan();        // Deauth Capture target picker
    if (ptIsScanning()) ptPollScan();        // PW Test target picker
    if (auIsScanning()) auPollScan();        // Audit Report scan
    if (flockIsScanning()) flockPollScan();  // Cops+Robbers (Flock detector) scan

    batteryTick();

    // Join a known Wi-Fi by itself, but only from the main menu: an app that opens takes over the radio.
    if (activeApp < 0) autoWifiTick(); else autoWifiStop();

    if (activeApp < 0) {
        char gps[16];   // fix word plus the satellite count when there is one
        unsigned sats = instance.gps.satellites.isValid() ? (unsigned)instance.gps.satellites.value() : 0u;
        if (fixGood()) snprintf(gps, sizeof(gps), "FIX %u", sats);
        else if (instance.gps.location.isValid()) snprintf(gps, sizeof(gps), "WEAK %u", sats);
        else snprintf(gps, sizeof(gps), "NO FIX");
        {   // a line on the menu about MeshCore: unread DMs, or a warning that it hasn't been listening
            static uint32_t noteMs = 0;
            if (millis() - noteMs > 1000) {
                noteMs = millis();
                int tmp[40];
                char txt[80], marked[120];
                int sev = mcMenuNote(mcnUnreadTotal(), (uint32_t)mcnAwaySec(), mcnNodeList(tmp, 40), txt, sizeof(txt));
                if (sev) snprintf(marked, sizeof(marked), "#%s %s#", sev == 2 ? HEX_RED : HEX_YEL, txt); else marked[0] = 0;
                menuSetNote(mcNoteOn ? marked : "");
            }
        }
        int pick = menuLoop(c, wheel, press, gps, sdOk, battPct, battCharging);
        if (pick >= 0) {
            activeApp = pick;
            APPS[pick].enter();
        }
    } else if (c == 0x08) {   // Backspace: one page back; at an app's own top page, back to the menu
        if (!APPS[activeApp].back()) {
            APPS[activeApp].leave();
            RadioArbiter::instance().forceStandby();
            activeApp = -1;
            menuShow();
        }
    } else {
        APPS[activeApp].loop(c, wheel, press);
    }

    if (jumpToUpload && activeApp >= 0) {   // Wardrive's "home Wi-Fi" offer: switch to WD UPLOAD and start
        jumpToUpload = false;
        APPS[activeApp].leave();
        RadioArbiter::instance().forceStandby();
        activeApp = APP_WD_UPLOAD;
        upAutoStart = true;
        APPS[activeApp].enter();
    }

    lv_timer_handler();
    delay(5);
}
