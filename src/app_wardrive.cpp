#include "app_wardrive.h"
#include "app_common.h"
#include "app_ble.h"
#include "app_netrecon.h"
#include "wdupload.h"
#include "meshsniff.h"
#include "settings_backup.h"
#include "radio_arbiter.h"
#include "psram_alloc.h"
#include "bg_worker.h"
#include <Preferences.h>

const char *MESH_HEADER =
    "time_utc,network,node_id,name,role,kind,hops,rssi_dbm,snr_db,freq_mhz,"
    "lat,lon,alt_m,accuracy_m,node_lat,node_lon,extra\n";

static const uint32_t MAX_ROWS_PER_FILE = 50000;
static const uint32_t PASSIVE_MS_PER_CH = 300;

// Colors and the column/panel geometry live in theme.h.
static const int TILE   = 256;
static const int DEFAULT_ZOOM = 15;
static const int MIN_ZOOM = 12;      // tiles for 12..15 live in /tiles/<zoom>/
static const int MAX_ZOOM = 15;
static const char *TILE_FMT = "/tiles/%d/%d/%d.raw";   // 256x256 RGB565 little-endian, 131072 bytes
static const bool START_ON_ENTER = false;              // false: opening Wardrive waits for G

static int mapZoom = DEFAULT_ZOOM;
static lv_obj_t *wScr;                     // the wardrive screen
static lv_obj_t *zoomLabel;

static lv_obj_t *headLabel;
static lv_obj_t *infoLabel;
static lv_obj_t *recentLabel;
static lv_obj_t *mapPanel;
static lv_obj_t *mapMsg;
static lv_obj_t *posDot;
static lv_obj_t *tileImg[4];
static lv_image_dsc_t tileDsc[4];
static uint8_t  *tileBuf[4];
static int32_t   tileKeyX[4] = {-1, -1, -1, -1};
static int32_t   tileKeyY[4] = {-1, -1, -1, -1};
static int       tileKeyZ[4] = {-1, -1, -1, -1};

// WiGLE CSV 1.6, the layout wigle.net and wdgwars.pl both accept: a pre-header line, then 14 columns.
const char *WIGLE_HEADER =
    "WigleWifi-1.6,appRelease=" APP_VERSION ",model=T-LoRa-Pager,release=1.0,"
    "device=T-LoRa-Pager,display=ST7796,board=ESP32-S3,brand=LILYGO,star=Sol,body=3,subBody=0\n"
    "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,"
    "CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n";
// Same 14 WiGLE columns as Wi-Fi; BLE has no channel/frequency, and MfgrId carries the BT company ID.
const char *BLE_HEADER =
    "WigleWifi-1.6,appRelease=" APP_VERSION ",model=T-LoRa-Pager,release=1.0,"
    "device=T-LoRa-Pager,display=ST7796,board=ESP32-S3,brand=LILYGO,star=Sol,body=3,subBody=0\n"
    "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,"
    "CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n";

static File      logFile;
static char      logPath[48];
static File      meshFile;
static char      meshPath[48];
static File      bleFile;
static char      blePath[48];
static uint32_t  meshRows   = 0;
static uint32_t  logFileRows = 0, meshFileRows = 0;   // rows in the currently open wardrive files
static uint32_t  bleRows = 0, bleFileRows = 0;
#include "psram_alloc.h"
#include "bg_worker.h"



#include "app_common.h"
#include "app_subghz.h"
#include "app_wifichans.h"
#include "app_netrecon.h"
#include "app_pmkid.h"
#include "app_rogue.h"
#include "app_foxhunt.h"
#include "app_help.h"
#include "app_nfc.h"
#include "app_mc.h"
#include "app_wdcore.h"
#include "app_wdupload.h"
#include "app_settings.h"
#include "app_ble.h"

// Settings: display brightness and screen timeout (persisted across reboots via NVS), and a
// basic Wi-Fi connect/disconnect using the same /loot/network.csv credentials Net Recon reads.
// Unlike Net Recon, this connection is NOT dropped when you leave the Settings screen - the point
// is to have it available in the background for other features to use later.


uint32_t  toastUntil = 0;
char      toastText[64];
static uint32_t  mtNodes = 0, mcNodes = 0, mcRepeaters = 0;
static psram_unordered_map<uint64_t, bool> meshSeen;   // node key -> counted (PSRAM)
bool             sdOk       = false;
static bool      logging    = false;
static bool      scanning   = false;
static uint32_t  totalRows  = 0;
static psram_unordered_map<uint64_t, int8_t> seen;   // BSSID -> strongest RSSI logged (PSRAM)
static psram_unordered_map<uint64_t, bool> unlocated; // BSSIDs shown on screen but not logged yet (PSRAM)
static String    recent[4];

