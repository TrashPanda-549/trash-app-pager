// Cops and Robbers detection signatures: Flock ALPR cameras ("cops") and Bluetooth card
// skimmers ("robbers"). Matching, scoring, confidence and CSV formatting.
// Portable C++11: no Arduino.h, no String, no board/SD/Wi-Fi APIs.
// All pointer inputs are null-safe.
#ifndef DETECT_SIGNATURES_H
#define DETECT_SIGNATURES_H

#include <stddef.h>

// ---- scores ----
static const int FLOCK_SCORE_OUI = 40;        // Wi-Fi BSSID in FLOCK_OUIS
static const int FLOCK_SCORE_SSID = 50;       // Flock SSID pattern
static const int FLOCK_SCORE_BLE_NAME = 40;   // BLE name prefix in FLOCK_BLE_NAMES
static const int SKIMMER_SCORE_NAME = 40;     // BLE name contains a SKIMMER_NAMES entry
static const int SKIMMER_SCORE_MAC = 50;      // MAC starts with a SKIMMER_MAC_PREFIXES entry
static const int DETECT_SCORE_THRESHOLD = 70; // "high" confidence at or above this

// ---- tables ----
static const size_t FLOCK_OUI_COUNT = 18;
static const size_t FLOCK_BLE_NAME_COUNT = 4;
static const size_t SKIMMER_NAME_COUNT = 8;
static const size_t SKIMMER_MAC_PREFIX_COUNT = 2;

// Wi-Fi OUIs, "AA:BB:CC" uppercase.
extern const char* const FLOCK_OUIS[FLOCK_OUI_COUNT];
// BLE advertised-name prefixes.
extern const char* const FLOCK_BLE_NAMES[FLOCK_BLE_NAME_COUNT];
// Bluetooth serial-module names seen in gas-pump skimmers (Bluetana research). Substring match.
extern const char* const SKIMMER_NAMES[SKIMMER_NAME_COUNT];
// MAC prefixes, "AA:BB:CC" uppercase.
extern const char* const SKIMMER_MAC_PREFIXES[SKIMMER_MAC_PREFIX_COUNT];

// ---- Flock ----
// Case-insensitive compare of the first 8 chars ("AA:BB:CC") of bssid.
bool flockOuiMatch(const char* bssid);

// "Flock", "Flock-"/"FLOCK-" prefix with total length 12, or "flocknet".
bool isFlockSSID(const char* ssid);

// Prefix match against FLOCK_BLE_NAMES (case-sensitive).
bool flockBleNameMatch(const char* name);

// OUI match +40, SSID match +50.
int flockWifiScore(const char* bssid, const char* ssid);

// BLE name-prefix match scores FLOCK_SCORE_BLE_NAME (40), otherwise 0.
int flockBleScore(const char* name);

// ---- skimmers ----
// Case-sensitive substring match against SKIMMER_NAMES.
bool skimmerNameMatch(const char* name);

// Case-insensitive compare of the first 8 chars ("AA:BB:CC") of mac.
bool skimmerMacMatch(const char* mac);

// Name +40, MAC prefix +50: name only 40 (low), MAC only 50 (low), both 90 (high).
int skimmerBleScore(const char* mac, const char* name);

// ---- shared ----
// Confidence label for a score: "high" when score >= DETECT_SCORE_THRESHOLD,
// "low" when 0 < score < threshold, "" (empty string, never NULL) when score <= 0.
const char* detectConfidence(int score);

// CSV output. Return bytes written excluding the NUL terminator.
// If the buffer is too small (or buf null / n == 0) nothing partial is left:
// buf[0] is set to '\0' when possible and 0 is returned.
// Rows end with "\n". Columns:
//   timestamp,mac,name,rssi,radio,score,confidence,lat,lon,type,source
// confidence is detectConfidence(score). lat/lon are preformatted strings and may be
// NULL or "" when there is no GPS fix (written as empty fields). type/source name the
// detector, e.g. "FLOCK"/"flock" or "SKIMMER"/"skimmer".
size_t detectCsvHeader(char* buf, size_t n);
size_t detectCsvRow(char* buf, size_t n, const char* timestamp, const char* mac,
                    const char* ssid_or_name, int rssi, const char* radio /*"wifi"|"ble"*/,
                    int score, const char* lat, const char* lon, const char* type,
                    const char* source);

#endif
