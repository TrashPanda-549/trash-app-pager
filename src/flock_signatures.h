// Flock ALPR signature matching, scoring and CSV formatting.
// Portable C++11: no Arduino.h, no String, no board/SD/Wi-Fi APIs.
// All pointer inputs are null-safe.
#ifndef FLOCK_SIGNATURES_H
#define FLOCK_SIGNATURES_H

#include <stddef.h>

static const int FLOCK_SCORE_OUI = 40;
static const int FLOCK_SCORE_SSID = 50;
static const int FLOCK_SCORE_BLE_NAME = 40;
static const int FLOCK_SCORE_THRESHOLD = 70;

static const size_t FLOCK_OUI_COUNT = 17;
static const size_t FLOCK_BLE_NAME_COUNT = 4;

// Wi-Fi OUIs, "AA:BB:CC" uppercase.
extern const char* const FLOCK_OUIS[FLOCK_OUI_COUNT];
// BLE advertised-name prefixes.
extern const char* const FLOCK_BLE_NAMES[FLOCK_BLE_NAME_COUNT];

// Case-insensitive compare of the first 8 chars ("AA:BB:CC") of bssid.
bool flockOuiMatch(const char* bssid);

// "Flock", "Flock-"/"FLOCK-" prefix with total length 12, or "flocknet".
bool isFlockSSID(const char* ssid);

// Prefix match against FLOCK_BLE_NAMES (case-sensitive).
bool flockBleNameMatch(const char* name);

// OUI match +40, SSID match +50. Detection when score >= FLOCK_SCORE_THRESHOLD.
int flockWifiScore(const char* bssid, const char* ssid);

// BLE name-prefix match scores FLOCK_SCORE_BLE_NAME (40), otherwise 0.
// A name match alone stays below the threshold, so it logs as "low".
int flockBleScore(const char* name);

// Confidence label for a score: "high" when score >= FLOCK_SCORE_THRESHOLD,
// "low" when 0 < score < threshold, "" (empty string, never NULL) when score <= 0.
// OUI-only (40), SSID-only (50) and BLE-name-only (40) are "low"; OUI+SSID (90) "high".
const char* flockConfidence(int score);

// CSV output. Return bytes written excluding the NUL terminator.
// If the buffer is too small (or buf null / n == 0) nothing partial is left:
// buf[0] is set to '\0' when possible and 0 is returned.
// Rows end with "\n". Columns:
//   timestamp,mac,name,rssi,radio,score,confidence,lat,lon,type,source
// confidence is flockConfidence(score). lat/lon are preformatted strings and may be
// NULL or "" when there is no GPS fix (written as empty fields).
size_t flockCsvHeader(char* buf, size_t n);
size_t flockCsvRow(char* buf, size_t n, const char* timestamp, const char* bssid,
                   const char* ssid_or_name, int rssi, const char* radio /*"wifi"|"ble"*/,
                   int score, const char* lat, const char* lon);

#endif