// Wardrive scan modes, switched with A so the same route can be driven in each and compared:
//   PASS300 - passive (listen for beacons only, no probe requests), 300 ms per channel. The default.
//   ACT100  - active (sends probe requests), 100 ms per channel, one sweep per scan.
//   TABLE   - active with a per-channel dwell, one channel per scan: 70 ms on 1/6/11, 50 ms on the other
//             2.4 GHz channels, 120 ms passive on 12-13 (the timings WarHog's node scheduler uses).
// Each mode keeps its own unique-AP set and clock, so switching modes never hides what another mode found.
enum ScanMode { SM_PASSIVE, SM_ACTIVE, SM_TABLE, SM_COUNT };
static const char *SCAN_MODE_NAME[SM_COUNT] = {"PASS300", "ACT100", "TABLE"};
static const uint8_t TABLE_CH[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
static const int     TABLE_N = sizeof(TABLE_CH) / sizeof(TABLE_CH[0]);
struct ScanStats {
    psram_unordered_map<uint64_t, bool> uniq;   // BSSIDs this mode has heard (PSRAM)
    uint32_t heard = 0;                        // every sighting, repeats included
    uint32_t sweeps = 0, sweepMsSum = 0;       // completed sweeps and their total duration
    uint32_t loggingMs = 0;                    // time spent scanning (wardrive started)
};
static ScanStats scanStats[SM_COUNT];

// "Home Wi-Fi" offer: when Wardrive hears the network saved in /loot/network.csv and files are waiting,
// the header offers U to jump to WD UPLOAD and start sending.
static bool homeHeard = false, homeChecked = false, homeOffer = false;
bool jumpToUpload = false, upAutoStart = false;

// Battery, refreshed every 10 s from the fuel gauge. -1 = not read yet.
int  battPct = -1;
bool battCharging = false;
static uint32_t battReadMs = 0;
bool battLow() { return battPct >= 0 && battPct <= 15 && !battCharging; }
void batteryTick()
{
    if (battReadMs && millis() - battReadMs < 10000) return;
    battReadMs = millis();
    if (instance.gauge.refresh()) battPct = instance.gauge.getStateOfCharge();
    battCharging = instance.ppm.isCharging();
}
static int  homePending = 0;
static int       scanModeSel = SM_PASSIVE;     // chosen mode (remembered across reboots)

static void scanModeSave()
{
    Preferences p;
    p.begin("wd", false);
    p.putUChar("scan", (uint8_t)scanModeSel);
    p.end();
    if (sdOk) settingsBackupNow();
}

// Whether the main menu shows the MeshCore note (unread DMs / "MeshCore off, DMs are missed"). Settings row.


void scanModeLoad()
{
    Preferences p;
    p.begin("wd", true);
    uint8_t m = p.getUChar("scan", SM_PASSIVE);
    p.end();
    scanModeSel = m < SM_COUNT ? m : SM_PASSIVE;
    p.begin("wd", true);
    mcNoteOn = p.getUChar("mcnote", 1) != 0;
    p.end();
}
static int       scanRunMode = SM_PASSIVE;     // mode the scan in flight was started with
static uint8_t   tableIdx = 0;
static uint32_t  scanStartMs = 0, sweepStartMs = 0;

static const char *authName(wifi_auth_mode_t m)
{
    switch (m) {
    case WIFI_AUTH_OPEN:            return "[ESS]";
    case WIFI_AUTH_WEP:             return "[WEP][ESS]";
    case WIFI_AUTH_WPA_PSK:         return "[WPA-PSK-TKIP][ESS]";
    case WIFI_AUTH_WPA2_PSK:        return "[WPA2-PSK-CCMP][ESS]";
    case WIFI_AUTH_WPA_WPA2_PSK:    return "[WPA-PSK-TKIP][WPA2-PSK-CCMP][ESS]";
    case WIFI_AUTH_WPA2_ENTERPRISE: return "[WPA2-EAP-CCMP][ESS]";
    case WIFI_AUTH_WPA3_PSK:        return "[WPA3-SAE-CCMP][ESS]";
    case WIFI_AUTH_WPA2_WPA3_PSK:   return "[WPA2-PSK-CCMP][WPA3-SAE-CCMP][ESS]";
    default:                        return "[ESS]";
    }
}

// WiGLE requires SSIDs with commas/quotes to be CSV-quoted.
String csvField(const String &s)
{
    if (s.indexOf(',') < 0 && s.indexOf('"') < 0) return s;
    String out = "\"";
    for (size_t i = 0; i < s.length(); i++) {
        if (s[i] == '"') out += '"';
        out += s[i];
    }
    return out + "\"";
}

// '#' would start LVGL recolor markup, so keep it out of text shown on screen.
String uiSafe(const String &s)
{
    String c = s;
    c.replace("#", "?");
    return c;
}

bool fixGood()
{
    return instance.gps.location.isValid() &&
           instance.gps.location.age() < MAX_FIX_AGE_MS &&
           instance.gps.hdop.isValid() && instance.gps.hdop.hdop() <= MAX_HDOP &&
           instance.gps.date.isValid() && instance.gps.date.year() >= 2024 &&
           instance.gps.time.isValid();
}


bool gpsClockValid()
{
    return instance.gps.date.isValid() && instance.gps.time.isValid() && instance.gps.date.year() >= 2024;
}

// Opens a new CSV once the GPS clock is valid so the filename is unique.
bool openCsv(File &f, char *path, size_t pathSize, const char *prefix, const char *header)
{
    if (f) return true;
    if (!sdOk || !gpsClockValid()) return false;
    SD.mkdir("/loot/wardrive");
    snprintf(path, pathSize, "/loot/wardrive/%s-%04u%02u%02u-%02u%02u%02u.csv", prefix,
             instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
             instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second());
    f = SD.open(path, FILE_WRITE);
    if (!f) return false;
    f.print(header);
    f.flush();
    return true;
}

static bool openLog() { return openCsv(logFile, logPath, sizeof(logPath), "wardrive", WIGLE_HEADER); }

static uint64_t fnv1a(const char *s)
{
    uint64_t h = 1469598103934665603ULL;
    while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ULL; }
    return h;
}

