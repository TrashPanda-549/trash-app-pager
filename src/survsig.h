// Pure helpers for the Surv Scan app: signature tables and matching for surveillance gear and card
// skimmers, plus a small 802.11 management-frame parser. No Arduino or radio dependency, so it is
// unit-tested on a PC (see tests/). Used by survsniff.cpp and app_survscan.cpp.
//
// Everything here works from what a device broadcasts by itself (a MAC prefix, an SSID, a BLE name or
// company ID). A match means "worth a look", never proof: prefixes are shared with unrelated products
// and names can be changed. Each match carries a confidence so the app can say how much to trust it.
//
// Sources: IEEE OUI registry (Axon 00:25:DF, CradlePoint 00:30:44 / 00:E0:1C, Flock Safety B4:1E:52);
// Flock probe-request prefixes, BLE names and the 0x09C8 company ID from the MIT-licensed flock-you
// project (colonelpanichacks, with @NitekryDPaul / DeFlockJoplin field research); skimmer module names
// from SparkFun's gas pump skimmer teardown and the UCSD "Bluetana" study.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

enum SurvCat : uint8_t { SV_NONE = 0, SV_AXON, SV_FLOCK, SV_CRADLE, SV_SKIMMER, SV_CAT_COUNT };
enum SurvConf : uint8_t { SC_NONE = 0, SC_LOW = 1, SC_MED = 2, SC_HIGH = 3 };

struct SurvHit {
    SurvCat     cat;
    SurvConf    conf;
    const char *why;      // short reason, shown on the detail panel and written to the log
};

static inline const char *survCatName(SurvCat c)
{
    switch (c) {
    case SV_AXON:    return "AXON";
    case SV_FLOCK:   return "FLOCK";
    case SV_CRADLE:  return "CRADLEPT";
    case SV_SKIMMER: return "SKIMMER?";
    default:         return "";
    }
}

static inline const char *survConfName(SurvConf c)
{
    return c == SC_HIGH ? "HIGH" : (c == SC_MED ? "MED" : (c == SC_LOW ? "LOW" : ""));
}

// ---------- small string helpers (ASCII, case-insensitive) ----------

