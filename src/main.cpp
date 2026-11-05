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

static const double   MAX_HDOP         = 5.0;   // ignore fixes worse than this
static const double   ACCURACY_PER_HDOP = 5.0;  // rough metres of error per HDOP unit
static const uint32_t MAX_FIX_AGE_MS   = 2000;
static const int      RELOG_RSSI_DELTA = 10;    // re-log an AP when seen this much stronger
static const uint32_t PASSIVE_MS_PER_CH = 300;

// Colors and the column/panel geometry live in theme.h.
static const int TILE   = 256;
static const int DEFAULT_ZOOM = 15;
static const int MIN_ZOOM = 12;      // tiles for 12..15 live in /tiles/<zoom>/
static const int MAX_ZOOM = 15;
static const char *TILE_FMT = "/tiles/%d/%d/%d.raw";   // 256x256 RGB565 little-endian, 131072 bytes
static const bool START_ON_ENTER = false;              // false: opening Wardrive waits for G

static int mapZoom = DEFAULT_ZOOM;
static std::atomic<int>  wheelDelta{0};    // scroll wheel clicks since the last loop pass (+ = clockwise)
static std::atomic<bool> wheelPress{false};// wheel button pressed since the last loop pass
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
static const char *WIGLE_HEADER =
    "WigleWifi-1.6,appRelease=" APP_VERSION ",model=T-LoRa-Pager,release=1.0,"
    "device=T-LoRa-Pager,display=ST7796,board=ESP32-S3,brand=LILYGO,star=Sol,body=3,subBody=0\n"
    "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,"
    "CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n";
// wdgwars.pl accepts CSV files up to 40 MB and recommends ~80-100k networks per file.
static const uint32_t MAX_ROWS_PER_FILE = 50000;
static const char *MESH_HEADER =
    "time_utc,network,node_id,name,role,kind,hops,rssi_dbm,snr_db,freq_mhz,"
    "lat,lon,alt_m,accuracy_m,node_lat,node_lon,extra\n";
// Same 14 WiGLE columns as Wi-Fi; BLE has no channel/frequency, and MfgrId carries the BT company ID.
static const char *BLE_HEADER =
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
static uint32_t  bleRows = 0, bleFileRows = 0, bleTrackers = 0;
static std::unordered_map<uint64_t, int8_t> bleSeen;       // MAC -> strongest RSSI logged
static std::unordered_map<uint64_t, bool>   bleTrackerSeen; // MACs already counted as trackers
static bool      bleRunning = false;
static uint32_t  lastTrackerMs = 0;   // for the alert banner's "still nearby" window
static String    bleRecent[4];
static lv_obj_t *bleScr, *bleHead, *bleInfo, *bleRecentLabel, *bleAlert, *bleAlertSub;
static lv_obj_t *trkBadge;   // small "TRACKER" flag on the Wardrive map panel
static void bleHandle(const BleEvent &ev);   // defined in the BLE Scan app section below

// Fox Hunt: pick a Wi-Fi/BLE/mesh target seen nearby, then track its live signal strength.
enum FoxKind { FOX_WIFI, FOX_BLE, FOX_MT, FOX_MC };
struct FoxCandidate {
    FoxKind  kind;
    char     id[20];     // BSSID/MAC "AA:BB:..." or a mesh node id
    char     name[32];
    int      rssi;
    uint32_t lastMs;
};
static const int    FOX_MAX = 40;   // candidates tracked; the list scrolls, 5 rows visible at once
static const int    FOX_ROWS = 5;
static const int    FOX_HIST = 24;         // sparkline samples kept
static const int    FOX_RSSI_MIN = -95;    // meter's 0%
static const int    FOX_RSSI_MAX = -35;    // meter's 100%
// Radar geometry. There's no antenna array on this board, so there's no real bearing: the sweep is a
// cosmetic "still searching" animation, and the blip sits at a fixed angle, with its distance from
// center (not its direction) mapped from signal strength.
static const int    FOX_RADAR_CX = MAP_W / 2;
static const int    FOX_RADAR_CY = 68;
static const int    FOX_RADAR_R  = 54;
static const uint32_t FOX_SWEEP_PERIOD_MS = 4000;
static FoxCandidate foxCands[FOX_MAX];
static int           foxCandCount = 0;
static int           foxSel = 0;
static int           foxTop = 0;   // first candidate shown, when the list is longer than the screen
static bool          foxHunting = false;   // false = picking a target, true = locked onto one
static bool          foxScanning = false;  // this app's own Wi-Fi scan in flight
static FoxCandidate  foxTarget;
static uint32_t      foxLastSeenMs = 0;
static int            foxHistory[FOX_HIST];
static int            foxHistCount = 0;

// Rogue AP / evil-twin detector: flags the same SSID seen with mismatched security, or seen on a
// BSSID that doesn't match an SSID's entry in an optional, user-maintained trusted-AP list.
struct RogueAlert { char ssid[33]; char detail[64]; uint8_t severity; uint32_t lastMs; };  // severity: 2 impersonator, 1 mismatch
struct TrustedAP  { char ssid[33]; uint8_t bssid[6]; };
static const int    ROGUE_MAX  = 20;
static const int    ROGUE_ROWS = 4;   // 5 rows at this spacing overlapped the hint line at the bottom
static const int    TRUST_MAX  = 20;
static RogueAlert   rogueAlerts[ROGUE_MAX];
static int           rogueCount = 0;
static int           rogueSel = 0, rogueTop = 0;
static bool          rogueScanning = false;
static int           rogueApsThisScan = 0;
static TrustedAP     trustedAPs[TRUST_MAX];
static int           trustedCount = 0;

// Wi-Fi channel analyzer: per-channel AP count, strongest signal and security mix, from the
// most recent scan pass (not accumulated across passes, so it reflects what's there right now).
struct ChanStat { int count; int bestRssi; int open, wep, wpa2, wpa3; };
static const int CHAN_MIN = 1, CHAN_MAX = 14;
static ChanStat  chanStats[CHAN_MAX + 1];   // index 1..14, 0 unused
static int       chanSel = 1;
static bool      chanScanning = false;
static int       chanTotalAPs = 0;

// Network recon: joins a Wi-Fi network (credentials from an SD file, never typed on-device) and
// does an ICMP ping sweep of its own /24, then a bounded TCP port scan + banner grab on one host
// at a time. The only app here that actually associates to a network instead of only listening.
enum NetPhase { NET_IDLE, NET_CONNECTING, NET_SWEEPING, NET_READY, NET_PORTSCAN };
static const int      NET_MAX_HOSTS = 254;
static const uint16_t NET_PORTS[] = {21, 22, 23, 25, 53, 80, 110, 143, 443, 445, 993, 995, 3306, 3389, 5900, 8080};
static const int      NET_PORT_COUNT = sizeof(NET_PORTS) / sizeof(NET_PORTS[0]);
static const int      NET_ROWS = 4;   // 5 rows at this spacing overlapped the hint line at the bottom

static NetPhase  netPhase = NET_IDLE;
static char      netSsid[33] = "";
static char      netPass[65] = "";
static bool      netCredsOk = false;
static void netLoadCreds();   // defined with Net Recon below; Wardrive and WD Upload use it too
static uint32_t  netPhaseSinceMs = 0;
static int       netSweepIdx = 1;            // last octet being pinged, 1..254
static uint8_t   netAliveList[NET_MAX_HOSTS];
static int       netAliveCount = 0;
static int       netSel = 0, netTop = 0;
static esp_ping_handle_t netPingHdl = nullptr;
static volatile bool netPingDone = false, netPingAlive = false;
static int       netPortIdx = 0;
static char      netPortResult[512];
static int       netPortScanHost = -1;        // which netAliveList[] entry is being scanned

// PMKID / handshake capture: lets the user pick a nearby AP, then injects a single Open-System
// Auth + Association Request (standard WPA2-PSK/CCMP RSN IE, re-sent a few times) to prompt the
// AP into starting the 4-way handshake, while recording every beacon/EAPOL frame from that BSSID
// to a .pcap file. Nothing is parsed or cracked on-device - the pcap is for hcxpcapngtool/hashcat
// on a PC. Only point this at an AP you own or are explicitly authorized to test.
struct PmkTarget { uint8_t bssid[6]; char ssid[33]; int channel; int rssi; };
static const int      PMK_MAX = 20;
static const int      PMK_ROWS = 4;   // 5 rows at this spacing overlapped the hint line at the bottom
static const uint32_t PMK_RETRY_MS = 3000;
static const int      PMK_MAX_RETRIES = 6;
static PmkTarget pmkCands[PMK_MAX];
static int       pmkCandCount = 0, pmkSel = 0, pmkTop = 0;
static bool      pmkScanning = false;
static bool      pmkCapturing = false;
static PmkTarget pmkTarget;
static File      pmkFile;
static char      pmkPath[48];
static uint32_t  pmkEapolCount = 0, pmkBeaconCount = 0, pmkRetries = 0, pmkLastRetryMs = 0, pmkStartMs = 0;
static String    pmkRecent[4];

// Settings: display brightness and screen timeout (persisted across reboots via NVS), and a
// basic Wi-Fi connect/disconnect using the same /loot/network.csv credentials Net Recon reads.
// Unlike Net Recon, this connection is NOT dropped when you leave the Settings screen - the point
// is to have it available in the background for other features to use later.
static Preferences prefs;
static const uint32_t SETTINGS_TIMEOUT_MS[] = {0, 15000, 30000, 60000, 120000, 300000};
static const char    *SETTINGS_TIMEOUT_LABEL[] = {"OFF", "15S", "30S", "60S", "2M", "5M"};
static const int      SETTINGS_TIMEOUT_COUNT = sizeof(SETTINGS_TIMEOUT_MS) / sizeof(SETTINGS_TIMEOUT_MS[0]);
static uint8_t   settingsBrightness = DEVICE_MAX_BRIGHTNESS_LEVEL;   // 1..16 on this board
static int       settingsTimeoutIdx = 3;                              // default 60S
static uint32_t  lastInputMs = 0;
static bool      screenDimmed = false;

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

static uint32_t  toastUntil = 0;
static char      toastText[64];
static uint32_t  mtNodes = 0, mcNodes = 0, mcRepeaters = 0;
static std::unordered_map<uint64_t, bool> meshSeen;   // node key -> counted
static bool      sdOk       = false;
static bool      logging    = false;
static bool      scanning   = false;
static uint32_t  totalRows  = 0;
static std::unordered_map<uint64_t, int8_t> seen;   // BSSID -> strongest RSSI logged
static std::unordered_map<uint64_t, bool> unlocated; // BSSIDs shown on screen but not logged yet (no GPS fix)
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
    std::unordered_map<uint64_t, bool> uniq;   // BSSIDs this mode has heard
    uint32_t heard = 0;                        // every sighting, repeats included
    uint32_t sweeps = 0, sweepMsSum = 0;       // completed sweeps and their total duration
    uint32_t loggingMs = 0;                    // time spent scanning (wardrive started)
};
static ScanStats scanStats[SM_COUNT];

// "Home Wi-Fi" offer: when Wardrive hears the network saved in /loot/network.csv and files are waiting,
// the header offers U to jump to WD UPLOAD and start sending.
static bool homeHeard = false, homeChecked = false, homeOffer = false, jumpToUpload = false, upAutoStart = false;

// Battery, refreshed every 10 s from the fuel gauge. -1 = not read yet.
static int  battPct = -1;
static bool battCharging = false;
static uint32_t battReadMs = 0;
static bool battLow() { return battPct >= 0 && battPct <= 15 && !battCharging; }
static void batteryTick()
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
static bool mcNoteOn = true;

static void mcNoteSave()
{
    Preferences p;
    p.begin("wd", false);
    p.putUChar("mcnote", mcNoteOn ? 1 : 0);
    p.end();
    if (sdOk) settingsBackupNow();
}

static void scanModeLoad()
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
static String csvField(const String &s)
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
static String uiSafe(String s)
{
    s.replace("#", "?");
    return s;
}

static bool fixGood()
{
    return instance.gps.location.isValid() &&
           instance.gps.location.age() < MAX_FIX_AGE_MS &&
           instance.gps.hdop.isValid() && instance.gps.hdop.hdop() <= MAX_HDOP &&
           instance.gps.date.isValid() && instance.gps.date.year() >= 2024 &&
           instance.gps.time.isValid();
}

static void feedGps()
{
    while (SerialGPS.available()) {
        instance.gps.encode(SerialGPS.read());
    }
}

static bool gpsClockValid()
{
    return instance.gps.date.isValid() && instance.gps.time.isValid() && instance.gps.date.year() >= 2024;
}

// Opens a new CSV once the GPS clock is valid so the filename is unique.
static bool openCsv(File &f, char *path, size_t pathSize, const char *prefix, const char *header)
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

static void toast(const char *text)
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

// ---------- Wardrive app ----------

static void wardriveEnter()
{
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

    if (!scanning && !foxScanning && !rogueScanning && !chanScanning && !pmkScanning && !setWifiScanning && logging) {
        startWardriveScan();
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) {
        lastUi = millis();
        updateUi();
        updateMap();
    }
}

// ---------- BLE scanner app ----------

static bool bleOpenLog() { return openCsv(bleFile, blePath, sizeof(blePath), "ble", BLE_HEADER); }

static void bleCloseFiles()
{
    if (bleFile) { bleFile.flush(); bleFile.close(); bleFile = File(); }
    bleFileRows = 0;
}

// Logs one advertisement if its MAC is new or has gotten notably stronger; always updates the
// on-screen list and tracker alert so devices seen before a GPS fix still show up.
static void bleHandle(const BleEvent &ev)
{
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | ev.mac[k];

    if (ev.isTracker) {
        lastTrackerMs = millis();
        if (bleTrackerSeen.emplace(key, true).second) bleTrackers++;
    }

    String label = ev.name[0] ? uiSafe(String(ev.name))
                 : String(ev.mac[0], HEX) + ":" + String(ev.mac[1], HEX) + ":.." + String(ev.mac[5], HEX);
    bleRecent[3] = bleRecent[2]; bleRecent[2] = bleRecent[1]; bleRecent[1] = bleRecent[0];
    bleRecent[0] = String(ev.isTracker ? "#" HEX_MAG " TRK# " : "#" HEX_CYAN " BLE# ") + label +
                   "  " + String(ev.rssi) + " dB";

    auto it = bleSeen.find(key);
    bool known = it != bleSeen.end();
    if (known && ev.rssi < it->second + RELOG_RSSI_DELTA) return;   // already logged, not notably stronger
    bleSeen[key] = (int8_t)ev.rssi;

    if (!fixGood() || !bleOpenLog()) return;   // WiGLE rows need a position; skip logging without one
    char mfgr[8] = ",";
    if (ev.company) snprintf(mfgr, sizeof(mfgr), "%04X", ev.company);
    char row[320];
    snprintf(row, sizeof(row),
             "%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%04u-%02u-%02u %02u:%02u:%02u,,,%d,%.6f,%.6f,%.1f,%.1f,,%s,BLE",
             ev.mac[0], ev.mac[1], ev.mac[2], ev.mac[3], ev.mac[4], ev.mac[5],
             csvField(String(ev.name)).c_str(), ev.isTracker ? ev.trackerNote : "",
             instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
             instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second(),
             ev.rssi, instance.gps.location.lat(), instance.gps.location.lng(),
             instance.gps.altitude.isValid() ? instance.gps.altitude.meters() : 0.0,
             instance.gps.hdop.hdop() * ACCURACY_PER_HDOP, mfgr);
    bleFile.println(row);
    bleFile.flush();
    bleRows++;
    if (++bleFileRows >= MAX_ROWS_PER_FILE) bleCloseFiles();
}

