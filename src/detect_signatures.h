// Cops and Robbers detection signatures: Flock ALPR cameras ("cops") and Bluetooth card
// skimmers ("robbers"). Matching, scoring, confidence and CSV formatting. Also the home of the
// MAC-prefix and skimmer-name tables shared with Surv Scan (survsig.h).
// Portable C++11: no Arduino.h, no String, no board/SD/Wi-Fi APIs.
// All pointer inputs are null-safe.
#ifndef DETECT_SIGNATURES_H
#define DETECT_SIGNATURES_H

#include <stddef.h>

// ---- scores ----
static const int FLOCK_SCORE_OUI = 40;        // Wi-Fi BSSID with a SIG_FLOCK_COPS prefix
static const int FLOCK_SCORE_SSID = 50;       // Flock SSID pattern
static const int FLOCK_SCORE_BLE_NAME = 40;   // BLE name prefix in FLOCK_BLE_NAMES
static const int SKIMMER_SCORE_NAME = 40;     // BLE name contains a SIG_SKIM_COPS name
static const int SKIMMER_SCORE_MAC = 50;      // MAC starts with a SIG_SKIMMER_MAC prefix
static const int DETECT_SCORE_THRESHOLD = 70; // "high" confidence at or above this

// ---- shared signature tables (COPS+ROBBERS and Surv Scan) ----
// The one list of surveillance / skimmer MAC prefixes and skimmer module names in the firmware.
// Each entry says which detector uses it and how (the SIG_* bits), so both apps read the same
// table and keep their own, separately tested matching rules. To let the other app use an entry,
// add its bit here; nothing else needs to change. survsig.h (Surv Scan) reads these too.
enum SigOuiUse {
  SIG_FLOCK_VENDOR = 1 << 0,  // IEEE-registered to Flock Safety (Surv Scan: HIGH on any frame)
  SIG_FLOCK_COPS = 1 << 1,    // COPS+ROBBERS Flock OUI list (flockOuiMatch, +40)
  SIG_FLOCK_FIELD = 1 << 2,   // Surv Scan field-research chip prefixes (wildcard probes only, LOW)
  SIG_AXON = 1 << 3,          // Axon Enterprise (Surv Scan)
  SIG_CRADLE = 1 << 4,        // CradlePoint (Surv Scan, access points only)
  SIG_SKIMMER_MAC = 1 << 5,   // COPS+ROBBERS skimmer MAC prefix (skimmerMacMatch, +50)
};

struct SigOui {
  unsigned char b[3];  // first three MAC bytes, most significant first
  unsigned char use;   // SigOuiUse bits
};

enum SigNameUse {
  SIG_SKIM_COPS = 1 << 0,         // COPS+ROBBERS: case-sensitive substring (skimmerNameMatch)
  SIG_SKIM_SURV_EXACT = 1 << 1,   // Surv Scan: whole name, case-insensitive
  SIG_SKIM_SURV_PREFIX = 1 << 2,  // Surv Scan: name starts with it, case-insensitive
};

struct SigName {
  const char* name;
  unsigned char use;  // SigNameUse bits
};

extern const SigOui SIG_OUIS[];
extern const size_t SIG_OUI_COUNT;
// Bluetooth serial-module names seen in card skimmers (Bluetana research, SparkFun teardown).
extern const SigName SKIMMER_NAME_SIGS[];
extern const size_t SKIMMER_NAME_SIG_COUNT;

// True when the first three bytes of mac match a SIG_OUIS entry carrying any of the use bits.
bool sigOuiMatch(const unsigned char* mac, unsigned use);
// The same for a "AA:BB:CC..." string (case-insensitive; needs at least 8 chars).
bool sigOuiMatchStr(const char* mac, unsigned use);
// How many SIG_OUIS / SKIMMER_NAME_SIGS entries carry any of the use bits.
size_t sigOuiCount(unsigned use);
size_t sigNameCount(unsigned use);

// COPS+ROBBERS sizes, kept for reference and the tests.
static const size_t FLOCK_OUI_COUNT = 18;          // SIG_OUIS entries with SIG_FLOCK_COPS
static const size_t SKIMMER_NAME_COUNT = 8;        // SKIMMER_NAME_SIGS entries with SIG_SKIM_COPS
static const size_t SKIMMER_MAC_PREFIX_COUNT = 2;  // SIG_OUIS entries with SIG_SKIMMER_MAC
static const size_t FLOCK_BLE_NAME_COUNT = 4;

// BLE advertised-name prefixes (COPS+ROBBERS).
extern const char* const FLOCK_BLE_NAMES[FLOCK_BLE_NAME_COUNT];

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
// Case-sensitive substring match against the SIG_SKIM_COPS entries of SKIMMER_NAME_SIGS.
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