static void handleMesh(const MeshEvent &ev)
{
    const char *net = ev.meshtastic ? "meshtastic" : "meshcore";

    if (ev.isNode) {
        char key[40];
        snprintf(key, sizeof(key), "%s:%s", net, ev.nodeId);
        if (meshSeen.emplace(fnv1a(key), true).second) {
            if (ev.meshtastic) mtNodes++; else mcNodes++;
            if (!ev.meshtastic && strcmp(ev.role, "repeater") == 0) mcRepeaters++;
        }
    }

    char who[48];
    if (ev.name[0]) snprintf(who, sizeof(who), "%s", ev.name);
    else if (ev.nodeId[0]) snprintf(who, sizeof(who), "%s", ev.nodeId);
    else snprintf(who, sizeof(who), "(%s)", ev.kind);
    for (int k = 3; k > 0; k--) recent[k] = recent[k - 1];
    recent[0] = String(ev.meshtastic ? "#" HEX_YEL " MT# " : "#" HEX_MAG " MC# ") +
                (strcmp(ev.role, "repeater") == 0 ? "#" HEX_GREEN " RPT# " : "") +
                uiSafe(who) + "  " + String((int)ev.rssi) + " dB";

    if (!logging || !gpsClockValid() || !openCsv(meshFile, meshPath, sizeof(meshPath), "mesh", MESH_HEADER)) return;

    bool pos = fixGood();
    char fixPart[64] = ",,,";
    if (pos) {
        snprintf(fixPart, sizeof(fixPart), "%.6f,%.6f,%.1f,%.1f",
                 instance.gps.location.lat(), instance.gps.location.lng(),
                 instance.gps.altitude.isValid() ? instance.gps.altitude.meters() : 0.0,
                 instance.gps.hdop.hdop() * ACCURACY_PER_HDOP);
    }
    char nodePos[40] = ",";
    if (ev.hasLoc) snprintf(nodePos, sizeof(nodePos), "%.6f,%.6f", ev.lat, ev.lon);

    char row[400];
    snprintf(row, sizeof(row), "%04u-%02u-%02u %02u:%02u:%02u,%s,%s,%s,%s,%s,%d,%.0f,%.1f,%.3f,%s,%s,%s",
             instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
             instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second(),
             net, ev.nodeId, csvField(String(ev.name)).c_str(), ev.role, ev.kind, (int)ev.hops,
             ev.rssi, ev.snr, ev.freqMHz, fixPart, nodePos, ev.extra);
    meshFile.println(row);
    meshFile.flush();
    meshRows++;
    if (++meshFileRows >= MAX_ROWS_PER_FILE) {
        meshFile.close();
        meshFile = File();
        meshFileRows = 0;
    }
}