static void bleUpdateUi()
{
    lv_label_set_text_fmt(bleHead, "#%s %s#", bleRunning ? HEX_CYAN : HEX_MAG, bleRunning ? "SCANNING" : "STOPPED");
    if (millis() < toastUntil) lv_label_set_text(bleHead, toastText);
    lv_label_set_text_fmt(bleInfo,
        "#" HEX_DIM " SEEN# %u   #" HEX_DIM " TRACKERS# %u\n"
        "#" HEX_DIM " ROWS# %u   #" HEX_DIM " SD# %s",
        (unsigned)bleSeen.size(), (unsigned)bleTrackers, (unsigned)bleRows, sdOk ? (bleFile ? "OK" : "WAIT") : "NONE");
    lv_label_set_text_fmt(bleRecentLabel, "%s\n%s\n%s\n%s",
        bleRecent[0].c_str(), bleRecent[1].c_str(), bleRecent[2].c_str(), bleRecent[3].c_str());

    bool near = millis() - lastTrackerMs < 15000;
    lv_label_set_text(bleAlert, near ? "TRACKER\nNEARBY" : "NO TRACKER\nNEARBY");
    lv_obj_set_style_text_color(bleAlert, lv_color_hex(near ? C_MAG : C_CYAN), 0);
    lv_label_set_text_fmt(bleAlertSub, "#" HEX_DIM " TOTAL FLAGGED# %u", (unsigned)bleTrackers);
}

