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

// Every MAC prefix either detector matches. Sources: IEEE OUI registry (Flock Safety B4:1E:52,
// Axon 00:25:DF, CradlePoint 00:30:44 / 00:E0:1C); Flock camera radio prefixes from the
// MIT-licensed flock-you project and DeFlock field research; skimmer prefixes from the
// cops-and-robbers repo. The chip prefixes belong to module makers (Espressif, LiteON, ...), so
// unrelated devices share them.
static const unsigned V_ = SIG_FLOCK_VENDOR, C_ = SIG_FLOCK_COPS, F_ = SIG_FLOCK_FIELD;
const SigOui SIG_OUIS[] = {
    // Flock Safety's own registered prefix
    {{0xB4, 0x1E, 0x52}, V_ | C_},
    // Flock camera radio prefixes on both detectors' lists
    {{0xE4, 0xAA, 0xEA}, C_ | F_}, {{0x70, 0xC9, 0x4E}, C_ | F_}, {{0x3C, 0x91, 0x80}, C_ | F_},
    {{0xE0, 0x4F, 0x43}, C_ | F_}, {{0xEC, 0x1B, 0xBD}, C_ | F_}, {{0x3C, 0x71, 0xBF}, C_ | F_},
    {{0x5C, 0x93, 0xA2}, C_ | F_}, {{0x82, 0x6B, 0xF2}, C_ | F_}, {{0x00, 0xF4, 0x8D}, C_ | F_},
    {{0x64, 0x6E, 0x69}, C_ | F_}, {{0x58, 0x00, 0xE3}, C_ | F_},
    // only on the COPS+ROBBERS list
    {{0x04, 0x0D, 0x84}, C_}, {{0xF0, 0x82, 0xC0}, C_}, {{0x1C, 0x34, 0xF1}, C_},
    {{0x38, 0x5B, 0x44}, C_}, {{0x94, 0x34, 0x69}, C_}, {{0xB4, 0xE3, 0xF9}, C_},
    // only on the Surv Scan field-research list
    {{0xD8, 0xF3, 0xBC}, F_}, {{0x80, 0x30, 0x49}, F_}, {{0xB8, 0x35, 0x32}, F_}, {{0x14, 0x5A, 0xFC}, F_},
    {{0x74, 0x4C, 0xA1}, F_}, {{0x08, 0x3A, 0x88}, F_}, {{0x9C, 0x2F, 0x9D}, F_}, {{0xC0, 0x35, 0x32}, F_},
    {{0x94, 0x08, 0x53}, F_}, {{0xF4, 0x6A, 0xDD}, F_}, {{0xE0, 0x0A, 0xF6}, F_}, {{0x24, 0xB2, 0xB9}, F_},
    {{0xD0, 0x39, 0x57}, F_}, {{0xE8, 0xD0, 0xFC}, F_}, {{0xB8, 0x1E, 0xA4}, F_}, {{0x70, 0x08, 0x94}, F_},
    {{0x58, 0x8E, 0x81}, F_}, {{0x90, 0x35, 0xEA}, F_}, {{0x48, 0x27, 0xEA}, F_}, {{0xA4, 0xCF, 0x12}, F_},
    {{0x14, 0xB5, 0xCD}, F_}, {{0x00, 0x03, 0x7F}, F_},
    // other surveillance gear
    {{0x00, 0x25, 0xDF}, SIG_AXON},
    {{0x00, 0x30, 0x44}, SIG_CRADLE}, {{0x00, 0xE0, 0x1C}, SIG_CRADLE},
    // card-skimmer Bluetooth modules
    {{0x00, 0x06, 0x66}, SIG_SKIMMER_MAC}, {{0x98, 0xD3, 0x31}, SIG_SKIMMER_MAC},
};
const size_t SIG_OUI_COUNT = sizeof(SIG_OUIS) / sizeof(SIG_OUIS[0]);

const SigName SKIMMER_NAME_SIGS[] = {
    {"HC-05", SIG_SKIM_COPS | SIG_SKIM_SURV_PREFIX},
    {"HC-06", SIG_SKIM_COPS | SIG_SKIM_SURV_PREFIX},
    {"HC-03", SIG_SKIM_COPS | SIG_SKIM_SURV_EXACT},
    {"CC41-A", SIG_SKIM_COPS | SIG_SKIM_SURV_EXACT},
    {"JDY-", SIG_SKIM_COPS | SIG_SKIM_SURV_PREFIX},
    {"RNBT-", SIG_SKIM_COPS},
    {"HM-10", SIG_SKIM_COPS},
    {"RN42", SIG_SKIM_COPS},
    {"HC-08", SIG_SKIM_SURV_EXACT},
    {"HC-09", SIG_SKIM_SURV_EXACT},
    {"HC-42", SIG_SKIM_SURV_EXACT},
    {"HMSoft", SIG_SKIM_SURV_EXACT},
    {"BT05", SIG_SKIM_SURV_EXACT},
    {"BT04-A", SIG_SKIM_SURV_EXACT},
    {"MLT-BT05", SIG_SKIM_SURV_EXACT},
    {"AT-09", SIG_SKIM_SURV_EXACT},
    {"SPP-CA", SIG_SKIM_SURV_EXACT},
    {"linvor", SIG_SKIM_SURV_EXACT},
};
const size_t SKIMMER_NAME_SIG_COUNT = sizeof(SKIMMER_NAME_SIGS) / sizeof(SKIMMER_NAME_SIGS[0]);

const char* const FLOCK_BLE_NAMES[FLOCK_BLE_NAME_COUNT] = {"Penguin-", "FS Ext Battery",
                                                           "FlockCam", "Pigvision"};

bool sigOuiMatch(const unsigned char* mac, unsigned use) {
  if (!mac) return false;
  for (size_t i = 0; i < SIG_OUI_COUNT; ++i) {
    const SigOui& o = SIG_OUIS[i];
    if ((o.use & use) && mac[0] == o.b[0] && mac[1] == o.b[1] && mac[2] == o.b[2]) return true;
  }
  return false;
}

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  c = lower(c);
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool sigOuiMatchStr(const char* mac, unsigned use) {
  if (!mac || slen(mac) < 8 || mac[2] != ':' || mac[5] != ':') return false;
  unsigned char b[3];
  for (int i = 0; i < 3; ++i) {
    int hi = hexNibble(mac[i * 3]), lo = hexNibble(mac[i * 3 + 1]);
    if (hi < 0 || lo < 0) return false;
    b[i] = (unsigned char)(hi * 16 + lo);
  }
  return sigOuiMatch(b, use);
}

size_t sigOuiCount(unsigned use) {
  size_t n = 0;
  for (size_t i = 0; i < SIG_OUI_COUNT; ++i)
    if (SIG_OUIS[i].use & use) ++n;
  return n;
}

size_t sigNameCount(unsigned use) {
  size_t n = 0;
  for (size_t i = 0; i < SKIMMER_NAME_SIG_COUNT; ++i)
    if (SKIMMER_NAME_SIGS[i].use & use) ++n;
  return n;
}

bool flockOuiMatch(const char* bssid) {
  return sigOuiMatchStr(bssid, SIG_FLOCK_COPS);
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
  for (size_t i = 0; i < SKIMMER_NAME_SIG_COUNT; ++i) {
    if ((SKIMMER_NAME_SIGS[i].use & SIG_SKIM_COPS) && contains(name, SKIMMER_NAME_SIGS[i].name)) return true;
  }
  return false;
}

bool skimmerMacMatch(const char* mac) {
  return sigOuiMatchStr(mac, SIG_SKIMMER_MAC);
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