static void logNetwork(int i)
{
    uint8_t *b = WiFi.BSSID(i);
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | b[k];
    int rssi = WiFi.RSSI(i);

    auto it = seen.find(key);
    if (it != seen.end() && rssi < it->second + RELOG_RSSI_DELTA) return;
    seen[key] = (int8_t)rssi;
    unlocated.erase(key);

    char row[320];
    String ssid = csvField(WiFi.SSID(i));
    int ch = WiFi.channel(i);
    int freq = ch == 14 ? 2484 : 2407 + 5 * ch;   // 2.4 GHz channel -> MHz
    snprintf(row, sizeof(row),
             "%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%04u-%02u-%02u %02u:%02u:%02u,%d,%d,%d,%.6f,%.6f,%.1f,%.1f,,,WIFI",
             b[0], b[1], b[2], b[3], b[4], b[5], ssid.c_str(), authName(WiFi.encryptionType(i)),
             instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
             instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second(),
             ch, freq, rssi,
             instance.gps.location.lat(), instance.gps.location.lng(),
             instance.gps.altitude.isValid() ? instance.gps.altitude.meters() : 0.0,
             instance.gps.hdop.hdop() * ACCURACY_PER_HDOP);
    logFile.println(row);
    totalRows++;
    logFileRows++;

    for (int k = 3; k > 0; k--) recent[k] = recent[k - 1];
    recent[0] = String("#" HEX_CYAN " WF# ") + uiSafe(WiFi.SSID(i).length() ? WiFi.SSID(i) : String("<hidden>")) +
                "  " + String(rssi) + " dB";
}

// Without a usable fix a row would have no position, which WiGLE and wdgwars.pl reject, so the
// network is only shown on screen. It gets logged by the first scan that hears it with a fix.
static void noteUnlocated(int i)
{
    uint8_t *b = WiFi.BSSID(i);
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | b[k];
    if (seen.count(key) || !unlocated.emplace(key, true).second) return;

    for (int k = 3; k > 0; k--) recent[k] = recent[k - 1];
    recent[0] = String("#" HEX_DIM " WF*# ") + uiSafe(WiFi.SSID(i).length() ? WiFi.SSID(i) : String("<hidden>")) +
                "  " + String(WiFi.RSSI(i)) + " dB";
}

// Starts one scan in the selected mode (see ScanMode above).
static void startWardriveScan()
{
    scanRunMode = scanModeSel;
    scanStartMs = millis();
    // async, hidden SSIDs shown
    if (scanRunMode == SM_ACTIVE) {
        WiFi.scanNetworks(true, true, false, 100);
    } else if (scanRunMode == SM_TABLE) {
        uint8_t ch = TABLE_CH[tableIdx];
        bool passive = ch >= 12;
        uint16_t dwell = passive ? 120 : (ch == 1 || ch == 6 || ch == 11 ? 70 : 50);
        if (tableIdx == 0) sweepStartMs = scanStartMs;
        WiFi.scanNetworks(true, true, passive, dwell, ch);
    } else {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
    }
    scanning = true;
}

static void handleScanResult()
{
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    scanning = false;

    // Sweep timing for the mode that started this scan (a TABLE sweep is one scan per channel).
    {
        ScanStats &st = scanStats[scanRunMode];
        if (scanRunMode == SM_TABLE) {
            if (++tableIdx >= TABLE_N) { tableIdx = 0; st.sweeps++; st.sweepMsSum += millis() - sweepStartMs; }
        } else {
            st.sweeps++;
            st.sweepMsSum += millis() - scanStartMs;
        }
    }
    if (n > 0 && logging) {
        ScanStats &st = scanStats[scanRunMode];
        for (int i = 0; i < n; i++) {
            uint8_t *bb = WiFi.BSSID(i);
            uint64_t k = 0;
            for (int j = 0; j < 6; j++) k = (k << 8) | bb[j];
            st.uniq[k] = true;
            st.heard++;
            if (!homeHeard && netCredsOk && WiFi.SSID(i) == netSsid) homeHeard = true;
        }
        if (fixGood() && openLog()) {
            for (int i = 0; i < n; i++) logNetwork(i);
            logFile.flush();
            if (logFileRows >= MAX_ROWS_PER_FILE) {   // start a fresh file before it gets too big to upload
                logFile.close();
                logFile = File();
                logFileRows = 0;
            }
        } else {
            for (int i = 0; i < n; i++) noteUnlocated(i);
        }
    }
    WiFi.scanDelete();
}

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
// Closes the current CSVs and starts a new session: the next fix opens new, timestamped files.
// Returns how many files were closed.
static int closeFiles()
{
    int closed = 0;
    if (logFile)  { logFile.flush();  logFile.close();  logFile = File();  closed++; }
    if (meshFile) { meshFile.flush(); meshFile.close(); meshFile = File(); closed++; }
    if (bleFile)  { bleFile.flush();  bleFile.close();  bleFile = File();  closed++; }
    logFileRows = meshFileRows = bleFileRows = 0;
    return closed;
}

