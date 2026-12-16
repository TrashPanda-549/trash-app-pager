#include "detect_signatures.h"

namespace {

char lower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }

size_t slen(const char* s) {
  size_t n = 0;
  while (s && s[n]) ++n;
  return n;
}

bool startsWith(const char* s, const char* prefix) {
  if (!s || !prefix) return false;
  while (*prefix) {
    if (*s != *prefix) return false;
    ++s;
    ++prefix;
  }
  return true;
}

bool contains(const char* s, const char* needle) {
  if (!s || !needle) return false;
  for (; *s; ++s) {
    if (startsWith(s, needle)) return true;
  }
  return false;
}

// Case-insensitive compare of the first 8 chars ("AA:BB:CC") against a table.
bool prefix8Match(const char* mac, const char* const* table, size_t count) {
  if (!mac || slen(mac) < 8) return false;
  for (size_t i = 0; i < count; ++i) {
    size_t k = 0;
    while (k < 8 && lower(mac[k]) == lower(table[i][k])) ++k;
    if (k == 8) return true;
  }
  return false;
}

bool equals(const char* a, const char* b) {
  if (!a || !b) return false;
  while (*a && *a == *b) {
    ++a;
    ++b;
  }
  return *a == *b;
}

// Bounded output writer; sets ok=false on overflow.
struct Out {
  char* buf;
  size_t cap;  // total capacity including NUL
  size_t len;
  bool ok;

  void put(char c) {
    if (len + 1 >= cap) {
      ok = false;
      return;
    }
    buf[len++] = c;
  }
  void puts(const char* s) {
    while (s && *s) put(*s++);
  }
  void putInt(int v) {
    char tmp[12];
    int i = 0;
    // use unsigned to handle INT_MIN
    unsigned int u = v < 0 ? 0u - (unsigned int)v : (unsigned int)v;
    do {
      tmp[i++] = (char)('0' + (u % 10));
      u /= 10;
    } while (u);
    if (v < 0) put('-');
    while (i) put(tmp[--i]);
  }
  // RFC 4180: quote if field has comma, quote, CR or LF; double embedded quotes.
  void putField(const char* s) {
    bool q = false;
    for (const char* p = s; p && *p; ++p) {
      if (*p == ',' || *p == '"' || *p == '\n' || *p == '\r') {
        q = true;
        break;
      }
    }
    if (!q) {
      puts(s);
      return;
    }
    put('"');
    for (const char* p = s; p && *p; ++p) {
      if (*p == '"') put('"');
      put(*p);
    }
    put('"');
  }
  size_t finish() {
    if (!ok) {
      buf[0] = '\0';
      return 0;
    }
    buf[len] = '\0';
    return len;
  }
};

}  // namespace

const char* const FLOCK_OUIS[FLOCK_OUI_COUNT] = {
    "B4:1E:52", "04:0D:84", "F0:82:C0", "1C:34:F1", "38:5B:44", "94:34:69",
    "B4:E3:F9", "E4:AA:EA", "70:C9:4E", "3C:91:80", "E0:4F:43", "EC:1B:BD", "3C:71:BF",
    "5C:93:A2", "82:6B:F2", "00:F4:8D", "64:6E:69", "58:00:E3"};

const char* const FLOCK_BLE_NAMES[FLOCK_BLE_NAME_COUNT] = {"Penguin-", "FS Ext Battery",
                                                           "FlockCam", "Pigvision"};

const char* const SKIMMER_NAMES[SKIMMER_NAME_COUNT] = {"HC-05", "HC-06", "HC-03", "RNBT-",
                                                       "HM-10", "CC41-A", "RN42", "JDY-"};

const char* const SKIMMER_MAC_PREFIXES[SKIMMER_MAC_PREFIX_COUNT] = {"00:06:66", "98:D3:31"};

bool flockOuiMatch(const char* bssid) {
  return prefix8Match(bssid, FLOCK_OUIS, FLOCK_OUI_COUNT);
}

bool isFlockSSID(const char* ssid) {
  if (!ssid) return false;
  if (equals(ssid, "Flock")) return true;
  if (startsWith(ssid, "Flock-") && slen(ssid) == 12) return true;  // Flock-XXXXXX
  if (startsWith(ssid, "FLOCK-") && slen(ssid) == 12) return true;
  if (equals(ssid, "flocknet")) return true;
  return false;
}

bool flockBleNameMatch(const char* name) {
  if (!name) return false;
  for (size_t i = 0; i < FLOCK_BLE_NAME_COUNT; ++i) {
    if (startsWith(name, FLOCK_BLE_NAMES[i])) return true;
  }
  return false;
}

int flockWifiScore(const char* bssid, const char* ssid) {
  int score = 0;
  if (flockOuiMatch(bssid)) score += FLOCK_SCORE_OUI;
  if (isFlockSSID(ssid)) score += FLOCK_SCORE_SSID;
  return score;
}

int flockBleScore(const char* name) {
  return flockBleNameMatch(name) ? FLOCK_SCORE_BLE_NAME : 0;
}

bool skimmerNameMatch(const char* name) {
  if (!name) return false;
  for (size_t i = 0; i < SKIMMER_NAME_COUNT; ++i) {
    if (contains(name, SKIMMER_NAMES[i])) return true;
  }
  return false;
}

bool skimmerMacMatch(const char* mac) {
  return prefix8Match(mac, SKIMMER_MAC_PREFIXES, SKIMMER_MAC_PREFIX_COUNT);
}

int skimmerBleScore(const char* mac, const char* name) {
  int score = 0;
  if (skimmerNameMatch(name)) score += SKIMMER_SCORE_NAME;
  if (skimmerMacMatch(mac)) score += SKIMMER_SCORE_MAC;
  return score;
}

const char* detectConfidence(int score) {
  if (score >= DETECT_SCORE_THRESHOLD) return "high";
  if (score > 0) return "low";
  return "";
}

size_t detectCsvHeader(char* buf, size_t n) {
  if (!buf || n == 0) return 0;
  Out o = {buf, n, 0, true};
  o.puts("timestamp,mac,name,rssi,radio,score,confidence,lat,lon,type,source\n");
  return o.finish();
}

size_t detectCsvRow(char* buf, size_t n, const char* timestamp, const char* mac,
                    const char* ssid_or_name, int rssi, const char* radio, int score,
                    const char* lat, const char* lon, const char* type, const char* source) {
  if (!buf || n == 0) return 0;
  Out o = {buf, n, 0, true};
  o.putField(timestamp);
  o.put(',');
  o.putField(mac);
  o.put(',');
  o.putField(ssid_or_name);
  o.put(',');
  o.putInt(rssi);
  o.put(',');
  o.putField(radio);
  o.put(',');
  o.putInt(score);
  o.put(',');
  o.puts(detectConfidence(score));
  o.put(',');
  o.putField(lat);
  o.put(',');
  o.putField(lon);
  o.put(',');
  o.putField(type);
  o.put(',');
  o.putField(source);
  o.put('\n');
  return o.finish();
}