static inline char survLower(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static inline bool survEqCI(const char *a, const char *b)
{
    while (*a && *b) { if (survLower(*a) != survLower(*b)) return false; a++; b++; }
    return *a == *b;
}

static inline bool survPrefixCI(const char *s, const char *prefix)
{
    while (*prefix) { if (survLower(*s) != survLower(*prefix)) return false; s++; prefix++; }
    return true;
}

static inline bool survContainsCI(const char *s, const char *needle)
{
    if (!*needle) return true;
    for (; *s; s++) if (survPrefixCI(s, needle)) return true;
    return false;
}

static inline bool survIsDigit(char c) { return c >= '0' && c <= '9'; }

static inline bool survAllDigits(const char *s, int n)
{
    for (int i = 0; i < n; i++) if (!survIsDigit(s[i])) return false;
    return true;
}

// ---------- MAC prefix tables (first three bytes, most significant byte first) ----------

struct SurvOui { uint8_t b[3]; };

static const SurvOui SURV_OUI_AXON[]   = {{{0x00, 0x25, 0xDF}}};                         // Axon Enterprise
static const SurvOui SURV_OUI_CRADLE[] = {{{0x00, 0x30, 0x44}}, {{0x00, 0xE0, 0x1C}}};   // CradlePoint
static const SurvOui SURV_OUI_FLOCK_OWN[] = {{{0xB4, 0x1E, 0x52}}};                      // Flock Safety

// Prefixes field researchers have tied to Flock cameras' Wi-Fi radios. These belong to the chip and
// module makers (Espressif, LiteON, Qualcomm and others), so plenty of unrelated devices share them.
// They only count for much when the device is also sending wildcard probe requests, as the cameras do.
static const SurvOui SURV_OUI_FLOCK_FIELD[] = {
    {{0x70, 0xC9, 0x4E}}, {{0x3C, 0x91, 0x80}}, {{0xD8, 0xF3, 0xBC}}, {{0x80, 0x30, 0x49}},
    {{0xB8, 0x35, 0x32}}, {{0x14, 0x5A, 0xFC}}, {{0x74, 0x4C, 0xA1}}, {{0x08, 0x3A, 0x88}},
    {{0x9C, 0x2F, 0x9D}}, {{0xC0, 0x35, 0x32}}, {{0x94, 0x08, 0x53}}, {{0xE4, 0xAA, 0xEA}},
    {{0xF4, 0x6A, 0xDD}}, {{0xE0, 0x0A, 0xF6}}, {{0x24, 0xB2, 0xB9}}, {{0x00, 0xF4, 0x8D}},
    {{0xD0, 0x39, 0x57}}, {{0xE8, 0xD0, 0xFC}}, {{0xE0, 0x4F, 0x43}}, {{0xB8, 0x1E, 0xA4}},
    {{0x70, 0x08, 0x94}}, {{0x58, 0x8E, 0x81}}, {{0xEC, 0x1B, 0xBD}}, {{0x3C, 0x71, 0xBF}},
    {{0x58, 0x00, 0xE3}}, {{0x90, 0x35, 0xEA}}, {{0x5C, 0x93, 0xA2}}, {{0x64, 0x6E, 0x69}},
    {{0x48, 0x27, 0xEA}}, {{0xA4, 0xCF, 0x12}}, {{0x14, 0xB5, 0xCD}}, {{0x82, 0x6B, 0xF2}},
    {{0x00, 0x03, 0x7F}},
};

template <size_t N>
static inline bool survOuiIn(const uint8_t *mac, const SurvOui (&table)[N])
{
    for (size_t i = 0; i < N; i++)
        if (mac[0] == table[i].b[0] && mac[1] == table[i].b[1] && mac[2] == table[i].b[2]) return true;
    return false;
}

// Bluetooth SIG company ID seen in the manufacturer data of Flock's battery packs.
static const uint16_t SURV_BLE_COMPANY_FLOCK = 0x09C8;

// ---------- name / SSID matching ----------

// "Penguin-" followed by exactly ten digits, or a bare ten-digit serial: Flock battery-pack names.
static inline bool survIsPenguinName(const char *n)
{
    size_t len = strlen(n);
    if (len == 18 && survPrefixCI(n, "penguin-") && survAllDigits(n + 8, 10)) return true;
    return len == 10 && survAllDigits(n, 10);
}

// Default names of the cheap serial Bluetooth modules that have turned up inside card skimmers. The
// same modules sit in countless hobby projects, scales and OBD dongles, so this is only ever a hint.
static inline bool survIsSkimmerModuleName(const char *n)
{
    static const char *const EXACT[] = {
        "HC-03", "HC-05", "HC-06", "HC-08", "HC-09", "HC-42", "HMSoft", "BT05", "BT04-A",
        "MLT-BT05", "CC41-A", "AT-09", "SPP-CA", "linvor",
    };
    for (size_t i = 0; i < sizeof(EXACT) / sizeof(EXACT[0]); i++) if (survEqCI(n, EXACT[i])) return true;
    return survPrefixCI(n, "JDY-") || survPrefixCI(n, "HC-05") || survPrefixCI(n, "HC-06");
}

// Cradlepoint routers ship with an SSID of the model name, a dash and three hex digits of the MAC,
// for example "IBR900-a1b" or "R1900-3fe". Matched loosely: a known model prefix, then digits,
// optional letters, a dash, and exactly three hex characters.
static inline bool survIsCradleSsid(const char *s)
{
    static const char *const MODEL[] = {"IBR", "AER", "CBA", "MBR", "CBR", "R", "E", "W"};
    for (size_t i = 0; i < sizeof(MODEL) / sizeof(MODEL[0]); i++) {
        size_t pl = strlen(MODEL[i]);
        if (strncmp(s, MODEL[i], pl) != 0) continue;
        const char *p = s + pl;
        int digits = 0;
        while (survIsDigit(*p)) { p++; digits++; }
        if (digits < 3 || digits > 4) continue;
        int letters = 0;
        while (((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')) && letters < 3) { p++; letters++; }
        if (*p != '-') continue;
        p++;
        int hex = 0;
        while ((survIsDigit(*p) || (survLower(*p) >= 'a' && survLower(*p) <= 'f'))) { p++; hex++; }
        if (hex == 3 && *p == 0) return true;
    }
    return false;
}

// ---------- classifiers ----------

static inline SurvHit survMiss() { SurvHit h = {SV_NONE, SC_NONE, ""}; return h; }
static inline SurvHit survMake(SurvCat c, SurvConf f, const char *why) { SurvHit h = {c, f, why}; return h; }

// A BLE advertisement. `mac` is most-significant byte first (as printed), `name` may be empty and
// `company` is the manufacturer-data company ID or 0.
static inline SurvHit survClassifyBle(const uint8_t *mac, const char *name, uint16_t company)
{
    if (survOuiIn(mac, SURV_OUI_AXON))      return survMake(SV_AXON, SC_HIGH, "Axon MAC prefix");
    if (survOuiIn(mac, SURV_OUI_FLOCK_OWN)) return survMake(SV_FLOCK, SC_HIGH, "Flock MAC prefix");

    if (name[0]) {
        if (survPrefixCI(name, "penguin") && survIsPenguinName(name))
            return survMake(SV_FLOCK, SC_HIGH, "Flock battery name");
        if (survEqCI(name, "FS Ext Battery"))  return survMake(SV_FLOCK, SC_HIGH, "Flock battery name");
        if (survPrefixCI(name, "Flock"))       return survMake(SV_FLOCK, SC_MED, "name starts Flock");
        if (survPrefixCI(name, "Pigvision"))   return survMake(SV_FLOCK, SC_MED, "Pigvision name");
        if (survPrefixCI(name, "Axon"))        return survMake(SV_AXON, SC_MED, "name starts Axon");
        if (survIsSkimmerModuleName(name))     return survMake(SV_SKIMMER, SC_LOW, "serial module name");
    }
    if (company == SURV_BLE_COMPANY_FLOCK)     return survMake(SV_FLOCK, SC_MED, "Flock battery maker ID");
    if (name[0] && survIsPenguinName(name))    return survMake(SV_FLOCK, SC_LOW, "10-digit serial name");
    return survMiss();
}

// 802.11 management subtypes this module reads.
static const uint8_t SURV_SUB_PROBE_REQ  = 4;
static const uint8_t SURV_SUB_PROBE_RESP = 5;
static const uint8_t SURV_SUB_BEACON     = 8;

// A Wi-Fi management frame's transmitter MAC and SSID. `ssid` is "" for a hidden network or a
// wildcard probe request.
static inline SurvHit survClassifyWifi(const uint8_t *mac, const char *ssid, uint8_t subtype)
{
    bool ap = subtype == SURV_SUB_BEACON || subtype == SURV_SUB_PROBE_RESP;

    if (survOuiIn(mac, SURV_OUI_AXON))      return survMake(SV_AXON, SC_HIGH, "Axon MAC prefix");
    if (survOuiIn(mac, SURV_OUI_FLOCK_OWN)) return survMake(SV_FLOCK, SC_HIGH, "Flock MAC prefix");
    if (ap && survOuiIn(mac, SURV_OUI_CRADLE)) return survMake(SV_CRADLE, SC_HIGH, "Cradlepoint MAC prefix");

    if (ap && ssid[0]) {
        if (survPrefixCI(ssid, "Flock-"))         return survMake(SV_FLOCK, SC_HIGH, "Flock setup SSID");
        if (survEqCI(ssid, "FS Ext Battery"))     return survMake(SV_FLOCK, SC_HIGH, "Flock battery SSID");
        if (survPrefixCI(ssid, "Penguin-"))       return survMake(SV_FLOCK, SC_MED, "Penguin SSID");
        if (survPrefixCI(ssid, "Pigvision"))      return survMake(SV_FLOCK, SC_MED, "Pigvision SSID");
        if (survPrefixCI(ssid, "Flock"))          return survMake(SV_FLOCK, SC_MED, "SSID starts Flock");
        if (survPrefixCI(ssid, "Axon"))           return survMake(SV_AXON, SC_MED, "SSID starts Axon");
        if (survIsCradleSsid(ssid))               return survMake(SV_CRADLE, SC_MED, "Cradlepoint-style SSID");
    }

    // The shared chip prefixes. The cameras show up as clients sending wildcard probe requests, so an
    // access point on one of these prefixes (a smart plug in setup mode, say) or a device probing for
    // a named network is not reported at all. One probe is weak evidence; survSteadyProber() below is what lets
    // the app raise it.
    if (subtype == SURV_SUB_PROBE_REQ && !ssid[0] && survOuiIn(mac, SURV_OUI_FLOCK_FIELD))
        return survMake(SV_FLOCK, SC_LOW, "wildcard probe + prefix");
    return survMiss();
}

// Flock cameras send wildcard probe requests several times a second, all day. A phone or gadget on
// the same chip prefix probes in short bursts and goes quiet. Given how many wildcard probes were
// heard from one MAC and over how long, says whether it looks like the steady kind. The thresholds
// allow for a hopping receiver that is only on the sender's channel a fraction of the time.
static const uint32_t SURV_STEADY_MIN_PROBES  = 10;
static const uint32_t SURV_STEADY_MIN_SPAN_MS = 20000;
static const uint32_t SURV_STEADY_MAX_GAP_MS  = 5000;    // average spacing no worse than this

static inline bool survSteadyProber(uint32_t probes, uint32_t spanMs)
{
    if (probes < SURV_STEADY_MIN_PROBES || spanMs < SURV_STEADY_MIN_SPAN_MS) return false;
    return spanMs / probes <= SURV_STEADY_MAX_GAP_MS;
}

// ---------- frame parser ----------

struct SurvFrame {
    uint8_t mac[6];       // addr2: the transmitter
    char    ssid[33];     // "" when hidden, wildcard or unreadable
    uint8_t subtype;      // SURV_SUB_*
};

// Reads a raw 802.11 frame (from the MAC header onward). Returns true and fills `out` for a beacon,
// probe response or probe request; false for anything else. A malformed SSID element leaves the SSID
// empty instead of rejecting the frame, so the transmitter MAC is still usable.
static inline bool survMgmtParse(const uint8_t *p, size_t len, SurvFrame &out)
{
    if (len < 24) return false;
    uint8_t type    = (p[0] >> 2) & 0x3;
    uint8_t subtype = (p[0] >> 4) & 0xF;
    if (type != 0) return false;
    if (subtype != SURV_SUB_PROBE_REQ && subtype != SURV_SUB_PROBE_RESP && subtype != SURV_SUB_BEACON) return false;

    memcpy(out.mac, p + 10, 6);
    out.ssid[0] = 0;
    out.subtype = subtype;

    // Tagged parameters follow the 24-byte header directly in a probe request, and after 12 bytes of
    // fixed fields (timestamp, interval, capability) in a beacon or probe response.
    size_t tag = subtype == SURV_SUB_PROBE_REQ ? 24 : 36;
    if (len >= tag + 2 && p[tag] == 0) {
        uint8_t slen = p[tag + 1];
        if (slen <= 32 && tag + 2 + slen <= len) {
            memcpy(out.ssid, p + tag + 2, slen);
            out.ssid[slen] = 0;
            // An SSID with an embedded NUL or control byte is not text we can match or show.
            for (uint8_t i = 0; i < slen; i++) {
                if ((uint8_t)out.ssid[i] < 0x20) { out.ssid[0] = 0; break; }
            }
        }
    }
    return true;
}