void toast(const char *text)
{
    snprintf(toastText, sizeof(toastText), "%s", text);
    toastUntil = millis() + 3000;
}

// G: start scanning and logging. The next fix opens fresh timestamped files.
static void startWardrive()
{
    if (logging) { toast("#" HEX_CYAN " ALREADY RUNNING#"); return; }
    logging = true;
    meshSetPaused(false);
    bleSetPaused(false);
    toast("#" HEX_GREEN " STARTED#");
}

// S: stop Wi-Fi, mesh and BLE scanning, and close the CSVs so the card can be pulled.
static void stopWardrive()
{
    if (!logging) { toast("#" HEX_YEL " ALREADY STOPPED#"); return; }
    int n = closeFiles();
    logging = false;
    meshSetPaused(true);
    bleSetPaused(true);
    char msg[64];
    snprintf(msg, sizeof(msg), "#" HEX_MAG " STOPPED#  #" HEX_CYAN " %d FILE%s SAVED#", n, n == 1 ? "" : "S");
    toast(msg);
}

static int exportSession()
{
    int closed = closeFiles();
    totalRows = meshRows = bleRows = bleTrackers = 0;
    mtNodes = mcNodes = mcRepeaters = 0;
    lastTrackerMs = 0;
    seen.clear();
    unlocated.clear();
    for (auto &st : scanStats) st = ScanStats();   // a new session compares the modes from scratch
    tableIdx = 0;
    meshSeen.clear();
    bleSeen.clear();
    bleTrackerSeen.clear();
    for (int k = 0; k < 4; k++) recent[k] = "";
    return closed;
}

// Unique APs this mode has heard per minute of scanning, and its average sweep time in seconds.
static unsigned scanRate(int mode)
{
    const ScanStats &st = scanStats[mode];
    if (st.loggingMs < 3000) return 0;   // too short to mean anything
    return (unsigned)(st.uniq.size() * 60000.0 / st.loggingMs + 0.5);
}
static float scanSweepSec(int mode)
{
    const ScanStats &st = scanStats[mode];
    return st.sweeps ? st.sweepMsSum / 1000.0f / st.sweeps : 0.0f;
}