static void bleBuildUi()
{
    bleScr = themeNewScreen();
    themeAddBgLeft(bleScr);

    bleHead = lv_label_create(bleScr);
    lv_label_set_recolor(bleHead, true);
    lv_obj_set_style_text_font(bleHead, &lv_font_montserrat_20, 0);
    lv_obj_set_width(bleHead, COL_W);
    lv_obj_align(bleHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(bleScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(bleScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    bleInfo = lv_label_create(bleScr);
    lv_label_set_recolor(bleInfo, true);
    lv_obj_set_style_text_font(bleInfo, &lv_font_montserrat_16, 0);
    lv_obj_set_width(bleInfo, COL_W);
    lv_obj_align(bleInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    bleRecentLabel = lv_label_create(bleScr);
    lv_label_set_recolor(bleRecentLabel, true);
    lv_obj_set_style_text_font(bleRecentLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(bleRecentLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(bleRecentLabel, COL_W);
    lv_obj_align(bleRecentLabel, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(bleScr);

    lv_obj_t *panel = lv_obj_create(bleScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    bleAlert = lv_label_create(panel);
    lv_obj_set_style_text_font(bleAlert, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_align(bleAlert, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(bleAlert, "NO TRACKER\nNEARBY");
    lv_obj_align(bleAlert, LV_ALIGN_CENTER, 0, -10);

    bleAlertSub = lv_label_create(panel);
    lv_label_set_recolor(bleAlertSub, true);
    lv_obj_set_style_text_font(bleAlertSub, &lv_font_montserrat_14, 0);
    lv_obj_align(bleAlertSub, LV_ALIGN_BOTTOM_MID, 0, -28);

    lv_obj_t *hint = lv_label_create(panel);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(hint, "AIRTAG / TILE / SMARTTAG HEURISTIC");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);
}

static void bleEnter()
{
    bleCloseFiles();
    bleSeen.clear();
    bleTrackerSeen.clear();
    bleRows = bleTrackers = 0;
    lastTrackerMs = 0;
    for (int k = 0; k < 4; k++) bleRecent[k] = "";
    lv_screen_load(bleScr);
    bleRunning = true;
    bleSetPaused(false);
    toast("#" HEX_GREEN " SCANNING#");
}

static void bleLeave()
{
    bleCloseFiles();
    bleRunning = false;
    bleSetPaused(true);
}

static bool bleBack() { return false; }   // one page: Backspace always returns to the menu

static void bleLoop(char c, int /*wheel*/, bool /*press*/)
{
    if (c == 'g' || c == 'G' || c == ' ') {
        if (!bleRunning) { bleRunning = true; bleSetPaused(false); toast("#" HEX_GREEN " SCANNING#"); }
    } else if (c == 's' || c == 'S') {
        if (bleRunning) { bleRunning = false; bleSetPaused(true); toast("#" HEX_MAG " STOPPED#"); }
    } else if (c == 'e' || c == 'E') {
        bleCloseFiles();
        toast("#" HEX_GREEN " FILE CLOSED#");
    }

    BleEvent ev;
    while (blePoll(ev)) bleHandle(ev);

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) {
        lastUi = millis();
        bleUpdateUi();
    }
}

// ---------- Fox Hunt app ----------
// Reads only signal strength from already-authorized passive scanning; it locates a device
// you choose from what's already nearby, it doesn't target anything by itself.

static lv_obj_t *foxScr, *foxHead, *foxHint;
static lv_obj_t *foxRowBox[FOX_ROWS], *foxRowBar[FOX_ROWS], *foxRowText[FOX_ROWS];
static lv_obj_t *foxSweep, *foxBlip, *foxDbmLabel, *foxTrendLabel, *foxAgeLabel, *foxRadarNote;
static lv_obj_t *foxHistBar[FOX_HIST];

// BLE devices frequently advertise with no name at all - when that happens, fall back to the
// Bluetooth SIG company ID from their manufacturer data (the same field ble.cpp already reads for
// the tracker heuristic) so the list shows a maker instead of a bare MAC address. Not exhaustive,
// just the common consumer brands; unrecognized IDs fall back to showing the ID itself in hex.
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

// Adds or refreshes a candidate. With the list full, the stalest entry is replaced.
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

static void foxHandleScanResult()
{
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

    // Blip distance from center encodes signal strength (closer = stronger); the angle is fixed
    // straight up, since there's no antenna array here to measure a real bearing.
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
    int emptySlots = FOX_HIST - foxHistCount;   // right-align: newest sample at the right edge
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

static void foxBuildUi()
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

    // Radar: 3 decorative rings + a center dot stay up always; the sweep spins continuously while
    // hunting (a "still searching" animation, not a real direction finder) and the blip's distance
    // from center tracks signal strength.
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
    meshSetPaused(false);
    bleSetPaused(false);
    foxUpdateUi();
}

static void foxLeave()
{
    meshSetPaused(true);
    bleSetPaused(true);
    if (foxScanning) { WiFi.scanDelete(); foxScanning = false; }
}

// Backspace: locked on a target -> back to the pick list -> (false) back to the menu.
static bool foxBack()
{
    if (!foxHunting) return false;
    foxHunting = false;
    foxTop = 0;
    foxUpdateUi();   // redraw now instead of waiting for the next periodic tick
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
        } else if (!scanning && !foxScanning && !rogueScanning && !chanScanning && !pmkScanning && !setWifiScanning) {
            WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
            foxScanning = true;
        }
    } else if (press || c == '\n' || c == '\r' || c == 'g' || c == 'G') {
        foxHunting = false;   // back to picking a target; the candidate list keeps what it has
        foxTop = 0;
    }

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

    if (foxHunting) {   // smooth sweep rotation every pass, independent of the throttled UI refresh below
        int32_t angle = (int32_t)((millis() % FOX_SWEEP_PERIOD_MS) * 3600 / FOX_SWEEP_PERIOD_MS);
        lv_obj_set_style_transform_rotation(foxSweep, angle, 0);
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) {   // faster than other apps: a meter needs to feel live
        lastUi = millis();
        foxUpdateUi();
    }
}

// ---------- Sub-GHz spectrum view app ----------
// Steps the SX1262 across a band, reading instantaneous channel RSSI at each stop (no demodulation,
// nothing transmitted). This is energy detection, not a spectrum analyzer or a decoder: a strong
// reading means something is loud at that frequency, not what it is or what it's saying.

struct SubghzBand { const char *name; float startMHz; float endMHz; };
static const SubghzBand SUBGHZ_BANDS[] = {
    {"US ISM 902-928 MHZ", 902.0f, 928.0f},
    {"ISM 433-435 MHZ",    433.05f, 434.79f},
    // The SX1262's full RadioLib-rated tuning range (150-960 MHz) - much coarser resolution than
    // the two bands above (same 34 bins spread across ~810 MHz instead of ~26 MHz), and this
    // board's antenna is matched for sub-GHz ISM, not this whole range, so absolute levels well
    // outside 902-928/433-435 read quieter than they really are. Still useful as a rough "which
    // chunk of spectrum has activity" overview before zooming into one of the narrow bands.
    {"WIDEBAND 150-960 MHZ", 150.0f, 960.0f},
};
static const int   SUBGHZ_BAND_COUNT = sizeof(SUBGHZ_BANDS) / sizeof(SUBGHZ_BANDS[0]);
static const int   SUBGHZ_BINS = 34;
static const float SUBGHZ_RSSI_FLOOR = -120.0f;
static const float SUBGHZ_RSSI_MAX   = -40.0f;
static const int   SUBGHZ_BAR_TOP = 26, SUBGHZ_BAR_BOTTOM = MAP_H - 46;   // bars grow up from here

static int   subghzBand = 0;
static float subghzBinVal[SUBGHZ_BINS];
static int   subghzBinIdx = 0;
static lv_obj_t *subghzScr, *subghzHead, *subghzInfo, *subghzHint;
static lv_obj_t *subghzPeakLabel, *subghzBandLabel;
// Waterfall: one colored rectangle per bin per time step. Row 0 is the newest sweep; each completed
// sweep shifts everything down. It's ONE widget that draws all the rectangles itself (custom draw
// callback) - 680 separate rectangle widgets froze the screen for ~9 seconds when it opened, because
// LVGL's per-widget work grows faster than linearly with the widget count. Raw-pixel image/canvas
// widgets never drew on this build, which is why it's rectangles at all.
static const int   WF_ROWS = 20, WF_ROW_PX = 7, WF_COL_PX = 6;
static lv_obj_t   *subghzGrid;
static uint32_t    subghzCellCol[WF_ROWS][SUBGHZ_BINS];

static void subghzInitRadio()
{
    radio.standby();
    radio.setBandwidth(250.0);
    radio.setSpreadingFactor(7);
    radio.setCodingRate(5);
    radio.setSyncWord(0x12);
    radio.setPreambleLength(8);
    radio.setTCXO(3.0);
    radio.setDio2AsRfSwitch();
}

static float subghzBinFreq(int bin)
{
    const SubghzBand &bd = SUBGHZ_BANDS[subghzBand];
    float step = (bd.endMHz - bd.startMHz) / SUBGHZ_BINS;
    return bd.startMHz + (bin + 0.5f) * step;
}

// Smooth quiet -> loud gradient through the theme palette.
static uint32_t subghzColor(float v)
{
    static const uint32_t STOPS[5] = {C_BG, C_CYAN, C_GREEN, 0xfcee0a /* HEX_YEL */, C_MAG};
    // Tighter window than the raw RSSI range: real noise floor sits around -100..-90 dBm, so
    // spreading the gradient over -108..-60 makes quiet-vs-busy actually visible.
    float pct = (v + 108.0f) / 48.0f;
    pct = pct < 0 ? 0 : (pct > 1 ? 1 : pct);
    float seg = pct * 4.0f;
    int i = (int)seg; if (i > 3) i = 3;
    float t = seg - i;
    uint32_t a = STOPS[i], b = STOPS[i + 1];
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    return ((uint32_t)(ar + (int)((br - ar) * t)) << 16) | ((uint32_t)(ag + (int)((bg - ag) * t)) << 8) |
           (uint32_t)(ab + (int)((bb - ab) * t));
}

// Draws every cell straight onto LVGL's layer - the one place the grid is actually painted.
static void subghzGridDraw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t box;
    lv_obj_get_coords(subghzGrid, &box);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_opa = LV_OPA_COVER;
    for (int r = 0; r < WF_ROWS; r++) {
        for (int c = 0; c < SUBGHZ_BINS; c++) {
            lv_area_t a;
            a.x1 = box.x1 + c * WF_COL_PX;
            a.y1 = box.y1 + r * WF_ROW_PX;
            a.x2 = a.x1 + WF_COL_PX - 1;
            a.y2 = a.y1 + WF_ROW_PX - 1;
            dsc.bg_color = lv_color_hex(subghzCellCol[r][c]);
            lv_draw_rect(layer, &dsc, &a);
        }
    }
}

static void subghzWfClear()
{
    for (int r = 0; r < WF_ROWS; r++)
        for (int c = 0; c < SUBGHZ_BINS; c++) subghzCellCol[r][c] = C_BG;
    if (subghzGrid) lv_obj_invalidate(subghzGrid);
}

// A full sweep just finished: age every row down one step, then the new sweep becomes row 0.
static void subghzWfPushRow()
{
    memmove(&subghzCellCol[1][0], &subghzCellCol[0][0], sizeof(uint32_t) * SUBGHZ_BINS * (WF_ROWS - 1));
    for (int c = 0; c < SUBGHZ_BINS; c++) subghzCellCol[0][c] = subghzColor(subghzBinVal[c]);
    lv_obj_invalidate(subghzGrid);
}

static void subghzResetSweep()
{
    for (int i = 0; i < SUBGHZ_BINS; i++) subghzBinVal[i] = SUBGHZ_RSSI_FLOOR;
    subghzBinIdx = 0;
    subghzWfClear();
}

// Several bins per loop() pass: each main-loop pass spends ~100 ms in LVGL rendering, so one bin per
// pass made a full sweep take most of ten seconds. A short blocking settle per bin is far cheaper.
static const int SUBGHZ_BINS_PER_PASS = 6;
static void subghzStep()
{
    for (int n = 0; n < SUBGHZ_BINS_PER_PASS; n++) {
        radio.standby();
        radio.setFrequency(subghzBinFreq(subghzBinIdx), true);   // skip per-hop image calibration
        radio.startReceive();
        delay(2);   // PLL/RX settle
        float r = radio.getRSSI(false);
        float &v = subghzBinVal[subghzBinIdx];
        v = (v <= SUBGHZ_RSSI_FLOOR) ? r : (v * 0.5f + r * 0.5f);   // smoothed, but snaps in on the first read
        subghzBinIdx = (subghzBinIdx + 1) % SUBGHZ_BINS;
        if (subghzBinIdx == 0) { subghzWfPushRow(); break; }
    }
}

// LVGL redraws a label (and everything under it) on every set_text, even for identical text, and a
// redraw of this screen costs ~300 ms because of the 680 grid cells. So: the static text is set only
// when the screen opens or the band changes, and the peak readout only when its text really changed.
static void subghzUpdateUi(bool force)
{
    if (force) {
        lv_label_set_text(subghzHead, "#" HEX_CYAN " SCANNING#");
        lv_label_set_text(subghzInfo,
            "#" HEX_DIM " MODE# ENERGY DETECT\n"
            "#" HEX_DIM " NOT DECODED, NOT A#\n"
            "#" HEX_DIM " TRANSMIT - LISTEN ONLY#");
        lv_label_set_text(subghzHint, "B   SWITCH BAND");
        lv_label_set_text_fmt(subghzBandLabel, "#" HEX_DIM " %s#", SUBGHZ_BANDS[subghzBand].name);
    }

    int peak = 0;
    for (int i = 1; i < SUBGHZ_BINS; i++) if (subghzBinVal[i] > subghzBinVal[peak]) peak = i;
    char text[64];
    snprintf(text, sizeof(text), "#" HEX_GREEN " PEAK# %.2f MHZ   %.0f DBM", subghzBinFreq(peak), subghzBinVal[peak]);
    static char last[64];
    if (force || strcmp(text, last) != 0) {
        strcpy(last, text);
        lv_label_set_text(subghzPeakLabel, text);
    }
}

static void subghzBuildUi()
{
    subghzScr = themeNewScreen();
    themeAddBgLeft(subghzScr);

    subghzHead = lv_label_create(subghzScr);
    lv_label_set_recolor(subghzHead, true);
    lv_obj_set_style_text_font(subghzHead, &lv_font_montserrat_20, 0);
    lv_obj_align(subghzHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(subghzScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(subghzScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    subghzInfo = lv_label_create(subghzScr);
    lv_label_set_recolor(subghzInfo, true);
    lv_obj_set_style_text_font(subghzInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(subghzInfo, COL_W);
    lv_obj_align(subghzInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    subghzHint = lv_label_create(subghzScr);
    lv_obj_set_style_text_font(subghzHint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(subghzHint, lv_color_hex(C_DIM), 0);
    lv_obj_align(subghzHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(subghzScr);

    lv_obj_t *panel = lv_obj_create(subghzScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    subghzBandLabel = lv_label_create(panel);
    lv_label_set_recolor(subghzBandLabel, true);
    lv_obj_set_style_text_font(subghzBandLabel, &lv_font_montserrat_12, 0);
    lv_obj_align(subghzBandLabel, LV_ALIGN_TOP_MID, 0, 6);

    subghzGrid = lv_obj_create(panel);
    lv_obj_remove_style_all(subghzGrid);
    lv_obj_set_size(subghzGrid, SUBGHZ_BINS * WF_COL_PX, WF_ROWS * WF_ROW_PX);
    lv_obj_set_pos(subghzGrid, 10, SUBGHZ_BAR_TOP);
    lv_obj_remove_flag(subghzGrid, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(subghzGrid, subghzGridDraw, LV_EVENT_DRAW_MAIN, nullptr);
    subghzWfClear();

    subghzPeakLabel = lv_label_create(panel);
    lv_label_set_recolor(subghzPeakLabel, true);
    lv_obj_set_style_text_font(subghzPeakLabel, &lv_font_montserrat_14, 0);
    lv_obj_align(subghzPeakLabel, LV_ALIGN_BOTTOM_MID, 0, -22);
}

static void subghzEnter()
{
    subghzInitRadio();
    subghzResetSweep();
    lv_screen_load(subghzScr);
    subghzUpdateUi(true);
}

static void subghzLeave()
{
    radio.standby();
}

static bool subghzBack() { return false; }   // one page

static void subghzLoop(char c, int /*wheel*/, bool /*press*/)
{
    if (c == 'b' || c == 'B') {
        subghzBand = (subghzBand + 1) % SUBGHZ_BAND_COUNT;
        subghzResetSweep();
        subghzUpdateUi(true);
    }
    subghzStep();

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 250) {
        lastUi = millis();
        subghzUpdateUi(false);
    }
}

// ---------- Wi-Fi channel analyzer app ----------
// Own active scan, rebuilding a fresh per-channel picture each pass (not a running total).

static lv_obj_t *chanScr, *chanHead, *chanInfo, *chanDetail, *chanHint;
static lv_obj_t *chanBar[CHAN_MAX + 1], *chanLabel1, *chanLabel6, *chanLabel11;
static const int CHAN_BAR_TOP = 26, CHAN_BAR_BOTTOM = MAP_H - 56;

static void chanHandleScanResult()
{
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

static void chanBuildUi()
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
    // Only the 3 non-overlapping channels get a number under the axis; the rest would be too cramped.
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
    if (!scanning && !foxScanning && !rogueScanning && !chanScanning && !pmkScanning && !setWifiScanning) {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
        chanScanning = true;
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 400) {
        lastUi = millis();
        chanUpdateUi();
    }
}

// ---------- NFC tag inspector app ----------
// Read-only: reports UID and a type guess from the SAK byte (ISO14443-A only, for now). Never writes
// to a tag, never touches sector data/keys.

struct SakEntry { uint8_t sak; const char *name; };
static const SakEntry NFC_SAK_TABLE[] = {
    {0x08, "MIFARE Classic 1K"},
    {0x18, "MIFARE Classic 4K"},
    {0x09, "MIFARE Mini"},
    {0x00, "MIFARE Ultralight / NTAG"},
    {0x20, "ISO14443-4 (Type 4 / DESFire-class)"},
    {0x28, "MIFARE Classic 1K (emulated)"},
    {0x38, "MIFARE Classic 4K (emulated)"},
};

enum NfcPhase { NFC_WAITING, NFC_SHOWING };
static const uint32_t NFC_SHOW_MS = 2500;   // how long a read stays on screen before listening again

static bool     nfcHwOk = false;
static NfcPhase nfcPhase = NFC_WAITING;
static uint32_t nfcShowSinceMs = 0;
static uint32_t nfcReadCount = 0;
static char     nfcUidHex[24];
static char     nfcTypeName[48];
static uint8_t  nfcSak = 0;
static uint16_t nfcAtqa = 0;
static rfalNfcDiscoverParam nfcDiscParam;
static lv_obj_t *nfcScr, *nfcHead, *nfcInfo, *nfcHint;
static lv_obj_t *nfcUidLabel, *nfcTypeLabel, *nfcNote;

static const char *nfcSakName(uint8_t sak)
{
    for (auto &e : NFC_SAK_TABLE) if (e.sak == sak) return e.name;
    return nullptr;
}

static void nfcStartDiscovery()
{
    memset(&nfcDiscParam, 0, sizeof(nfcDiscParam));
    nfcDiscParam.compMode = RFAL_COMPLIANCE_MODE_NFC;
    nfcDiscParam.techs2Find = RFAL_NFC_LISTEN_TECH_A;
    nfcDiscParam.totalDuration = 1000;
    nfcDiscParam.devLimit = 1;
    NFCReader.rfalNfcDiscover(&nfcDiscParam);
}

static void nfcUpdateUi()
{
    lv_label_set_text(nfcHead, nfcHwOk ? "#" HEX_CYAN " READER ON#" : "#" HEX_MAG " NO NFC HW#");
    lv_label_set_text_fmt(nfcInfo, "#" HEX_DIM " READS# %u\n#" HEX_DIM " MODE# ISO14443-A ONLY", (unsigned)nfcReadCount);

    if (!nfcHwOk) {
        lv_label_set_text(nfcUidLabel, "--");
        lv_label_set_text(nfcTypeLabel, "NFC reader did not start");
        lv_label_set_text(nfcNote, "");
        return;
    }
    if (nfcPhase == NFC_WAITING) {
        lv_label_set_text(nfcUidLabel, "--");
        lv_label_set_text(nfcTypeLabel, "#" HEX_DIM " HOLD A TAG TO THE BACK#");
        lv_label_set_text(nfcNote, "");
        return;
    }
    lv_label_set_text_fmt(nfcUidLabel, "#" HEX_GREEN " %s#", nfcUidHex);
    lv_label_set_text_fmt(nfcTypeLabel, "#" HEX_CYAN " %s#", nfcTypeName);
    lv_label_set_text_fmt(nfcNote,
        "ATQA %04X   SAK %02X\n\n"
        "#" HEX_DIM " Type is a guess from the SAK byte,#\n"
        "#" HEX_DIM " not a certainty. UID only - no#\n"
        "#" HEX_DIM " sector data or keys were read.#",
        nfcAtqa, nfcSak);
}

static void nfcBuildUi()
{
    nfcScr = themeNewScreen();
    themeAddBgLeft(nfcScr);

    nfcHead = lv_label_create(nfcScr);
    lv_label_set_recolor(nfcHead, true);
    lv_obj_set_style_text_font(nfcHead, &lv_font_montserrat_20, 0);
    lv_obj_align(nfcHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(nfcScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(nfcScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    nfcInfo = lv_label_create(nfcScr);
    lv_label_set_recolor(nfcInfo, true);
    lv_obj_set_style_text_font(nfcInfo, &lv_font_montserrat_16, 0);
    lv_obj_set_width(nfcInfo, COL_W);
    lv_obj_align(nfcInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    nfcHint = lv_label_create(nfcScr);
    lv_obj_set_style_text_font(nfcHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(nfcHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(nfcHint, "READ-ONLY   NEVER WRITES");
    lv_obj_align(nfcHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(nfcScr);

    lv_obj_t *panel = lv_obj_create(nfcScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    nfcUidLabel = lv_label_create(panel);
    lv_label_set_recolor(nfcUidLabel, true);
    lv_obj_set_style_text_font(nfcUidLabel, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(nfcUidLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(nfcUidLabel, MAP_W - 20);
    lv_obj_align(nfcUidLabel, LV_ALIGN_TOP_LEFT, 0, 10);

    nfcTypeLabel = lv_label_create(panel);
    lv_label_set_recolor(nfcTypeLabel, true);
    lv_obj_set_style_text_font(nfcTypeLabel, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(nfcTypeLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(nfcTypeLabel, MAP_W - 20);
    lv_obj_align(nfcTypeLabel, LV_ALIGN_TOP_LEFT, 0, 50);

    nfcNote = lv_label_create(panel);
    lv_label_set_recolor(nfcNote, true);
    lv_obj_set_style_text_font(nfcNote, &lv_font_montserrat_12, 0);
    lv_label_set_long_mode(nfcNote, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(nfcNote, MAP_W - 20);
    lv_obj_align(nfcNote, LV_ALIGN_BOTTOM_LEFT, 0, 0);
}

static void nfcEnter()
{
    nfcPhase = NFC_WAITING;
    nfcReadCount = 0;
    instance.powerControl(POWER_NFC, true);
    nfcHwOk = (NFCReader.rfalNfcInitialize() == ST_ERR_NONE);
    if (nfcHwOk) nfcStartDiscovery();
    lv_screen_load(nfcScr);
    nfcUpdateUi();
}

static void nfcLeave()
{
    if (nfcHwOk) NFCReader.rfalNfcDeactivate(false);
    instance.powerControl(POWER_NFC, false);
}

static bool nfcBack() { return false; }

static void nfcLoop(char /*c*/, int /*wheel*/, bool /*press*/)
{
    if (nfcHwOk) {
        NFCReader.rfalNfcWorker();

        if (nfcPhase == NFC_WAITING) {
            rfalNfcState st = NFCReader.rfalNfcGetState();
            if (rfalNfcIsDevActivated(st)) {
                rfalNfcDevice *dev = nullptr;
                if (NFCReader.rfalNfcGetActiveDevice(&dev) == ST_ERR_NONE && dev &&
                    dev->type == RFAL_NFC_POLL_TYPE_NFCA) {
                    char *p = nfcUidHex;
                    for (int i = 0; i < dev->nfcidLen && i < 10; i++) {
                        p += sprintf(p, "%02X%s", dev->nfcid[i], i + 1 < dev->nfcidLen ? ":" : "");
                    }
                    nfcSak = dev->dev.nfca.selRes.sak;
                    nfcAtqa = ((uint16_t)dev->dev.nfca.sensRes.platformInfo << 8) | dev->dev.nfca.sensRes.anticollisionInfo;
                    const char *n = nfcSakName(nfcSak);
                    snprintf(nfcTypeName, sizeof(nfcTypeName), "%s", n ? n : "NFC-A (unrecognized SAK)");
                    nfcReadCount++;
                    nfcPhase = NFC_SHOWING;
                    nfcShowSinceMs = millis();
                }
            }
        } else if (millis() - nfcShowSinceMs > NFC_SHOW_MS) {
            NFCReader.rfalNfcDeactivate(false);
            nfcStartDiscovery();
            nfcPhase = NFC_WAITING;
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) {
        lastUi = millis();
        nfcUpdateUi();
    }
}

// ---------- Network recon app ----------
// Only for a network you're authorized to test: this one associates and sends traffic, unlike
// every other app here. Credentials come from /loot/network.csv ("SSID,PASSWORD", one line,
// no header) so nothing is typed or stored in the firmware itself.

static lv_obj_t *netScr, *netHead, *netInfo, *netHint;
static lv_obj_t *netRowBox[NET_ROWS], *netRowBar[NET_ROWS], *netRowText[NET_ROWS];
static lv_obj_t *netDetail;

static void netSanitize(char *s, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c > 0x7E || c == '#') s[i] = '.';
    }
}

static void netLoadCreds()
{
    netCredsOk = false;
    netSsid[0] = netPass[0] = 0;
    if (!sdOk) return;
    File f = SD.open("/loot/network.csv", FILE_READ);
    if (!f) return;
    String line = f.readStringUntil('\n');
    f.close();
    line.trim();
    int comma = line.indexOf(',');
    if (comma < 1) return;
    strncpy(netSsid, line.substring(0, comma).c_str(), sizeof(netSsid) - 1);
    strncpy(netPass, line.substring(comma + 1).c_str(), sizeof(netPass) - 1);
    netCredsOk = netSsid[0] != 0;
}

static void netPingSuccessCb(esp_ping_handle_t, void *) { netPingAlive = true; }
static void netPingTimeoutCb(esp_ping_handle_t, void *) {}
static void netPingEndCb(esp_ping_handle_t, void *) { netPingDone = true; }

static void netPingHost(int lastOctet)
{
    IPAddress local = WiFi.localIP();
    ip_addr_t target;
    IP4_ADDR(&target.u_addr.ip4, local[0], local[1], local[2], lastOctet);
    target.type = IPADDR_TYPE_V4;

    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.target_addr = target;
    cfg.count = 1;
    cfg.timeout_ms = 250;
    cfg.interval_ms = 250;
    esp_ping_callbacks_t cbs = {nullptr, netPingSuccessCb, netPingTimeoutCb, netPingEndCb};
    netPingAlive = false;
    netPingDone = false;
    if (esp_ping_new_session(&cfg, &cbs, &netPingHdl) != ESP_OK) netPingDone = true;   // fail open: don't stall the sweep
    else esp_ping_start(netPingHdl);
}

static void netPortStep()
{
    if (netPortIdx >= NET_PORT_COUNT) { netPhase = NET_READY; return; }
    IPAddress local = WiFi.localIP();
    IPAddress target(local[0], local[1], local[2], netAliveList[netPortScanHost]);
    uint16_t port = NET_PORTS[netPortIdx++];

    WiFiClient c;
    if (c.connect(target, port, 150)) {
        char banner[40] = {0};
        uint32_t t0 = millis();
        int n = 0;
        while (millis() - t0 < 120 && c.connected() && n == 0) {
            if (c.available()) n = c.readBytes(banner, sizeof(banner) - 1);
            else delay(5);
        }
        netSanitize(banner, n);
        char line[64];
        if (n > 0) snprintf(line, sizeof(line), "%u open  %.40s\n", port, banner);
        else snprintf(line, sizeof(line), "%u open\n", port);
        size_t used = strlen(netPortResult);
        if (used + strlen(line) < sizeof(netPortResult)) strcat(netPortResult, line);
        c.stop();
    }
}

static void netUpdateUi()
{
    const char *stateName = netPhase == NET_IDLE ? "IDLE" : netPhase == NET_CONNECTING ? "CONNECTING" :
                             netPhase == NET_SWEEPING ? "SWEEPING" : netPhase == NET_PORTSCAN ? "PORT SCAN" : "READY";
    uint32_t stateCol = netPhase == NET_READY || netPhase == NET_PORTSCAN ? C_GREEN : C_CYAN;
    lv_label_set_text_fmt(netHead, "#%06X %s#", stateCol, stateName);

    if (!netCredsOk) {
        lv_label_set_text(netInfo, "#" HEX_MAG " NO CREDENTIALS#");
        lv_label_set_text(netDetail,
            "Create /loot/network.csv\non the SD card:\n\nSSID,PASSWORD\n\n"
            "One line, no header. Only\nuse a network you own or\nare authorized to test.");
        for (int r = 0; r < NET_ROWS; r++) lv_label_set_text(netRowText[r], "");
        return;
    }

    if (netPhase == NET_SWEEPING) {
        lv_label_set_text_fmt(netInfo, "#" HEX_DIM " SSID# %s\n#" HEX_DIM " ALIVE# %d   #" HEX_DIM " PROGRESS# %d/254",
                               netSsid, netAliveCount, netSweepIdx);
    } else {
        lv_label_set_text_fmt(netInfo, "#" HEX_DIM " SSID# %s\n#" HEX_DIM " ALIVE HOSTS# %d", netSsid, netAliveCount);
    }

    for (int r = 0; r < NET_ROWS; r++) {
        int idx = netTop + r;
        bool used = idx < netAliveCount;
        if (used) {
            IPAddress local = WiFi.localIP();
            lv_label_set_text_fmt(netRowText[r], "%d.%d.%d.%d", local[0], local[1], local[2], netAliveList[idx]);
            lv_obj_set_style_border_opa(netRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(netRowText[r], (netAliveCount == 0 && r == 0) ? "NO HOSTS YET" : "");
            lv_obj_set_style_border_opa(netRowBox[r], (netAliveCount == 0 && r == 0) ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == netSel;
        lv_obj_set_style_bg_opa(netRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(netRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }

    if (netAliveCount == 0) {
        lv_label_set_text(netDetail, netPhase == NET_SWEEPING ? "Pinging the local /24..." : "G starts the scan.");
    } else if (netPhase == NET_PORTSCAN && netPortScanHost == netSel) {
        lv_label_set_text_fmt(netDetail, "#" HEX_CYAN " SCANNING...# %d/%d\n%s", netPortIdx, NET_PORT_COUNT,
                               netPortResult[0] ? netPortResult : "(nothing open yet)");
    } else {
        IPAddress local = WiFi.localIP();
        lv_label_set_text_fmt(netDetail, "#" HEX_CYAN " %d.%d.%d.%d#\n\n#" HEX_DIM " PRESS TO PORT SCAN#\n\n%s",
                               local[0], local[1], local[2], netAliveList[netSel],
                               netPortScanHost == netSel ? (netPortResult[0] ? netPortResult : "No open ports found") : "");
    }
}

static void netBuildUi()
{
    netScr = themeNewScreen();
    themeAddBgLeft(netScr);

    netHead = lv_label_create(netScr);
    lv_label_set_recolor(netHead, true);
    lv_obj_set_style_text_font(netHead, &lv_font_montserrat_20, 0);
    lv_obj_align(netHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(netScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(netScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    netInfo = lv_label_create(netScr);
    lv_label_set_recolor(netInfo, true);
    lv_obj_set_style_text_font(netInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(netInfo, COL_W);
    lv_obj_align(netInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(netScr, 5, 76, COL_W - 8, 30, 26, NET_ROWS, netRowBox, netRowBar, netRowText);

    netHint = lv_label_create(netScr);
    lv_obj_set_style_text_font(netHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(netHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(netHint, "G START   S STOP   WHEEL/PRESS");
    lv_obj_align(netHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(netScr);

    lv_obj_t *panel = lv_obj_create(netScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    netDetail = lv_label_create(panel);
    lv_label_set_recolor(netDetail, true);
    lv_obj_set_style_text_font(netDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(netDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(netDetail, MAP_W - 20);
}

static void netEnter()
{
    netLoadCreds();
    netPhase = NET_IDLE;
    netAliveCount = 0;
    netSel = netTop = 0;
    netSweepIdx = 1;
    netPortIdx = 0;
    netPortScanHost = -1;
    netPortResult[0] = 0;
    lv_screen_load(netScr);
    netUpdateUi();
}

static void netLeave()
{
    if (netPingHdl) { esp_ping_delete_session(netPingHdl); netPingHdl = nullptr; }
    WiFi.disconnect(true);
    netPhase = NET_IDLE;
}

static bool netBack() { return false; }

static void netLoop(char c, int wheel, bool press)
{
    if (!netCredsOk) { netUpdateUi(); return; }

    if (c == 'g' || c == 'G') {
        if (netPhase == NET_IDLE) {
            WiFi.disconnect();
            WiFi.begin(netSsid, netPass[0] ? netPass : nullptr);
            netPhase = NET_CONNECTING;
            netPhaseSinceMs = millis();
        }
    } else if (c == 's' || c == 'S') {
        if (netPingHdl) { esp_ping_delete_session(netPingHdl); netPingHdl = nullptr; }
        WiFi.disconnect(true);
        netPhase = NET_IDLE;
        netAliveCount = 0;
        netSweepIdx = 1;
        netPortScanHost = -1;
    }

    if (netPhase == NET_CONNECTING) {
        if (WiFi.status() == WL_CONNECTED) {
            netPhase = NET_SWEEPING;
            netSweepIdx = 1;
            netAliveCount = 0;
        } else if (millis() - netPhaseSinceMs > 15000) {
            netPhase = NET_IDLE;   // gave up; stays disconnected
        }
    } else if (netPhase == NET_SWEEPING) {
        if (!netPingHdl) {
            netPingHost(netSweepIdx);
        } else if (netPingDone) {
            esp_ping_delete_session(netPingHdl);
            netPingHdl = nullptr;
            if (netPingAlive && netAliveCount < NET_MAX_HOSTS) netAliveList[netAliveCount++] = netSweepIdx;
            netSweepIdx++;
            if (netSweepIdx > 254) netPhase = NET_READY;
        }
    } else if (netPhase == NET_READY || netPhase == NET_PORTSCAN) {
        if (wheel && netAliveCount > 0) {
            netSel = ((netSel + wheel) % netAliveCount + netAliveCount) % netAliveCount;
            if (netSel < netTop) netTop = netSel;
            if (netSel >= netTop + NET_ROWS) netTop = netSel - NET_ROWS + 1;
        }
        if ((press || c == '\n' || c == '\r') && netAliveCount > 0 && netPhase == NET_READY) {
            netPortScanHost = netSel;
            netPortIdx = 0;
            netPortResult[0] = 0;
            netPhase = NET_PORTSCAN;
        } else if (netPhase == NET_PORTSCAN) {
            netPortStep();
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 250) {
        lastUi = millis();
        netUpdateUi();
    }
}

// ---------- PMKID / handshake capture app ----------

static lv_obj_t *pmkScr, *pmkHead, *pmkInfo, *pmkHint;
static lv_obj_t *pmkRowBox[PMK_ROWS], *pmkRowBar[PMK_ROWS], *pmkRowText[PMK_ROWS];
static lv_obj_t *pmkRecentLabel, *pmkNote;

static void pcapWriteU32LE(File &f, uint32_t v) { uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)}; f.write(b, 4); }
static void pcapWriteU16LE(File &f, uint16_t v) { uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)}; f.write(b, 2); }

static void pcapWriteGlobalHeader(File &f)
{
    pcapWriteU32LE(f, 0xa1b2c3d4);   // magic (native byte order)
    pcapWriteU16LE(f, 2);            // version major
    pcapWriteU16LE(f, 4);            // version minor
    pcapWriteU32LE(f, 0);            // thiszone
    pcapWriteU32LE(f, 0);            // sigfigs
    pcapWriteU32LE(f, 65535);        // snaplen
    pcapWriteU32LE(f, 127);          // linktype: LINKTYPE_IEEE802_11_RADIOTAP
}

// Minimal 8-byte radiotap header (no optional fields) ahead of each raw 802.11 frame; timestamps
// are monotonic (millis), not wall-clock - immaterial to hcxpcapngtool/hashcat, which only care
// about frame contents.
static void pcapWriteFrame(File &f, const uint8_t *raw, uint8_t len)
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

static void pmkHandleScanResult()
{
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    pmkScanning = false;
    pmkCandCount = 0;
    for (int i = 0; i < n && pmkCandCount < PMK_MAX; i++) {
        memcpy(pmkCands[pmkCandCount].bssid, WiFi.BSSID(i), 6);
        String ssid = WiFi.SSID(i);
        strncpy(pmkCands[pmkCandCount].ssid, uiSafe(ssid.length() ? ssid : String("<hidden>")).c_str(), 32);
        pmkCands[pmkCandCount].channel = WiFi.channel(i);
        pmkCands[pmkCandCount].rssi = WiFi.RSSI(i);
        pmkCandCount++;
    }
    WiFi.scanDelete();
}

static void pmkStartTarget(int idx)
{
    pmkTarget = pmkCands[idx];
    if (gpsClockValid()) {
        SD.mkdir("/loot/handshakes");
        snprintf(pmkPath, sizeof(pmkPath), "/loot/handshakes/pmkid-%04u%02u%02u-%02u%02u%02u.pcap",
                 instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
                 instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second());
    } else {
        SD.mkdir("/loot/handshakes");
        snprintf(pmkPath, sizeof(pmkPath), "/loot/handshakes/pmkid-%lu.pcap", (unsigned long)millis());
    }
    pmkFile = sdOk ? SD.open(pmkPath, FILE_WRITE) : File();
    if (pmkFile) pcapWriteGlobalHeader(pmkFile);

    pmkStartCapture(pmkTarget.bssid, pmkTarget.channel);
    pmkSendAuth(pmkTarget.bssid, pmkTarget.channel);
    pmkSendAssoc(pmkTarget.bssid, pmkTarget.channel, pmkTarget.ssid);
    pmkEapolCount = pmkBeaconCount = 0;
    pmkRetries = 1;
    pmkStartMs = pmkLastRetryMs = millis();
    for (int k = 0; k < 4; k++) pmkRecent[k] = "";
    pmkCapturing = true;
}

static void pmkStopTarget()
{
    pmkStopCapture();
    if (pmkFile) { pmkFile.flush(); pmkFile.close(); pmkFile = File(); }
    pmkCapturing = false;
}

static void pmkUpdateUi()
{
    if (!pmkCapturing) {
        lv_label_set_text(pmkHead, "#" HEX_CYAN " SELECT TARGET#");
        lv_label_set_text(pmkInfo, pmkCandCount ? "#" HEX_DIM " PRESS TO CAPTURE#" : "#" HEX_DIM " SCANNING FOR APS#");
        for (int r = 0; r < PMK_ROWS; r++) {
            int idx = pmkTop + r;
            bool used = idx < pmkCandCount;
            if (used) {
                lv_label_set_text_fmt(pmkRowText[r], "%s  CH%d", pmkCands[idx].ssid, pmkCands[idx].channel);
                lv_obj_set_style_border_opa(pmkRowBox[r], LV_OPA_TRANSP, 0);
            } else {
                lv_label_set_text(pmkRowText[r], "");
                lv_obj_set_style_border_opa(pmkRowBox[r], LV_OPA_TRANSP, 0);
            }
            bool sel = used && idx == pmkSel;
            lv_obj_set_style_bg_opa(pmkRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(pmkRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        lv_obj_clear_flag(pmkNote, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(pmkRecentLabel, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_label_set_text_fmt(pmkHead, "#%s CAPTURING#", HEX_GREEN);
    lv_label_set_text_fmt(pmkInfo,
        "#" HEX_DIM " TARGET# %s\n"
        "#" HEX_DIM " BEACONS# %u   #" HEX_DIM " EAPOL# %u\n"
        "#" HEX_DIM " RETRIES# %u/%d   #" HEX_DIM " FILE# %s",
        pmkTarget.ssid, (unsigned)pmkBeaconCount, (unsigned)pmkEapolCount,
        (unsigned)pmkRetries, PMK_MAX_RETRIES, pmkFile ? "OK" : "NONE");
    // The pick list is only relevant while selecting a target; blank it so nothing stale from
    // before capture started is left showing on the left side.
    for (int r = 0; r < PMK_ROWS; r++) {
        lv_label_set_text(pmkRowText[r], "");
        lv_obj_set_style_bg_opa(pmkRowBox[r], LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(pmkRowBar[r], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_opa(pmkRowBox[r], LV_OPA_TRANSP, 0);
    }
    lv_obj_add_flag(pmkNote, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(pmkRecentLabel, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text_fmt(pmkRecentLabel, "%s\n%s\n%s\n%s",
        pmkRecent[0].c_str(), pmkRecent[1].c_str(), pmkRecent[2].c_str(), pmkRecent[3].c_str());
}

static void pmkBuildUi()
{
    pmkScr = themeNewScreen();
    themeAddBgLeft(pmkScr);

    pmkHead = lv_label_create(pmkScr);
    lv_label_set_recolor(pmkHead, true);
    lv_obj_set_style_text_font(pmkHead, &lv_font_montserrat_20, 0);
    lv_obj_align(pmkHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(pmkScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(pmkScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    pmkInfo = lv_label_create(pmkScr);
    lv_label_set_recolor(pmkInfo, true);
    lv_obj_set_style_text_font(pmkInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(pmkInfo, COL_W);
    lv_obj_align(pmkInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(pmkScr, 5, 76, COL_W - 8, 30, 26, PMK_ROWS, pmkRowBox, pmkRowBar, pmkRowText);

    pmkHint = lv_label_create(pmkScr);
    lv_obj_set_style_text_font(pmkHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(pmkHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(pmkHint, "WHEEL SELECT  PRESS CAPTURE  S STOP");
    lv_obj_align(pmkHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(pmkScr);

    lv_obj_t *panel = lv_obj_create(pmkScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    pmkNote = lv_label_create(panel);
    lv_obj_set_style_text_font(pmkNote, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(pmkNote, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(pmkNote, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(pmkNote, MAP_W - 20);
    lv_label_set_text(pmkNote,
        "Captures to .pcap on the SD card.\nNothing is parsed or cracked here -\n"
        "take the file to a PC with\nhcxpcapngtool + hashcat.\n\n"
        "Only use this against a network\nyou own or are authorized to test.");
    lv_obj_align(pmkNote, LV_ALIGN_TOP_LEFT, 0, 0);

    // Live capture log: shown here (right panel) instead of the left column, so it never covers
    // the target/stats text on the left while a capture is running.
    pmkRecentLabel = lv_label_create(panel);
    lv_label_set_recolor(pmkRecentLabel, true);
    lv_obj_set_style_text_font(pmkRecentLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(pmkRecentLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(pmkRecentLabel, MAP_W - 20);
    lv_obj_align(pmkRecentLabel, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_add_flag(pmkRecentLabel, LV_OBJ_FLAG_HIDDEN);
}

static void pmkEnter()
{
    pmkCapturing = false;
    pmkCandCount = 0;
    pmkSel = pmkTop = 0;
    lv_screen_load(pmkScr);
    pmkUpdateUi();
}

static void pmkLeave()
{
    if (pmkCapturing) pmkStopTarget();
    if (pmkScanning) { WiFi.scanDelete(); pmkScanning = false; }
}

// Backspace: capturing -> stop and back to the pick list -> (false) back to the menu.
static bool pmkBack()
{
    if (!pmkCapturing) return false;
    pmkStopTarget();
    pmkUpdateUi();
    return true;
}

static void pmkLoop(char c, int wheel, bool press)
{
    if (!pmkCapturing) {
        if (wheel && pmkCandCount > 0) {
            pmkSel = ((pmkSel + wheel) % pmkCandCount + pmkCandCount) % pmkCandCount;
            if (pmkSel < pmkTop) pmkTop = pmkSel;
            if (pmkSel >= pmkTop + PMK_ROWS) pmkTop = pmkSel - PMK_ROWS + 1;
        }
        if ((press || c == '\n' || c == '\r') && pmkCandCount > 0) {
            pmkStartTarget(pmkSel);
        } else if (!scanning && !foxScanning && !rogueScanning && !chanScanning && !pmkScanning && !setWifiScanning) {
            WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
            pmkScanning = true;
        }
    } else {
        if (c == 's' || c == 'S') {
            pmkStopTarget();
        } else {
            PmkCapEvent ev;
            while (pmkPoll(ev)) {
                if (ev.isBeacon) pmkBeaconCount++; else pmkEapolCount++;
                if (pmkFile) pcapWriteFrame(pmkFile, ev.raw, ev.len);
                for (int k = 3; k > 0; k--) pmkRecent[k] = pmkRecent[k - 1];
                pmkRecent[0] = String(ev.isBeacon ? "#" HEX_DIM " BCN# " : "#" HEX_GREEN " EAPOL# ") +
                               String((int)ev.rssi) + " dB";
            }
            if (pmkFile) pmkFile.flush();
            if (pmkRetries < PMK_MAX_RETRIES && millis() - pmkLastRetryMs > PMK_RETRY_MS) {
                pmkSendAuth(pmkTarget.bssid, pmkTarget.channel);
                pmkSendAssoc(pmkTarget.bssid, pmkTarget.channel, pmkTarget.ssid);
                pmkRetries++;
                pmkLastRetryMs = millis();
            }
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) {
        lastUi = millis();
        pmkUpdateUi();
    }
}

// ---------- Rogue AP / Evil-Twin detector app ----------
// Passive only: reads normal beacon scan results, never associates or transmits anything extra.

static lv_obj_t *rogueScr, *rogueHead, *rogueInfo, *rogueHint;
static lv_obj_t *rogueRowBox[ROGUE_ROWS], *rogueRowBar[ROGUE_ROWS], *rogueRowText[ROGUE_ROWS];
static lv_obj_t *rogueDetail;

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
    return AB_WPA;   // every WPA/WPA2/WPA3/enterprise flavor bucketed together: those differing
                      // across an AP's own bands is normal and not itself a red flag
}

// Optional opt-in file: one "SSID,AA:BB:CC:DD:EE:FF" per line, no header. An SSID with no entries
// here is simply never checked for impersonation; only the same-SSID/mismatched-security heuristic
// runs by default.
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

static void rogueHandleScanResult()
{
    int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    rogueScanning = false;
    rogueApsThisScan = n > 0 ? n : 0;

    for (int i = 0; i < n; i++) {
        String ssidS = WiFi.SSID(i);
        if (!ssidS.length()) continue;   // hidden/blank SSIDs can't be usefully grouped or trust-checked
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

static void rogueBuildUi()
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

static bool rogueBack() { return false; }   // one page

static void rogueLoop(char /*c*/, int wheel, bool /*press*/)
{
    if (wheel && rogueCount > 0) {
        rogueSel = ((rogueSel + wheel) % rogueCount + rogueCount) % rogueCount;
        if (rogueSel < rogueTop) rogueTop = rogueSel;
        if (rogueSel >= rogueTop + ROGUE_ROWS) rogueTop = rogueSel - ROGUE_ROWS + 1;
    }
    if (!scanning && !foxScanning && !rogueScanning && !chanScanning && !pmkScanning && !setWifiScanning) {
        WiFi.scanNetworks(true, true, true, PASSIVE_MS_PER_CH);
        rogueScanning = true;
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) {
        lastUi = millis();
        rogueUpdateUi();
    }
}

// ---------- Settings app ----------

static lv_obj_t *setScr, *setHead, *setHint;
static const int SET_ROWS = 5;     // rows on screen
static const int SET_TOTAL = 8;    // rows in the list; the window scrolls when you go past the fifth
static int       setTop = 0;       // first row shown
static uint32_t  restartAtMs = 0;  // set when a theme change needs a reboot to apply
static lv_obj_t *setRowBox[SET_ROWS], *setRowBar[SET_ROWS], *setRowText[SET_ROWS];
static lv_obj_t *setDetail;

static void settingsSave()
{
    prefs.putUChar("bright", settingsBrightness);
    prefs.putUChar("timeout", (uint8_t)settingsTimeoutIdx);
}

static void settingsLoad()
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

static void autoWifiStop()
{
    if (awState == AW_SCANNING) WiFi.scanDelete();
    awState = AW_IDLE;
}

static void autoWifiTick()
{
    uint32_t now = millis();
    if (awUserOff || !sdOk) return;
    if (WiFi.status() == WL_CONNECTED) { awState = AW_IDLE; return; }

    if (awState == AW_IDLE) {
        if (now < awNextTry || scanning || foxScanning || rogueScanning || chanScanning || pmkScanning || setWifiScanning) return;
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

static void setWifiHandleScanResult()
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

static void settingsBuildUi()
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
                } else if (!setWifiConnecting && !scanning && !foxScanning && !rogueScanning && !chanScanning && !pmkScanning && !setWifiScanning) {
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

// ---------- MeshCore Chat app ----------
// Unlike every other mesh/radio feature in this file, this one transmits: it's a real MeshCore
// node (identity, adverts, public-channel chat, nodes list, direct messages), not a passive listener.
// See meshcore_node.h. Four tabs along the top: CHAT (the public channel), NODES (everyone heard
// advertising), DMS (conversations) and ME (this node, and advertise-now).
//
// Three levels, so Backspace always steps back one: 0 = the tab bar (wheel changes tab), 1 = inside a tab
// (typing in CHAT, scrolling a list in NODES/DMS), 2 = an open direct-message conversation.

enum McTab { MCT_CHAT, MCT_NODES, MCT_DMS, MCT_ME, MCT_COUNT };
static const char *MC_TAB_NAME[MCT_COUNT] = {"CHAT", "NODES", "DMS", "ME"};

static lv_obj_t *mcScr, *mcHead, *mcInfo, *mcLog, *mcHint, *mcTitle, *mcDetail;
static lv_obj_t *mcTa;
static lv_obj_t *mcSigCheck;
static lv_obj_t *mcRowBox[5], *mcRowBar[5], *mcRowText[5];
static String    mcLines[6];
static int       mcTab = MCT_CHAT, mcLevel = 0, mcSel = 0, mcDmSlot = -1;
static int       mcFilter = 0;                // NODES filter, an McFilter (all / favorites / chat / repeaters)
static int       mcList[40], mcListN = 0;     // contact slots shown in the NODES or DMS list
static uint32_t  mcClockSetMs = 0;

static void mcPushLine(const String &s)
{
    for (int i = 5; i > 0; i--) mcLines[i] = mcLines[i - 1];
    mcLines[0] = s;
}

static void mcShow(lv_obj_t *o, bool on)
{
    if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// Real time for the node clock: GPS date/time when valid, else the system clock if NTP has set it.
static uint32_t mcRealEpoch()
{
    if (gpsClockValid()) {
        struct tm t = {};
        t.tm_year = instance.gps.date.year() - 1900;
        t.tm_mon  = instance.gps.date.month() - 1;
        t.tm_mday = instance.gps.date.day();
        t.tm_hour = instance.gps.time.hour();
        t.tm_min  = instance.gps.time.minute();
        t.tm_sec  = instance.gps.time.second();
        return (uint32_t)mktime(&t);
    }
    time_t now = time(nullptr);
    return now > 1735689600 ? (uint32_t)now : 0;
}

static const char *mcTypeFull(uint8_t t)
{
    return t == 1 ? "CHAT" : t == 2 ? "REPEATER" : t == 3 ? "ROOM" : t == 4 ? "SENSOR" : "UNKNOWN";
}

static void mcRefreshList()
{
    mcListN = mcTab == MCT_NODES ? mcnNodeList(mcList, 40, mcFilter) : (mcTab == MCT_DMS ? mcnConvList(mcList, 40) : 0);
    if (mcSel >= mcListN) mcSel = mcListN ? mcListN - 1 : 0;
}

// One conversation line: who, delivery state for ours, then the text.
static String mcDmLine(const McDmMsg &m, const char *name)
{
    String who;
    if (m.out) {
        const char *st = m.status == MCDM_DELIVERED ? "#" HEX_GREEN " OK# "
                       : m.status == MCDM_FAILED    ? "#" HEX_RED " FAIL# " : "#" HEX_DIM " .. # ";
        who = String("#" HEX_GREEN " ME# ") + st;
    } else {
        who = String("#" HEX_CYAN " ") + uiSafe(String(name)) + "# ";
    }
    return who + uiSafe(String(m.text));
}

static void mcUpdateUi()
{
    bool dm = mcLevel == 2;
    bool chat = mcTab == MCT_CHAT && !dm, nodes = mcTab == MCT_NODES && !dm;
    bool dms = mcTab == MCT_DMS && !dm, me = mcTab == MCT_ME && !dm;
    if (nodes || dms) mcRefreshList();

    // Tab bar. At level 0 the active tab is green (the wheel moves it); deeper it's the accent colour.
    if (dm) {
        McNodeInfo ni;
        lv_label_set_text_fmt(mcHead, "#" HEX_CYAN " DM#  #" HEX_DIM " %s#", mcnNodeInfo(mcDmSlot, ni) ? uiSafe(String(ni.name)).c_str() : "?");
    } else {
        String bar;
        for (int t = 0; t < MCT_COUNT; t++) {
            bool on = t == mcTab;
            bar += String("#") + (on ? (mcLevel == 0 ? HEX_GREEN : HEX_CYAN) : HEX_DIM) + " " + MC_TAB_NAME[t];
            if (t == MCT_DMS && mcnUnreadTotal() > 0) bar += String(" ") + mcnUnreadTotal();
            bar += "# ";
        }
        lv_label_set_text(mcHead, bar.c_str());
    }

    mcShow(mcInfo, chat);
    mcShow(mcLog, chat || dm || me);
    for (int r = 0; r < 5; r++) mcShow(mcRowBox[r], nodes || dms);
    mcShow(mcTa, chat || dm);
    mcShow(mcTitle, chat || dm);
    mcShow(mcDetail, nodes || dms || me);

    if (chat) {
        char idHex[13];
        mcnIdentityHex(idHex, sizeof(idHex));
        lv_label_set_text_fmt(mcInfo, "#" HEX_DIM " NAME# %s\n#" HEX_DIM " ID# %s\n#" HEX_DIM " CHANNEL# %s",
            mcnNodeName(), idHex, mcnChannelName());
        lv_label_set_text_fmt(mcLog, "%s\n%s\n%s\n%s\n%s\n%s",
            mcLines[0].c_str(), mcLines[1].c_str(), mcLines[2].c_str(),
            mcLines[3].c_str(), mcLines[4].c_str(), mcLines[5].c_str());
        lv_label_set_text(mcTitle, "PUBLIC CHANNEL MESSAGE");
    }

    if (dm) {
        McNodeInfo ni;
        char t[48];
        snprintf(t, sizeof(t), "MESSAGE TO %s", mcnNodeInfo(mcDmSlot, ni) ? ni.name : "?");
        lv_label_set_text(mcTitle, t);
        mcnMarkRead(mcDmSlot);
        String log;
        int n = mcnDmCount(mcDmSlot), from = n > 7 ? n - 7 : 0;
        for (int i = from; i < n; i++) {
            McDmMsg m;
            if (mcnDmGet(mcDmSlot, i, m)) log += mcDmLine(m, ni.name) + "\n";
        }
        lv_label_set_text(mcLog, log.c_str());
    }

    if (nodes || dms) {
        for (int r = 0; r < 5; r++) {
            int idx = (mcSel / 5) * 5 + r;     // five rows at a time; the page follows the selection
            bool used = idx < mcListN;
            bool sel = used && idx == mcSel;
            if (used) {
                McNodeInfo ni;
                if (mcnNodeInfo(mcList[idx], ni)) {
                    char nm[20];
                    mcClip(ni.name, nm, 17);
                    int un = mcnUnread(mcList[idx]);
                    String extra = (dms && un > 0) ? String("  (") + un + ")" : String("");
                    lv_label_set_text_fmt(mcRowText[r], "#%06X %c%s %s%s#", sel ? C_TEXT : C_DIM, ni.fav ? '*' : ' ', mcTypeName(ni.type), uiSafe(String(nm)).c_str(), extra.c_str());
                } else lv_label_set_text(mcRowText[r], "");
            } else lv_label_set_text(mcRowText[r], "");
            lv_obj_set_style_bg_opa(mcRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(mcRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (mcListN == 0 && nodes && mcFilter != MCF_ALL) {
            String t = String("#" HEX_YEL " NO MATCHES#\n\nNo nodes under the filter ") + mcFilterName(mcFilter) + ". Press T to change it.";
            lv_label_set_text(mcDetail, t.c_str());
        } else if (mcListN == 0) {
            lv_label_set_text(mcDetail, nodes
                ? "#" HEX_YEL " NO NODES YET#\n\nA node shows up here once it advertises. Ask the other device to send an advert (flood) while you are close. Yours goes out when you open this app and every 30 minutes; the ME tab sends one now."
                : "#" HEX_YEL " NO CONVERSATIONS#\n\nOpen a node in NODES and press to start a direct message.");
        } else {
            McNodeInfo ni;
            if (mcnNodeInfo(mcList[mcSel], ni)) {
                if (nodes) {
                    char age[12], pos[40], hops[16];
                    mcAgeText(ni.ageSec, age, sizeof(age));
                    if (ni.hasLoc) snprintf(pos, sizeof(pos), "%.4f, %.4f", ni.lat, ni.lon); else snprintf(pos, sizeof(pos), "not shared");
                    if (ni.hops == 255) snprintf(hops, sizeof(hops), "-"); else snprintf(hops, sizeof(hops), "%u", (unsigned)ni.hops);
                    lv_label_set_text_fmt(mcDetail,
                        "#" HEX_CYAN " %s#\n#" HEX_DIM " TYPE# %s\n#" HEX_DIM " ID# %s\n#" HEX_DIM " HOPS# %s   #" HEX_DIM " SIGNAL# %d dB\n"
                        "#" HEX_DIM " HEARD# %s ago\n#" HEX_DIM " POSITION# %s\n#" HEX_DIM " FILTER# %s\n\n#" HEX_DIM " %s#",
                        uiSafe(String(ni.name)).c_str(), mcTypeFull(ni.type), ni.idHex, hops, (int)ni.rssi, age, pos, mcFilterName(mcFilter),
                        mcCanDm(ni.type) ? "PRESS TO MESSAGE" : "NOT A CHAT NODE - NO DMS");
                } else {   // DMS: the last few messages of the selected conversation
                    String log = String("#" HEX_CYAN " ") + uiSafe(String(ni.name)) + "#\n";
                    int n = mcnDmCount(mcList[mcSel]), from = n > 5 ? n - 5 : 0;
                    for (int i = from; i < n; i++) {
                        McDmMsg m;
                        if (mcnDmGet(mcList[mcSel], i, m)) log += mcDmLine(m, ni.name) + "\n";
                    }
                    lv_label_set_text(mcDetail, log.c_str());
                }
            }
        }
    }

    if (me) {
        char idHex[13], last[16], nxt[16];
        mcnIdentityHex(idHex, sizeof(idHex));
        int ago = mcnLastAdvertAgoSec(), in = mcnAutoAdvertInSec();
        if (ago >= 0) mcAgeText(ago, last, sizeof(last)); else snprintf(last, sizeof(last), "never");
        if (in >= 0) { char t[12]; mcAgeText(in, t, sizeof(t)); snprintf(nxt, sizeof(nxt), "in %s", t); } else snprintf(nxt, sizeof(nxt), "-");
        int known = mcnNodeList(mcList, 40);
        uint32_t rxA, rxD, rxG, rxO;
        mcnRxCounts(rxA, rxD, rxG, rxO);
        lv_label_set_text_fmt(mcLog,
            "#" HEX_DIM " NAME# %s\n#" HEX_DIM " ID# %s\n#" HEX_DIM " CHANNEL# %s\n#" HEX_DIM " RELAY# off (not a repeater)\n"
            "#" HEX_DIM " NODES# %d / %d known\n#" HEX_DIM " LAST ADVERT# %s ago\n#" HEX_DIM " NEXT AUTO# %s\n#" HEX_DIM " HEARD# adv %u  dm %u  chan %u",
            mcnNodeName(), idHex, mcnChannelName(), known, mcnContactsMax(), last, nxt, (unsigned)rxA, (unsigned)rxD, (unsigned)rxG);
        lv_label_set_text(mcDetail,
            "#" HEX_GREEN " PRESS TO ADVERTISE NOW#\n\nAn advert tells nearby nodes your name and key so they can find and message you. One goes out when you open this app and every 30 minutes while it is open.\n\nYour position is not shared.");
    }

    // Hint line (a notification takes it over for a few seconds).
    const char *hint;
    if (dm)                       hint = "TYPE   ENTER SENDS   BACK = LIST";
    else if (mcLevel == 0)        hint = me ? "PRESS = ADVERTISE   WHEEL = TAB" : "WHEEL = TAB   PRESS / TYPE = ENTER";
    else if (chat)                hint = "TYPE   ENTER SENDS   BACKSPACE DELETES";
    else if (nodes)               hint = "WHEEL  PRESS=DM  F=FAV  T=FILTER";
    else                          hint = "WHEEL SELECT   PRESS = OPEN   BACK";
    lv_label_set_text(mcHint, millis() < toastUntil ? toastText : hint);
    lv_obj_set_style_line_color(mcSigCheck, lv_color_hex(mcnSignalRecent() ? C_GREEN : C_DIM), 0);
}

static void mcBuildUi()
{
    mcScr = themeNewScreen();
    themeAddBgLeft(mcScr);

    mcHead = lv_label_create(mcScr);
    lv_label_set_recolor(mcHead, true);
    lv_obj_set_style_text_font(mcHead, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(mcHead, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(mcHead, 200);
    lv_obj_align(mcHead, LV_ALIGN_TOP_LEFT, 5, 7);
    themeBar(mcScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(mcScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    // Signal checkmark: green if the radio has heard any packet in the last 5s, gray otherwise.
    mcSigCheck = lv_line_create(mcScr);
    lv_obj_set_pos(mcSigCheck, 222, 8);
    lv_obj_set_size(mcSigCheck, 16, 16);
    static lv_point_precise_t mcCheckPts[3] = {{0, 7}, {5, 13}, {15, 0}};
    lv_line_set_points(mcSigCheck, mcCheckPts, 3);
    lv_obj_set_style_line_width(mcSigCheck, 3, 0);
    lv_obj_set_style_line_rounded(mcSigCheck, true, 0);
    lv_obj_set_style_line_color(mcSigCheck, lv_color_hex(C_DIM), 0);

    mcInfo = lv_label_create(mcScr);
    lv_label_set_recolor(mcInfo, true);
    lv_obj_set_style_text_font(mcInfo, &lv_font_montserrat_12, 0);
    lv_obj_align(mcInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    mcLog = lv_label_create(mcScr);
    lv_label_set_recolor(mcLog, true);
    lv_obj_set_style_text_font(mcLog, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(mcLog, lv_color_hex(C_TEXT), 0);
    lv_label_set_long_mode(mcLog, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(mcLog, COL_W - 10);
    lv_obj_align(mcLog, LV_ALIGN_TOP_LEFT, 5, 84);

    themeRowList(mcScr, 5, 38, COL_W - 8, 32, 28, 5, mcRowBox, mcRowBar, mcRowText);
    for (int r = 0; r < 5; r++) lv_label_set_recolor(mcRowText[r], true);

    mcHint = lv_label_create(mcScr);
    lv_obj_set_style_text_font(mcHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(mcHint, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(mcHint, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(mcHint, COL_W - 8);
    lv_obj_align(mcHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(mcScr);

    lv_obj_t *panel = lv_obj_create(mcScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    mcTitle = lv_label_create(panel);
    lv_obj_set_style_text_font(mcTitle, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(mcTitle, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(mcTitle, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(mcTitle, MAP_W - 20);
    lv_label_set_text(mcTitle, "PUBLIC CHANNEL MESSAGE");
    lv_obj_align(mcTitle, LV_ALIGN_TOP_LEFT, 0, 0);

    mcTa = lv_textarea_create(panel);
    lv_obj_set_size(mcTa, MAP_W - 20, 70);
    lv_obj_set_pos(mcTa, 0, 24);
    lv_textarea_set_max_length(mcTa, 110);
    lv_obj_set_style_text_font(mcTa, &lv_font_montserrat_14, 0);
    lv_obj_set_style_bg_color(mcTa, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(mcTa, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(mcTa, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_border_width(mcTa, 1, 0);
    lv_obj_set_style_text_color(mcTa, lv_color_hex(C_TEXT), 0);

    mcDetail = lv_label_create(panel);
    lv_label_set_recolor(mcDetail, true);
    lv_obj_set_style_text_font(mcDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(mcDetail, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(mcDetail, MAP_W - 20, MAP_H - 24);
    lv_obj_align(mcDetail, LV_ALIGN_TOP_LEFT, 0, 0);
}

static void mcEnter()
{
    for (int i = 0; i < 6; i++) mcLines[i] = "";
    mcTab = MCT_CHAT;
    mcLevel = 0;
    mcSel = 0;
    mcDmSlot = -1;
    lv_textarea_set_text(mcTa, "");
    lv_screen_load(mcScr);
    mcnEnter();
    mcClockSetMs = 0;       // set the node clock from GPS/NTP on the first pass
    mcUpdateUi();
}

static void mcLeave() { mcnLeave(); if (sdOk) settingsBackupNow(); }

// Backspace steps back one level; it only leaves the app from the tab bar.
static bool mcBack()
{
    const char *cur = lv_textarea_get_text(mcTa);
    bool typing = (mcLevel == 2) || (mcLevel == 1 && mcTab == MCT_CHAT);
    if (typing && cur && cur[0]) { lv_textarea_delete_char(mcTa); mcUpdateUi(); return true; }
    if (mcLevel > 0) { mcLevel--; mcUpdateUi(); return true; }
    return false;
}

static void mcLoop(char c, int wheel, bool press)
{
    bool activate = press || c == '\n' || c == '\r';
    bool printable = c >= 0x20 && c <= 0x7E;

    if (mcLevel == 0) {
        if (wheel) { mcTab = ((mcTab + wheel) % MCT_COUNT + MCT_COUNT) % MCT_COUNT; mcSel = 0; }
        if (mcTab == MCT_CHAT && printable) { lv_textarea_add_char(mcTa, c); mcLevel = 1; }   // start typing straight away
        else if (activate) {
            if (mcTab == MCT_ME) { mcnSendAdvert(); toast("#" HEX_GREEN " ADVERT SENT#"); }
            else { mcLevel = 1; mcSel = 0; }
        }
    } else if (mcLevel == 1) {
        if (mcTab == MCT_CHAT) {
            if (printable) lv_textarea_add_char(mcTa, c);
            if (activate) {
                const char *text = lv_textarea_get_text(mcTa);
                if (text && text[0]) {
                    mcnSendPublic(text);
                    mcPushLine(String("#" HEX_GREEN " ME# ") + uiSafe(String(text)));
                    lv_textarea_set_text(mcTa, "");
                }
            }
        } else {   // NODES or DMS: a list
            if (mcTab == MCT_NODES && (c == 'f' || c == 'F')) {   // favorite on/off for the selected node
                mcRefreshList();
                McNodeInfo fn;
                if (mcListN && mcnNodeInfo(mcList[mcSel], fn)) {
                    mcnToggleFav(mcList[mcSel]);
                    toast(fn.fav ? "#" HEX_DIM " FAVORITE OFF#" : "#" HEX_GREEN " FAVORITE ON#");
                }
            }
            if (mcTab == MCT_NODES && (c == 't' || c == 'T')) { mcFilter = mcNextFilter(mcFilter); mcSel = 0; }   // all -> favorites -> chat -> repeaters
            mcRefreshList();
            if (wheel && mcListN) mcSel = ((mcSel + wheel) % mcListN + mcListN) % mcListN;
            if (activate && mcListN) {
                McNodeInfo ni;
                if (mcnNodeInfo(mcList[mcSel], ni) && mcCanDm(ni.type)) {
                    mcDmSlot = mcList[mcSel];
                    mcnMarkRead(mcDmSlot);
                    lv_textarea_set_text(mcTa, "");
                    mcLevel = 2;
                } else {
                    toast("#" HEX_YEL " ONLY CHAT NODES TAKE DMS#");
                }
            }
        }
    } else {   // level 2: a conversation
        if (printable) lv_textarea_add_char(mcTa, c);
        if (activate) {
            const char *text = lv_textarea_get_text(mcTa);
            if (text && text[0]) {
                if (mcnSendDm(mcDmSlot, text)) lv_textarea_set_text(mcTa, "");
                else toast("#" HEX_YEL " QUEUE FULL - WAIT#");
            }
        }
    }

    McChatMsg msg;
    while (mcnPoll(msg)) {
        mcPushLine(String("#" HEX_CYAN " ") + uiSafe(String(msg.from)) + "# " + uiSafe(String(msg.text)));
    }
    char dmFrom[32];
    while (mcnPollDm(dmFrom, sizeof(dmFrom))) {
        if (mcLevel != 2) toast((String("#" HEX_CYAN " DM FROM ") + uiSafe(String(dmFrom)) + "#").c_str());
    }

    mcnLoop();

    // Keep the node clock on real time: the first pass, then every five minutes while a source is available.
    if (mcClockSetMs == 0 || millis() - mcClockSetMs > 300000) {
        uint32_t e = mcRealEpoch();
        if (e) { mcnSetClock(e); mcClockSetMs = millis(); }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 400 || activate || wheel || printable) {
        lastUi = millis();
        mcUpdateUi();
    }
}

// ---------- WD Core app ----------
// Core side of a wardriving group: ESP32-C5 Wardriver nodes send what they hear over ESP-NOW; this
// pairs each record with the Pager's own GPS position and writes one merged WiGLE CSV. The Core
// doesn't scan itself (that's the WARDRIVE app, i.e. "solo"), and it needs a GPS fix and the SD card.

static lv_obj_t *coreScr, *coreHead, *coreInfo, *coreRecentLabel, *coreNodesLabel;
static File      coreFile;
static char      corePath[48];
static uint32_t  coreRows = 0, coreFileRows = 0, coreWifi = 0, coreBle = 0, coreNoFix = 0, coreLastFlush = 0;
static std::unordered_map<uint64_t, bool> coreSeen;   // BSSID/MAC already logged
static String    coreRecent[3];
static int       coreTop = 0;                          // first node shown when the list outruns the panel
static bool      coreListening = false;

static const size_t CORE_SEEN_MAX = 60000;

static void coreCloseFile()
{
    if (coreFile) { coreFile.flush(); coreFile.close(); coreFile = File(); }
    coreFileRows = 0;
}

static void coreStart()
{
    if (coreListening) return;
    if (wdcoreBegin()) { coreListening = true; toast("#" HEX_GREEN " LISTENING FOR NODES#"); }
    else toast("#" HEX_RED " RADIO START FAILED#");
}

static void coreStop()
{
    if (!coreListening) return;
    wdcoreEnd();
    coreCloseFile();
    coreListening = false;
    toast("#" HEX_MAG " STOPPED#");
}

// Records that arrive while there's no GPS fix (or no SD card) are held here and written, at the
// position of the fix when it returns, instead of being dropped. A device reported again while held just
// refreshes its entry; when full, the oldest goes.
static const int CORE_PENDING_MAX = 150;
static WdRecord  corePending[CORE_PENDING_MAX];
static int       corePendingN = 0;

static void coreHold(const WdRecord &r)
{
    for (int i = 0; i < corePendingN; i++)
        if (memcmp(corePending[i].bssid, r.bssid, 6) == 0) { corePending[i] = r; return; }
    if (corePendingN == CORE_PENDING_MAX) {
        memmove(corePending, corePending + 1, sizeof(WdRecord) * (CORE_PENDING_MAX - 1));
        corePendingN--;
    }
    corePending[corePendingN++] = r;
}

static bool coreCanLog() { return fixGood() && sdOk && gpsClockValid(); }

// Writes one record. The caller has checked the fix and that coreFile is open.
static void coreLog(const WdRecord &r)
{
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | r.bssid[k];
    if (coreSeen.count(key)) return;   // one row per device, like solo mode's first sighting
    String label = r.ssid[0] ? uiSafe(String(r.ssid)) : String(r.ble ? "<ble>" : "<hidden>");
    if (coreSeen.size() >= CORE_SEEN_MAX) coreSeen.clear();
    coreSeen[key] = true;

    String ssid(r.ssid);
    if (ssid.length() < 2 || ssid[0] != '"') ssid = csvField(ssid);   // a node may already have quoted it
    const char *sec = r.security[0] ? wigleAuth(r.security) : "[ESS]";
    char when[24];
    snprintf(when, sizeof(when), "%04u-%02u-%02u %02u:%02u:%02u",
             instance.gps.date.year(), instance.gps.date.month(), instance.gps.date.day(),
             instance.gps.time.hour(), instance.gps.time.minute(), instance.gps.time.second());
    char pos[64];
    snprintf(pos, sizeof(pos), "%.6f,%.6f,%.1f,%.1f",
             instance.gps.location.lat(), instance.gps.location.lng(),
             instance.gps.altitude.isValid() ? instance.gps.altitude.meters() : 0.0,
             instance.gps.hdop.hdop() * ACCURACY_PER_HDOP);

    char row[360];
    if (r.ble) {
        snprintf(row, sizeof(row), "%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%s,,,%d,%s,,,BLE",
                 r.bssid[0], r.bssid[1], r.bssid[2], r.bssid[3], r.bssid[4], r.bssid[5],
                 ssid.c_str(), sec, when, r.rssi, pos);
        coreBle++;
    } else {
        int ch = r.channel;
        int freq = ch >= 1 && ch <= 13 ? 2407 + 5 * ch : ch == 14 ? 2484 : ch >= 32 && ch <= 177 ? 5000 + 5 * ch : 0;
        snprintf(row, sizeof(row), "%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%s,%d,%d,%d,%s,,,WIFI",
                 r.bssid[0], r.bssid[1], r.bssid[2], r.bssid[3], r.bssid[4], r.bssid[5],
                 ssid.c_str(), sec, when, ch, freq, r.rssi, pos);
        coreWifi++;
    }
    coreFile.println(row);
    coreRows++;
    if (++coreFileRows >= MAX_ROWS_PER_FILE) coreCloseFile();

    for (int k = 2; k > 0; k--) coreRecent[k] = coreRecent[k - 1];
    coreRecent[0] = String(r.ble ? "#" HEX_MAG " BLE# " : "#" HEX_CYAN " WF# ") + label + "  " + String(r.rssi) + " dB";
}

static void coreHandle(const WdRecord &r)
{
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | r.bssid[k];
    if (coreSeen.count(key)) return;
    if (coreCanLog() && openCsv(coreFile, corePath, sizeof(corePath), "core", WIGLE_HEADER)) { coreLog(r); return; }
    coreNoFix++;
    coreHold(r);
    String label = r.ssid[0] ? uiSafe(String(r.ssid)) : String(r.ble ? "<ble>" : "<hidden>");
    for (int k = 2; k > 0; k--) coreRecent[k] = coreRecent[k - 1];
    coreRecent[0] = String("#" HEX_DIM " ") + (r.ble ? "BLE*# " : "WF*# ") + label + "  " + String(r.rssi) + " dB";
}

// Once a fix and the card are back, write what was held (a few per pass so the screen stays alive).
static void coreDrainHeld()
{
    for (int n = 0; n < 8 && corePendingN > 0 && coreCanLog(); n++) {
        if (!openCsv(coreFile, corePath, sizeof(corePath), "core", WIGLE_HEADER)) break;
        WdRecord r = corePending[0];
        memmove(corePending, corePending + 1, sizeof(WdRecord) * (corePendingN - 1));
        corePendingN--;
        coreLog(r);
    }
}

static void coreUpdateUi()
{
    const char *fix, *fixCol;
    if (fixGood())                            { fix = "FIX";    fixCol = HEX_GREEN; }
    else if (instance.gps.location.isValid()) { fix = "WEAK";   fixCol = HEX_YEL; }
    else                                      { fix = "NO FIX"; fixCol = HEX_MAG; }
    lv_label_set_text_fmt(coreHead, "#%s %s#  #%s %s#",
        coreListening ? HEX_CYAN : HEX_MAG, coreListening ? "CORE" : "STOPPED", fixCol, fix);
    if (!sdOk) lv_label_set_text(coreHead, "#" HEX_RED " NO SD CARD - NOT SAVING#");
    else if (battLow()) lv_label_set_text_fmt(coreHead, "#" HEX_RED " LOW BATTERY %d%%#", battPct);
    if (millis() < toastUntil) lv_label_set_text(coreHead, toastText);

    char mac[18];
    wdcoreMac(mac);
    uint32_t rxReq, rxHb, rxText, rxBad, rxOther;
    const char *lastBad;
    wdcoreStats(rxReq, rxHb, rxText, rxBad, rxOther, lastBad);
    uint32_t txQ, txOk, txFail, txErr;
    int txLastErr;
    wdcoreTxStats(txQ, txOk, txFail, txErr, txLastErr);
    // LOST: packets the radio queue dropped, plus replies a node never acknowledged.
    unsigned lost = (unsigned)wdcoreDropped() + txFail + txErr;
    lv_label_set_text_fmt(coreInfo,
        "#" HEX_DIM " MAC# %s\n"
        "#" HEX_DIM " NODES# %d/%d   #" HEX_DIM " LOST# %u\n"
        "#" HEX_DIM " WIFI# %u   #" HEX_DIM " BLE# %u   #" HEX_DIM " HELD# %u\n"
        "#" HEX_DIM " ROWS# %u   #" HEX_DIM " SATS# %u\n"
        "#" HEX_DIM " SD# %s   #" HEX_DIM " RX# %u",
        mac, wdcoreNodeCount(), WDCORE_MAX_NODES, lost,
        (unsigned)coreWifi, (unsigned)coreBle, (unsigned)corePendingN,
        (unsigned)coreRows, instance.gps.satellites.isValid() ? (unsigned)instance.gps.satellites.value() : 0u,
        sdOk ? (coreFile ? "OK" : "WAIT") : "NONE", (unsigned)rxText);
    (void)rxReq; (void)rxHb; (void)rxOther; (void)txQ; (void)txLastErr;
    if (rxBad && lastBad[0]) coreRecent[2] = String("#" HEX_YEL " BAD# ") + uiSafe(String(lastBad));
    else {
        uint32_t oc; int ot; const char *otx;
        // A packet type this Core doesn't process: show it, so a node of a new kind can be worked out.
        if (wdcoreLastOther(oc, ot, otx)) coreRecent[2] = String("#" HEX_YEL " ?T") + ot + "# " + uiSafe(String(otx)) + " x" + oc;
    }
    lv_label_set_text_fmt(coreRecentLabel, "%s\n%s\n%s",
        coreRecent[0].c_str(), coreRecent[1].c_str(), coreRecent[2].c_str());

    // Node list: last three MAC bytes, assigned channel slice, seconds since heard, records received.
    int n = wdcoreNodeCount();
    const int ROWS_SHOWN = 10;
    if (coreTop > n - ROWS_SHOWN) coreTop = n - ROWS_SHOWN;
    if (coreTop < 0) coreTop = 0;
    String list = "#" HEX_DIM " NODE       CH      AGE   ROWS#\n";
    if (n == 0) list += "\n#" HEX_YEL " WAITING FOR NODES#\n#" HEX_DIM " Set this MAC as the#\n#" HEX_DIM " node's Core, or leave it#\n#" HEX_DIM " empty to auto-find.#";
    for (int i = coreTop; i < n && i < coreTop + ROWS_SHOWN; i++) {
        WdNodeInfo ni;
        if (!wdcoreNode(i, ni)) break;
        char line[64];
        // Trailing tag: W WarHog, P Piglet, B other Biscuit-style node; a C5 Wardriver node gets no tag.
        snprintf(line, sizeof(line), "%s%02X:%02X:%02X%c %u-%u  %us  %u#\n",
                 ni.ageSec > 20 ? "#" HEX_MAG " " : "#" HEX_GREEN " ",
                 ni.mac[3], ni.mac[4], ni.mac[5], ni.tag,
                 ni.startCh, ni.endCh, (unsigned)ni.ageSec, (unsigned)ni.records);
        list += line;
    }
    if (n > ROWS_SHOWN) list += "#" HEX_DIM " (turn the wheel for more)#";
    lv_label_set_text(coreNodesLabel, list.c_str());
}

static void coreBuildUi()
{
    coreScr = themeNewScreen();
    themeAddBgLeft(coreScr);

    coreHead = lv_label_create(coreScr);
    lv_label_set_recolor(coreHead, true);
    lv_obj_set_style_text_font(coreHead, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(coreHead, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(coreHead, COL_W);
    lv_obj_align(coreHead, LV_ALIGN_TOP_LEFT, 5, 4);

    themeBar(coreScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(coreScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    coreInfo = lv_label_create(coreScr);
    lv_label_set_recolor(coreInfo, true);
    lv_obj_set_style_text_font(coreInfo, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(coreInfo, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(coreInfo, COL_W);
    lv_obj_align(coreInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    coreRecentLabel = lv_label_create(coreScr);
    lv_label_set_recolor(coreRecentLabel, true);
    lv_obj_set_style_text_font(coreRecentLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(coreRecentLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(coreRecentLabel, COL_W);
    lv_obj_align(coreRecentLabel, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(coreScr);

    lv_obj_t *panel = lv_obj_create(coreScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    coreNodesLabel = lv_label_create(panel);
    lv_label_set_recolor(coreNodesLabel, true);
    lv_obj_set_style_text_font(coreNodesLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(coreNodesLabel, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(coreNodesLabel, MAP_W - 12);
    lv_obj_align(coreNodesLabel, LV_ALIGN_TOP_LEFT, 6, 6);
}

static void coreEnter()
{
    if (!coreScr) coreBuildUi();
    coreSeen.clear();
    coreRows = coreWifi = coreBle = coreNoFix = 0;
    corePendingN = 0;
    for (int k = 0; k < 3; k++) coreRecent[k] = "";
    coreTop = 0;
    lv_screen_load(coreScr);
    coreStart();
    coreUpdateUi();
}

static void coreLeave()
{
    coreStop();
    toastUntil = 0;
}

static bool coreBack() { return false; }

static void coreLoop(char c, int wheel, bool)
{
    if (c == 'g' || c == 'G') coreStart();
    else if (c == 's' || c == 'S') coreStop();
    else if (c == ' ') { if (coreListening) coreStop(); else coreStart(); }
    coreTop += wheel > 0 ? 1 : (wheel < 0 ? -1 : 0);

    WdRecord r;
    for (int i = 0; i < 8 && wdcorePoll(r); i++) coreHandle(r);   // bounded so the UI stays responsive
    if (corePendingN) coreDrainHeld();

    if (coreFile && millis() - coreLastFlush > 2000) { coreLastFlush = millis(); coreFile.flush(); }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); coreUpdateUi(); }
}

// ---------- WD Upload app ----------
// Sends finished wardrive/BLE/core CSVs in /loot/wardrive to WiGLE and WDGWars. Joins the network in
// /loot/network.csv (the same one Net Recon and Settings use), gets a real clock (TLS checks
// certificate dates), uploads each file not yet sent to each service that has a key, and remembers
// what went where in /loot/wardrive/uploaded.txt so a file is never sent twice. Keys are imported
// from small text files in /loot (see wdupload.h) into the Pager's flash, then those files are deleted.

enum UpPhase { UP_IDLE, UP_CONNECT, UP_CLOCK, UP_SEND, UP_DONE };
// One job per service: all of its pending files, sent merged into a single upload where possible. If a
// merged upload is refused for a reason that isn't about keys or limits, `single` makes the job fall back
// to one file at a time so a single bad file can't block the rest.
struct UpJob { WdService svc; std::vector<String> names; bool single; };

static lv_obj_t *upScr, *upHead, *upInfo, *upLogLabel;
static UpPhase   upPhase = UP_IDLE;
static std::vector<UpJob> upJobs;
static size_t    upIdx = 0;
static uint32_t  upSince = 0;
static int       upOk = 0, upFail = 0, upPendW = 0, upPendD = 0;
static bool      upAuthBad[2] = {false, false};   // a service rejected our key: skip its remaining files
static String    upLines[9];
static const int UP_MAX_JOBS = 60;

static size_t upMinBytes() { return strlen(WIGLE_HEADER) + 20; }   // smaller than this = header only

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

// TLS needs a believable clock. NTP does it once we're online; GPS time is the fallback.
static void upSetClockFromGps()
{
    if (!gpsClockValid()) return;
    struct tm t = {};
    t.tm_year = instance.gps.date.year() - 1900;
    t.tm_mon  = instance.gps.date.month() - 1;
    t.tm_mday = instance.gps.date.day();
    t.tm_hour = instance.gps.time.hour();
    t.tm_min  = instance.gps.time.minute();
    t.tm_sec  = instance.gps.time.second();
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
    int imported = wdupImportKeys();
    if (imported) {
        char m[48]; snprintf(m, sizeof(m), "#" HEX_GREEN " %d KEY%s SAVED#", imported, imported == 1 ? "" : "S"); toast(m);
        settingsBackupNow();   // keep the new keys in the card's backup too
    }
    bool w = wdupHasKey(WDUP_WIGLE), d = wdupHasKey(WDUP_WDG);
    if (!w && !d) { toast("#" HEX_MAG " NO KEYS - SEE README#"); upRefreshCounts(); return; }

    upJobs.clear();
    if (scanning) { WiFi.scanDelete(); scanning = false; }   // a Wardrive scan in flight would block joining Wi-Fi
    String names[UP_MAX_JOBS];
    for (int s = 0; s < 2; s++) {
        WdService svc = s == 0 ? WDUP_WIGLE : WDUP_WDG;
        if (!(s == 0 ? w : d)) continue;
        int n = wdupCollect(svc, upMinBytes(), names, UP_MAX_JOBS);
        if (n > 0) {
            UpJob job{svc, {}, false};
            for (int i = 0; i < n; i++) job.names.push_back(names[i]);
            upJobs.push_back(job);
        }
    }
    upOk = upFail = 0;
    upAuthBad[0] = upAuthBad[1] = false;
    for (int k = 0; k < 9; k++) upLines[k] = "";
    if (upJobs.empty()) { toast("#" HEX_YEL " NOTHING NEW TO UPLOAD#"); upRefreshCounts(); return; }

    if (WiFi.status() == WL_CONNECTED) { upPhase = UP_CLOCK; upSince = millis(); wdupStartNtp(); return; }
    netLoadCreds();
    if (!netCredsOk) { upFinish("NO /loot/network.csv"); return; }
    WiFi.disconnect();
    WiFi.begin(netSsid, netPass[0] ? netPass : nullptr);
    upPhase = UP_CONNECT;
    upSince = millis();
}

static void upUpdateUi()
{
    size_t n = upJobs.size();
    switch (upPhase) {
    case UP_IDLE:    lv_label_set_text(upHead, "#" HEX_CYAN " UPLOAD#  #" HEX_DIM " PRESS U#"); break;
    case UP_CONNECT: lv_label_set_text(upHead, "#" HEX_CYAN " JOINING WI-FI...#"); break;
    case UP_CLOCK:   lv_label_set_text(upHead, "#" HEX_CYAN " SETTING CLOCK...#"); break;
    case UP_SEND:    lv_label_set_text_fmt(upHead, "#" HEX_CYAN " UPLOADING# %u/%u", (unsigned)(upIdx + 1 > n ? n : upIdx + 1), (unsigned)n); break;
    case UP_DONE:    lv_label_set_text_fmt(upHead, "#" HEX_GREEN " DONE# %d OK  #%s %d FAIL#", upOk, upFail ? HEX_MAG : HEX_DIM, upFail); break;
    }
    if (millis() < toastUntil) lv_label_set_text(upHead, toastText);

    lv_label_set_text_fmt(upInfo,
        "#" HEX_DIM " WIGLE#   %s\n"
        "#" HEX_DIM " WDGWARS# %s\n"
        "#" HEX_DIM " PENDING# W %d   D %d\n"
        "#" HEX_DIM " WI-FI#   %s",
        wdupHasKey(WDUP_WIGLE) ? "KEY SET" : "NO KEY",
        wdupHasKey(WDUP_WDG) ? "KEY SET" : "NO KEY",
        upPendW, upPendD,
        WiFi.status() == WL_CONNECTED ? uiSafe(WiFi.SSID()).c_str() : "OFF");

    String list;
    for (int k = 0; k < 7; k++) { list += upLines[k]; list += "\n"; }   // 7 lines, some wrap to two
    lv_label_set_text(upLogLabel, list.c_str());
}

static void upBuildUi()
{
    upScr = themeNewScreen();
    themeAddBgLeft(upScr);

    upHead = lv_label_create(upScr);
    lv_label_set_recolor(upHead, true);
    lv_obj_set_style_text_font(upHead, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(upHead, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(upHead, COL_W);
    lv_obj_align(upHead, LV_ALIGN_TOP_LEFT, 5, 4);

    themeBar(upScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(upScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    upInfo = lv_label_create(upScr);
    lv_label_set_recolor(upInfo, true);
    lv_obj_set_style_text_font(upInfo, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(upInfo, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(upInfo, COL_W);
    lv_obj_align(upInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    lv_obj_t *hint = lv_label_create(upScr);
    lv_label_set_recolor(hint, true);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(hint, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(hint, COL_W);
    lv_label_set_text(hint, "#" HEX_DIM " U / wheel press: upload new files#\n#" HEX_DIM " S: cancel   Backspace: leave#");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(upScr);

    lv_obj_t *panel = lv_obj_create(upScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    upLogLabel = lv_label_create(panel);
    lv_label_set_recolor(upLogLabel, true);
    lv_obj_set_style_text_font(upLogLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(upLogLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(upLogLabel, MAP_W - 12);
    lv_obj_align(upLogLabel, LV_ALIGN_TOP_LEFT, 6, 6);
}

static void upEnter()
{
    if (!upScr) upBuildUi();
    upPhase = UP_IDLE;
    upJobs.clear();
    for (int k = 0; k < 9; k++) upLines[k] = "";
    if (wdupImportKeys() > 0) settingsBackupNow();   // a key file dropped on the card is picked up on entry
    upRefreshCounts();
    lv_screen_load(upScr);
    upUpdateUi();
    if (upAutoStart) { upAutoStart = false; upStart(); }   // arrived from Wardrive's "home Wi-Fi" offer
}

static void upLeave() { upPhase = UP_IDLE; upJobs.clear(); }   // Wi-Fi stays as it is, like Settings

static bool upBack() { return false; }

static void upLoop(char c, int, bool press)
{
    if (c == 'u' || c == 'U' || c == '\n' || c == '\r' || press) upStart();
    else if ((c == 's' || c == 'S') && upPhase != UP_IDLE && upPhase != UP_DONE) { upLog("#" HEX_YEL " cancelled#"); upFinish(nullptr); }

    if (upPhase == UP_CONNECT) {
        if (WiFi.status() == WL_CONNECTED) { upPhase = UP_CLOCK; upSince = millis(); wdupStartNtp(); }
        else if (millis() - upSince > 20000) upFinish("WI-FI CONNECT FAILED");
    } else if (upPhase == UP_CLOCK) {
        if (!wdupClockOk() && millis() - upSince > 4000) upSetClockFromGps();   // NTP slow: use GPS time
        if (wdupClockOk()) { upPhase = UP_SEND; upIdx = 0; }
        else if (millis() - upSince > 12000) upFinish("NO CLOCK (NTP/GPS)");
    } else if (upPhase == UP_SEND) {
        if (upIdx >= upJobs.size()) {
            upFinish(nullptr);
        } else {
            UpJob &j = upJobs[upIdx];
            int si = j.svc == WDUP_WIGLE ? 0 : 1;
            if (j.names.empty()) {
                upIdx++;
            } else if (upAuthBad[si]) {
                // A bad key or a rate limit won't get better with the next file: skip this service's rest.
                upFail += (int)j.names.size();
                j.names.clear();
                upIdx++;
            } else {
                const String first = j.names[0];
                bool merge = !j.single && j.names.size() > 1;
                String sendName = first;
                int took = 1;
                if (merge) {   // merged-w-<date>-<time>.csv, dated by the first file
                    int dash = first.indexOf('-');
                    sendName = String("merged-") + (j.svc == WDUP_WIGLE ? "w-" : "d-") + (dash > 0 ? first.substring(dash + 1) : first);
                    took = wdupMerge(j.names.data(), (int)j.names.size(), sendName, 12UL * 1024 * 1024);
                    if (took <= 0) { merge = false; sendName = first; took = 1; }
                }
                // "core-20261103-233215.csv" -> "core 2332": type plus HHMM, short enough to leave room for a reason.
                String shortName = first;
                int dash = shortName.indexOf('-');
                int dot = shortName.lastIndexOf('.');
                if (dash > 0 && dot > 4) shortName = shortName.substring(0, dash) + " " + shortName.substring(dot - 6, dot - 2);
                String tag = String(j.svc == WDUP_WIGLE ? "W " : "D ") + (merge ? String(took) + " files" : shortName);

                upUpdateUi();
                lv_label_set_text(upLogLabel, (String("#" HEX_CYAN " sending...# ") + tag).c_str());
                lv_timer_handler();   // paint before the upload blocks for a few seconds
                String msg;
                bool ok = wdupUpload(j.svc, sendName, msg, !merge);
                if (merge) wdupRemove(sendName);   // the temporary merged file
                if (ok) {
                    if (merge) for (int k = 0; k < took; k++) wdupMarkUploaded(j.svc, j.names[k]);
                    j.names.erase(j.names.begin(), j.names.begin() + took);
                    upOk += took;
                } else {
                    bool fatal = msg.indexOf("bad API") >= 0 || msg.indexOf("rate limit") >= 0;
                    if (fatal) upAuthBad[si] = true;
                    if (merge && !fatal) j.single = true;          // retry the files one at a time
                    else { j.names.erase(j.names.begin()); upFail++; }   // a lone file that failed stays pending
                }
                upLog(String(ok ? "#" HEX_GREEN " OK# " : "#" HEX_MAG " FAIL# ") + uiSafe(tag) + (ok ? "" : " " + uiSafe(msg)));
            }
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) { lastUi = millis(); upUpdateUi(); }
}

// ---------- Help app ----------
// A key list per app, so the keys don't have to be remembered or looked up in the README.

struct HelpPage { const char *title; const char *body; };
static const HelpPage HELP_PAGES[] = {
    {"GENERAL",
     "Wheel: move / adjust\nPress/Enter: open or OK\n1-9: pick a menu item\nBackspace: go back\nHold encoder at boot:\nopens Launcher"},
    {"WARDRIVE",
     "G start   S stop\nSpace toggles\nA scan mode:\nPASS300 / ACT100 / TABLE\n(active = sends probes)\nM mesh   E new session\nU upload (home Wi-Fi)\nWheel zooms the map"},
    {"WD CORE",
     "Collects from nodes\nG start   S stop\nWheel: scroll node list\nMAC: set it on a node\nHELD: waiting for GPS\nTag: W WarHog P Piglet\nB Biscuit, none = C5"},
    {"WD UPLOAD",
     "U or press: upload\nnew files to WiGLE and\nWDGWars. S cancels.\nKeys: Settings, UPLOAD\nKEYS, or text files in\n/loot: wigle_api_name\n.txt, wigle_api_token\n.txt, wdg_key.txt"},
    {"BLE SCAN",
     "Passive BLE scanner.\nFlags tracker makers\n(Apple Find My, Tile,\nSmartTag) as a hint.\nLogs to WiGLE CSV."},
    {"FOX HUNT",
     "Wheel: pick a device\nPress: lock on, track\nits signal on the radar\nBackspace: unlock, then\nback to the menu"},
    {"SUBGHZ VIEW",
     "Spectrum waterfall.\nB cycles the band:\n902-928, 433-435,\nwideband.\nEnergy detection only,\nnothing is sent."},
    {"MC CHAT",
     "Tabs: CHAT NODES DMS ME\nWheel: change tab\nPress: go in\nNODES: press = DM\nNODES: F fav, T filter\nME: press = advert\nBackspace: back a step\nThis app transmits."},
    {"SETTINGS",
     "Wheel selects; press\nedits.\nWI-FI: pick a network;\nknown ones auto-join\nfrom the menu.\nTHEME: pick from a list;\nthe Pager restarts.\nPOWER: off / sleep"},
};
static const int HELP_COUNT = sizeof(HELP_PAGES) / sizeof(HELP_PAGES[0]);

static lv_obj_t *helpScr, *helpHead, *helpList, *helpBody;
static int       helpSel = 0;

static void helpUpdateUi()
{
    String list;
    for (int i = 0; i < HELP_COUNT; i++) {
        list += String(i == helpSel ? "#" HEX_CYAN " > " : "#" HEX_DIM "   ") + HELP_PAGES[i].title + "#\n";
    }
    lv_label_set_text(helpList, list.c_str());
    lv_label_set_text_fmt(helpBody, "#" HEX_CYAN " %s#\n\n%s", HELP_PAGES[helpSel].title, HELP_PAGES[helpSel].body);
}

static void helpBuildUi()
{
    helpScr = themeNewScreen();
    themeAddBgLeft(helpScr);

    helpHead = lv_label_create(helpScr);
    lv_label_set_recolor(helpHead, true);
    lv_obj_set_style_text_font(helpHead, &lv_font_montserrat_20, 0);
    lv_obj_set_width(helpHead, COL_W);
    lv_obj_align(helpHead, LV_ALIGN_TOP_LEFT, 5, 4);
    lv_label_set_text(helpHead, "#" HEX_CYAN " HELP#  #" HEX_DIM " WHEEL = PAGE#");
    themeBar(helpScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(helpScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    helpList = lv_label_create(helpScr);
    lv_label_set_recolor(helpList, true);
    lv_obj_set_style_text_font(helpList, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(helpList, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(helpList, COL_W);
    lv_obj_align(helpList, LV_ALIGN_TOP_LEFT, 5, 40);

    themeDivider(helpScr);

    lv_obj_t *panel = lv_obj_create(helpScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    helpBody = lv_label_create(panel);
    lv_label_set_recolor(helpBody, true);
    lv_obj_set_style_text_font(helpBody, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(helpBody, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_size(helpBody, MAP_W - 16, MAP_H - 12);
    lv_obj_align(helpBody, LV_ALIGN_TOP_LEFT, 8, 6);
}

static void helpEnter()
{
    if (!helpScr) helpBuildUi();
    lv_screen_load(helpScr);
    helpUpdateUi();
}
static void helpLeave() {}
static bool helpBack() { return false; }
static void helpLoop(char c, int wheel, bool)
{
    int d = wheel + (c == 'j' ? 1 : (c == 'k' ? -1 : 0));
    if (d) { helpSel = ((helpSel + d) % HELP_COUNT + HELP_COUNT) % HELP_COUNT; helpUpdateUi(); }
}

// ---------- App registry: add a row here for each new function, and to a category below ----------

// Must stay in the same order as APPS[] below - used to build the category index lists without
// hardcoding positions twice.
enum AppIdx {
    APP_WARDRIVE, APP_BLE_SCAN, APP_FOX_HUNT, APP_ROGUE_AP, APP_SUBGHZ_VIEW,
    APP_WIFI_CHANS, APP_NFC_INSPECT, APP_NET_RECON, APP_PMKID_CAP, APP_MC_CHAT, APP_WD_CORE, APP_WD_UPLOAD, APP_SETTINGS, APP_HELP
};

static const App APPS[] = {
    {"WARDRIVE", "WI-FI + BLE + MESH LOGGER",
     "Logs Wi-Fi, BLE (with a tracker alert) and Meshtastic / MeshCore nodes with GPS positions to the SD card, over a live Denver map. CSVs upload to WiGLE and WDGWars.",
     wardriveEnter, wardriveLeave, wardriveLoop, wardriveBack},
    {"BLE SCAN", "PASSIVE BLE SCANNER",
     "Listens for BLE advertisements (never connects) and flags devices from makers known for trackers (Apple Find My, Tile, Samsung SmartTag) as a heuristic, not a confirmed match. Logs to WiGLE CSV.",
     bleEnter, bleLeave, bleLoop, bleBack},
    {"FOX HUNT", "SIGNAL LOCATOR",
     "Pick a Wi-Fi, BLE or mesh device from what's nearby, then track it on a radar: a spinning sweep (searching animation, not a real bearing) and a blip whose distance shows signal strength, plus a WARMER/COLDER trend and history. No audio beeper yet; visual only.",
     foxEnter, foxLeave, foxLoop, foxBack},
    {"ROGUE AP", "EVIL-TWIN DETECTOR",
     "Flags an SSID seen with mismatched security (open vs WEP vs WPA), and, with an optional trusted_aps.csv on the SD card, any trusted SSID appearing on an unrecognized BSSID. Passive only.",
     rogueEnter, rogueLeave, rogueLoop, rogueBack},
    {"SUBGHZ VIEW", "SIGNAL SPECTRUM",
     "Steps the SX1262 across 902-928 MHz, 433-435 MHz, or a 150-960 MHz wideband sweep (coarser resolution, and outside the board's matched ISM bands the antenna reads quieter than reality - a rough overview, not an accurate wideband measurement). Energy detection only - no demodulation, nothing transmitted. B switches band.",
     subghzEnter, subghzLeave, subghzLoop, subghzBack},
    {"WIFI CHANS", "CHANNEL ANALYZER",
     "Live per-channel view of 2.4 GHz: AP count, strongest signal and security mix (open/WEP/WPA2/WPA3), rebuilt every scan. Wheel selects a channel for its own detail line.",
     chanEnter, chanLeave, chanLoop, chanBack},
    {"NFC INSPECT", "TAG READER",
     "Reads an ISO14443-A tag's UID and guesses its type from the SAK byte (MIFARE Classic/Ultralight/NTAG/Type 4). Read-only - never writes, never reads sector data or keys.",
     nfcEnter, nfcLeave, nfcLoop, nfcBack},
    {"NET RECON", "HOST + PORT SCAN",
     "Joins a network from /loot/network.csv, ICMP-sweeps its /24 for live hosts, then TCP-scans 16 common ports with a banner grab on a selected host. Only for a network you're authorized to test - this app transmits.",
     netEnter, netLeave, netLoop, netBack},
    {"PMKID CAP", "HANDSHAKE CAPTURE",
     "Pick a nearby AP, then injects a single Auth + Association Request (standard WPA2-PSK/CCMP, re-sent a few times) to prompt its 4-way handshake, recording every beacon/EAPOL frame to a .pcap for hcxpcapngtool + hashcat. Only for an AP you own or are authorized to test.",
     pmkEnter, pmkLeave, pmkLoop, pmkBack},
    {"MC CHAT", "LORA MESH MESSAGING",
     "A real MeshCore node - not just a listener. Advertises itself and sends/receives plain chat on the shared public channel, which real MeshCore nodes nearby can see and reply to. Transmits.",
     mcEnter, mcLeave, mcLoop, mcBack},
    {"WD CORE", "COLLECT FROM C5 NODES",
     "Receives Wi-Fi/BLE sightings from up to 20 ESP32-C5 Wardriver nodes over ESP-NOW (ch 6, unencrypted), adds this Pager's GPS and writes one merged WiGLE CSV. Needs GPS + SD.",
     coreEnter, coreLeave, coreLoop, coreBack},
    {"WD UPLOAD", "WIGLE + WDGWARS",
     "Uploads finished wardrive, BLE and core CSVs to WiGLE and WDGWars over HTTPS, once each, using the Wi-Fi in /loot/network.csv. Put API keys in /loot text files; see the README.",
     upEnter, upLeave, upLoop, upBack},
    {"SETTINGS", "DISPLAY + WI-FI",
     "Screen brightness, screen timeout, and a basic Wi-Fi connect/disconnect using /loot/network.csv. Brightness and timeout are saved across reboots.",
     settingsEnter, settingsLeave, settingsLoop, settingsBack},
    {"HELP", "KEYS FOR EACH APP",
     "A page per app listing its keys and what the on-screen counters mean. Wheel switches pages.",
     helpEnter, helpLeave, helpLoop, helpBack},
};
static const int APP_COUNT = sizeof(APPS) / sizeof(APPS[0]);

// Main menu categories. To add a function to a category, add its AppIdx to the matching array.
static const int CAT_WIFI[]      = {APP_WARDRIVE, APP_WD_CORE, APP_WD_UPLOAD, APP_ROGUE_AP, APP_WIFI_CHANS, APP_NET_RECON, APP_PMKID_CAP};
static const int CAT_BLE_MESH[]  = {APP_BLE_SCAN, APP_FOX_HUNT, APP_MC_CHAT};
static const int CAT_RADIO_NFC[] = {APP_SUBGHZ_VIEW, APP_NFC_INSPECT};
static const int CAT_SETTINGS[]  = {APP_SETTINGS};
static const int CAT_HELP[]      = {APP_HELP};

static const MenuCategory CATEGORIES[] = {
    {"WI-FI", "WI-FI AUDIT TOOLS",
     "Wardriving, rogue AP detection, channel analysis, network recon and PMKID / handshake capture.",
     CAT_WIFI, sizeof(CAT_WIFI) / sizeof(CAT_WIFI[0])},
    {"BLE & MESH", "BLUETOOTH + LORA MESH",
     "BLE device scanning, cross-radio signal tracking, and a real MeshCore chat node.",
     CAT_BLE_MESH, sizeof(CAT_BLE_MESH) / sizeof(CAT_BLE_MESH[0])},
    {"RADIO & NFC", "SUB-GHZ + NFC",
     "Sub-GHz energy detection and NFC tag inspection.",
     CAT_RADIO_NFC, sizeof(CAT_RADIO_NFC) / sizeof(CAT_RADIO_NFC[0])},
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
    instance.setBrightness(settingsBrightness);

    showSplash();
    uint32_t splashStart = millis();

    buildUi();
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
    menuBuild(APPS, APP_COUNT, CATEGORIES, CATEGORY_COUNT);

    WiFi.mode(WIFI_STA);
    WiFi.disconnect();

    meshBegin();
    meshSetPaused(true);   // the radio only listens while Wardrive is running
    bleBegin();
    bleSetPaused(true);    // the BLE radio only listens while the BLE Scan app is running
    pmkBegin();
    mcnBegin();            // loads/creates the MeshCore node identity; doesn't touch the radio yet
    if (sdOk) settingsBackupNow();   // refresh the card's copy, including a MeshCore identity made just now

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

    if (scanning) handleScanResult();        // let a Wi-Fi scan finish even after leaving Wardrive
    if (foxScanning) foxHandleScanResult();  // same, for Fox Hunt's own scan
    if (rogueScanning) rogueHandleScanResult(); // same, for the Rogue AP detector's own scan
    if (chanScanning) chanHandleScanResult();   // same, for the Channel Analyzer's own scan
    if (pmkScanning) pmkHandleScanResult();     // same, for the PMKID capture app's target picker
    if (setWifiScanning) setWifiHandleScanResult(); // same, for Settings' Wi-Fi AP picker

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
            activeApp = -1;
            menuShow();
        }
    } else {
        APPS[activeApp].loop(c, wheel, press);
    }

    if (jumpToUpload && activeApp >= 0) {   // Wardrive's "home Wi-Fi" offer: switch to WD UPLOAD and start
        jumpToUpload = false;
        APPS[activeApp].leave();
        activeApp = APP_WD_UPLOAD;
        upAutoStart = true;
        APPS[activeApp].enter();
    }

    lv_timer_handler();
    delay(5);
}