static void updateUi()
{
    const char *fix, *fixCol;
    if (fixGood())                          { fix = "FIX";    fixCol = HEX_GREEN; }
    else if (instance.gps.location.isValid()) { fix = "WEAK";   fixCol = HEX_YEL; }
    else                                    { fix = "NO FIX"; fixCol = HEX_MAG; }
    lv_label_set_text_fmt(headLabel, "#%s %s#  #%s %s#",
        logging ? HEX_CYAN : HEX_MAG, logging ? "LOGGING" : "STOPPED", fixCol, fix);
    if (!sdOk) lv_label_set_text(headLabel, "#" HEX_RED " NO SD CARD - NOT SAVING#");
    else if (battLow()) lv_label_set_text_fmt(headLabel, "#" HEX_RED " LOW BATTERY %d%%#", battPct);
    else if (homeOffer && logging) lv_label_set_text_fmt(headLabel, "#" HEX_GREEN " HOME WI-FI: U UPLOADS (%d)#", homePending);
    if (millis() < toastUntil) lv_label_set_text(headLabel, toastText);
    // "142" logged networks, plus "(+7)" heard but not logged yet because there was no fix.
    char apsText[24];
    if (unlocated.empty()) snprintf(apsText, sizeof(apsText), "%u", (unsigned)seen.size());
    else snprintf(apsText, sizeof(apsText), "%u (+%u)", (unsigned)seen.size(), (unsigned)unlocated.size());
    lv_label_set_text_fmt(infoLabel,
        "#" HEX_DIM " SATS# %u   #" HEX_DIM " HDOP# %.1f\n"
        "#" HEX_DIM " APS# %s   #" HEX_DIM " ROWS# %u\n"
        "#" HEX_DIM " MT# %u   #" HEX_DIM " MC# %u   #" HEX_DIM " RPT# %u   #" HEX_DIM " BLE# %u\n"
        "#" HEX_DIM " SD# %s   #" HEX_DIM " MESH# %s\n"
        "#" HEX_DIM " SCAN# %s %u %u/M %.1fs",
        instance.gps.satellites.isValid() ? (unsigned)instance.gps.satellites.value() : 0u,
        instance.gps.hdop.isValid() ? instance.gps.hdop.hdop() : 0.0,
        apsText, (unsigned)totalRows,
        (unsigned)mtNodes, (unsigned)mcNodes, (unsigned)mcRepeaters, (unsigned)bleSeen.size(),
        sdOk ? (logFile || meshFile || bleFile ? "OK" : "WAIT") : "NONE",
        meshAvailable() ? meshModeName() : "N/A",
        SCAN_MODE_NAME[scanModeSel], (unsigned)scanStats[scanModeSel].uniq.size(),
        scanRate(scanModeSel), scanSweepSec(scanModeSel));
    lv_label_set_text_fmt(recentLabel, "%s\n%s\n%s\n%s",
        recent[0].c_str(), recent[1].c_str(), recent[2].c_str(), recent[3].c_str());

    if (millis() - lastTrackerMs < 15000) lv_obj_clear_flag(trkBadge, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(trkBadge, LV_OBJ_FLAG_HIDDEN);
}

// Reads one tile into its PSRAM buffer; leaves the image blank when the file is missing.
static void loadTile(int slot, int32_t tx, int32_t ty)
{
    if (tileKeyX[slot] == tx && tileKeyY[slot] == ty && tileKeyZ[slot] == mapZoom) return;
    tileKeyX[slot] = tx;
    tileKeyY[slot] = ty;
    tileKeyZ[slot] = mapZoom;
    const size_t bytes = TILE * TILE * 2;
    if (!tileBuf[slot]) tileBuf[slot] = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    if (!tileBuf[slot]) return;

    char path[48];
    snprintf(path, sizeof(path), TILE_FMT, mapZoom, (int)tx, (int)ty);
    File f = sdOk ? SD.open(path, FILE_READ) : File();
    bool ok = f && f.size() == bytes && f.read(tileBuf[slot], bytes) == bytes;
    if (f) f.close();
    if (!ok) memset(tileBuf[slot], 0, bytes);   // black square: no tile for this spot
    lv_image_set_src(tileImg[slot], &tileDsc[slot]);
    lv_obj_invalidate(tileImg[slot]);
}

// Centers the 226x222 panel on the GPS position using Web Mercator pixels at mapZoom.
// Until the first fix it shows downtown Denver (Civic Center); after a fix it follows the GPS and,
// if the fix is lost, stays at the last known position.
static void updateMap()
{
    static double lat = 39.7392, lng = -104.9903;
    if (fixGood()) {
        lat = instance.gps.location.lat();
        lng = instance.gps.location.lng();
        lv_obj_add_flag(mapMsg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(posDot, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(posDot, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(mapMsg, LV_OBJ_FLAG_HIDDEN);
    }

    double world = (double)TILE * (double)(1 << mapZoom);
    double wx = (lng + 180.0) / 360.0 * world;
    double latRad = lat * M_PI / 180.0;
    double wy = (1.0 - log(tan(latRad) + 1.0 / cos(latRad)) / M_PI) / 2.0 * world;

    double left = wx - MAP_W / 2.0;
    double top  = wy - MAP_H / 2.0;
    int32_t col0 = (int32_t)floor(left / TILE);
    int32_t row0 = (int32_t)floor(top / TILE);

    for (int i = 0; i < 4; i++) {
        int32_t tx = col0 + (i & 1);
        int32_t ty = row0 + (i >> 1);
        loadTile(i, tx, ty);
        lv_obj_set_pos(tileImg[i], (int32_t)(tx * TILE - left), (int32_t)(ty * TILE - top));
    }

    // Zoom badge: level and how much ground the 226 px panel covers at this latitude.
    double kmAcross = MAP_W * 40075.016686 * cos(latRad) / (TILE * (double)(1 << mapZoom));
    lv_label_set_text_fmt(zoomLabel, "Z%d  %.1f KM", mapZoom, kmAcross);
}

static void buildUi()
{
    wScr = themeNewScreen();
    themeAddBgLeft(wScr);   // synthwave city behind the stats column; first, so it sits under everything

    headLabel = lv_label_create(wScr);
    lv_label_set_recolor(headLabel, true);
    lv_obj_set_style_text_font(headLabel, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(headLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(headLabel, COL_W);
    lv_obj_align(headLabel, LV_ALIGN_TOP_LEFT, 5, 4);

    themeBar(wScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);     // accent rule under the headline
    themeBar(wScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    infoLabel = lv_label_create(wScr);
    lv_label_set_recolor(infoLabel, true);
    lv_obj_set_style_text_font(infoLabel, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(infoLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(infoLabel, COL_W);
    lv_obj_align(infoLabel, LV_ALIGN_TOP_LEFT, 5, 38);

    recentLabel = lv_label_create(wScr);
    lv_label_set_recolor(recentLabel, true);
    lv_obj_set_style_text_font(recentLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(recentLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(recentLabel, COL_W);
    lv_obj_align(recentLabel, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(wScr);

    mapPanel = lv_obj_create(wScr);
    lv_obj_remove_style_all(mapPanel);
    lv_obj_set_size(mapPanel, MAP_W, MAP_H);
    lv_obj_set_pos(mapPanel, MAP_X, 0);
    lv_obj_set_style_bg_color(mapPanel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(mapPanel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(mapPanel, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < 4; i++) {
        memset(&tileDsc[i], 0, sizeof(tileDsc[i]));
        tileDsc[i].header.magic  = LV_IMAGE_HEADER_MAGIC;
        tileDsc[i].header.cf     = LV_COLOR_FORMAT_RGB565;
        tileDsc[i].header.w      = TILE;
        tileDsc[i].header.h      = TILE;
        tileDsc[i].header.stride = TILE * 2;
        tileDsc[i].data_size     = TILE * TILE * 2;
        tileBuf[i] = (uint8_t *)heap_caps_malloc(TILE * TILE * 2, MALLOC_CAP_SPIRAM);
        if (tileBuf[i]) memset(tileBuf[i], 0, TILE * TILE * 2);
        tileDsc[i].data = tileBuf[i];
        tileImg[i] = lv_image_create(mapPanel);
        if (tileBuf[i]) lv_image_set_src(tileImg[i], &tileDsc[i]);
        lv_obj_set_pos(tileImg[i], -TILE, -TILE);
    }

    posDot = lv_obj_create(mapPanel);
    lv_obj_remove_style_all(posDot);
    lv_obj_set_size(posDot, 10, 10);
    lv_obj_set_pos(posDot, MAP_W / 2 - 5, MAP_H / 2 - 5);
    lv_obj_set_style_radius(posDot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(posDot, lv_color_hex(C_MAG), 0);
    lv_obj_set_style_bg_opa(posDot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(posDot, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_border_width(posDot, 2, 0);
    lv_obj_add_flag(posDot, LV_OBJ_FLAG_HIDDEN);

    mapMsg = lv_label_create(mapPanel);
    lv_obj_set_style_text_font(mapMsg, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(mapMsg, lv_color_hex(C_MAG), 0);
    lv_label_set_text(mapMsg, "WAITING FOR GPS");
    lv_obj_set_style_bg_color(mapMsg, lv_color_hex(C_BG), 0);   // dark tag so it reads over the streets
    lv_obj_set_style_bg_opa(mapMsg, LV_OPA_80, 0);
    lv_obj_set_style_pad_all(mapMsg, 3, 0);
    lv_obj_align(mapMsg, LV_ALIGN_BOTTOM_MID, 0, -6);

    zoomLabel = lv_label_create(mapPanel);
    lv_obj_set_style_text_font(zoomLabel, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(zoomLabel, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_bg_color(zoomLabel, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(zoomLabel, LV_OPA_70, 0);
    lv_obj_set_style_pad_all(zoomLabel, 2, 0);
    lv_label_set_text(zoomLabel, "Z15");
    lv_obj_align(zoomLabel, LV_ALIGN_TOP_RIGHT, -4, 4);

    trkBadge = lv_label_create(mapPanel);
    lv_obj_set_style_text_font(trkBadge, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(trkBadge, lv_color_hex(C_MAG), 0);
    lv_obj_set_style_bg_color(trkBadge, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(trkBadge, LV_OPA_70, 0);
    lv_obj_set_style_pad_all(trkBadge, 2, 0);
    lv_label_set_text(trkBadge, "TRACKER");
    lv_obj_align(trkBadge, LV_ALIGN_TOP_LEFT, 4, 4);
    lv_obj_add_flag(trkBadge, LV_OBJ_FLAG_HIDDEN);
}



// ---------- Wardrive app ----------

static void wardriveEnter()
{
    RadioArbiter::instance().acquire(RADIO_OWNER_MESHSNIFF);
    exportSession();   // each visit starts with fresh counters and new files
    netLoadCreds();    // the saved home network, so hearing it can offer an upload
    homeHeard = homeChecked = homeOffer = false;
    logging = false;
    meshSetPaused(true);
    bleSetPaused(true);
    mapZoom = DEFAULT_ZOOM;
    lv_screen_load(wScr);
    updateMap();
    if (START_ON_ENTER) {
        startWardrive();
    } else {
        toast("#" HEX_YEL " PRESS G TO START#");
        toastUntil = millis() + 8000;
    }
}

static void wardriveLeave()
{
    closeFiles();
    logging = false;
    meshSetPaused(true);
    bleSetPaused(true);
    RadioArbiter::instance().release(RADIO_OWNER_MESHSNIFF);
}

static bool wardriveBack() { return false; }   // one page: Backspace always returns to the menu

static void wardriveLoop(char c, int wheel, bool press)
{
    if (c == 'g' || c == 'G') {
        startWardrive();
    } else if (c == 's' || c == 'S') {
        stopWardrive();
    } else if (c == ' ') {
        if (logging) stopWardrive(); else startWardrive();
    } else if ((c == 'u' || c == 'U') && homeOffer) {
        jumpToUpload = true;   // handled in loop(): leaves Wardrive (closing its files) and starts the upload
    } else if (c == 'a' || c == 'A') {
        int prev = scanModeSel;
        scanModeSel = (scanModeSel + 1) % SM_COUNT;
        scanModeSave();
        char msg[64];   // report the mode just left, so runs can be compared without writing numbers down
        snprintf(msg, sizeof(msg), "#" HEX_YEL " %s: %u AP  %u/MIN#", SCAN_MODE_NAME[prev],
                 (unsigned)scanStats[prev].uniq.size(), scanRate(prev));
        toast(msg);
        toastUntil = millis() + 5000;
    } else if (c == 'm' || c == 'M') {
        meshSetMode((MeshMode)((meshMode() + 1) % 4));
    } else if (c == 'e' || c == 'E') {
        int n = exportSession();
        char msg[64];
        if (n) snprintf(msg, sizeof(msg), "#" HEX_GREEN " EXPORTED# #" HEX_CYAN " %d FILE%s#", n, n == 1 ? "" : "S");
        else   snprintf(msg, sizeof(msg), "#" HEX_YEL " NOTHING TO EXPORT#");
        toast(msg);
    }

    // Scroll wheel: turn to zoom (clockwise = in), press to return to the default zoom.
    if (wheel || press) {
        int z = press ? DEFAULT_ZOOM : mapZoom + wheel;
        z = z < MIN_ZOOM ? MIN_ZOOM : (z > MAX_ZOOM ? MAX_ZOOM : z);
        if (z != mapZoom) {
            mapZoom = z;
            updateMap();   // redraw now instead of waiting for the next 500 ms tick
        }
    }

    MeshEvent mev;
    if (meshPoll(mev)) handleMesh(mev);

    BleEvent bev;
    while (blePoll(bev)) bleHandle(bev);

    // First time the saved home network is heard: count what's waiting and, if anything, offer an upload.
    if (homeHeard && !homeChecked) {
        homeChecked = true;
        homePending = (sdOk && wdupHasKey(WDUP_WIGLE) ? wdupPending(WDUP_WIGLE, strlen(WIGLE_HEADER) + 20) : 0) +
                      (sdOk && wdupHasKey(WDUP_WDG)   ? wdupPending(WDUP_WDG, strlen(WIGLE_HEADER) + 20)   : 0);
        // files from this session aren't closed yet, so also offer when there are none but rows were logged
        homeOffer = homePending > 0 || totalRows > 0;
        if (homeOffer && homePending == 0) homePending = 1;
    }

    // Time spent scanning, per mode, for the APs-per-minute figure.
    static uint32_t lastTickMs = 0;
    uint32_t nowMs = millis();
    if (logging && lastTickMs && nowMs - lastTickMs < 1000) scanStats[scanModeSel].loggingMs += nowMs - lastTickMs;
    lastTickMs = nowMs;

    if (!isWifiScanningActive() && logging) {
        startWardriveScan();
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) {
        lastUi = millis();
        updateUi();
        updateMap();
    }
}



bool wardriveIsScanning()
{
    return scanning;
}

void wardriveHandleScanResult()
{
    handleScanResult();
}

void wardriveBuildUi()
{
    buildUi();
}

const App appWardrive = {
    "WARDRIVE", "WI-FI + BLE + MESH LOGGER",
    "Logs Wi-Fi, BLE (with a tracker alert) and Meshtastic / MeshCore nodes with GPS positions to the SD card, over a live Denver map. CSVs upload to WiGLE and WDGWars.",
    wardriveEnter, wardriveLeave, wardriveLoop, wardriveBack
};
