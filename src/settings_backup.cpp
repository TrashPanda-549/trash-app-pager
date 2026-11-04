#include "settings_backup.h"
#include <SD.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <vector>

static const char *PATH = "/loot/settings.bak";
static const char *TMP  = "/loot/settings.tmp";

// Only the app's own namespaces: never the Wi-Fi driver's calibration data.
static bool wanted(const char *ns)
{
    return !strcmp(ns, "settings") || !strcmp(ns, "meshcore") || !strcmp(ns, "wdup") || !strcmp(ns, "wd");
}

struct Entry { char ns[16]; char key[16]; nvs_type_t type; };

static std::vector<Entry> listEntries()
{
    std::vector<Entry> out;
    nvs_iterator_t it = nullptr;
    esp_err_t e = nvs_entry_find("nvs", nullptr, NVS_TYPE_ANY, &it);
    while (e == ESP_OK && it) {
        nvs_entry_info_t info;
        nvs_entry_info(it, &info);
        if (wanted(info.namespace_name)) {
            Entry en;
            snprintf(en.ns, sizeof(en.ns), "%s", info.namespace_name);
            snprintf(en.key, sizeof(en.key), "%s", info.key);
            en.type = info.type;
            out.push_back(en);
        }
        e = nvs_entry_next(&it);
    }
    if (it) nvs_release_iterator(it);
    return out;
}

static String toHex(const uint8_t *d, size_t n)
{
    static const char *H = "0123456789abcdef";
    String s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) { s += H[d[i] >> 4]; s += H[d[i] & 15]; }
    return s;
}

static int hexVal(char c) { return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1)); }

static bool fromHex(const String &s, std::vector<uint8_t> &out)
{
    out.clear();
    if (s.length() & 1) return false;
    for (size_t i = 0; i < s.length(); i += 2) {
        int a = hexVal(s[i]), b = hexVal(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back((uint8_t)(a << 4 | b));
    }
    return true;
}

// One line per entry: namespace|key|type|value, where strings and blobs are hex and numbers are decimal.
static bool dumpEntry(const Entry &e, String &line)
{
    nvs_handle_t h;
    if (nvs_open(e.ns, NVS_READONLY, &h) != ESP_OK) return false;
    bool ok = true;
    String v, t;
    switch (e.type) {
    case NVS_TYPE_U8:  { uint8_t x;  ok = nvs_get_u8(h, e.key, &x)  == ESP_OK; t = "u8";  v = String((unsigned)x); break; }
    case NVS_TYPE_I8:  { int8_t x;   ok = nvs_get_i8(h, e.key, &x)  == ESP_OK; t = "i8";  v = String((int)x); break; }
    case NVS_TYPE_U16: { uint16_t x; ok = nvs_get_u16(h, e.key, &x) == ESP_OK; t = "u16"; v = String((unsigned)x); break; }
    case NVS_TYPE_I16: { int16_t x;  ok = nvs_get_i16(h, e.key, &x) == ESP_OK; t = "i16"; v = String((int)x); break; }
    case NVS_TYPE_U32: { uint32_t x; ok = nvs_get_u32(h, e.key, &x) == ESP_OK; t = "u32"; v = String((unsigned long)x); break; }
    case NVS_TYPE_I32: { int32_t x;  ok = nvs_get_i32(h, e.key, &x) == ESP_OK; t = "i32"; v = String((long)x); break; }
    case NVS_TYPE_STR: {
        size_t n = 0;
        ok = nvs_get_str(h, e.key, nullptr, &n) == ESP_OK && n > 0 && n < 1024;
        if (ok) { std::vector<char> b(n); ok = nvs_get_str(h, e.key, b.data(), &n) == ESP_OK; if (ok) v = toHex((const uint8_t *)b.data(), n - 1); }
        t = "str"; break; }
    case NVS_TYPE_BLOB: {
        size_t n = 0;
        ok = nvs_get_blob(h, e.key, nullptr, &n) == ESP_OK && n < 1024;
        if (ok) { std::vector<uint8_t> b(n ? n : 1); ok = nvs_get_blob(h, e.key, b.data(), &n) == ESP_OK; if (ok) v = toHex(b.data(), n); }
        t = "blob"; break; }
    default: ok = false;   // 64-bit values aren't used by this app
    }
    nvs_close(h);
    if (ok) line = String(e.ns) + "|" + e.key + "|" + t + "|" + v;
    return ok;
}

bool settingsBackupNow()
{
    std::vector<Entry> list = listEntries();
    if (list.empty()) return false;            // nothing to save: leave any existing backup alone
    SD.mkdir("/loot");
    SD.remove(TMP);
    File f = SD.open(TMP, FILE_WRITE);
    if (!f) return false;
    f.println("# trash-app settings backup. Holds API keys and the MeshCore private key: keep the card private.");
    int written = 0;
    for (const Entry &e : list) {
        String line;
        if (dumpEntry(e, line)) { f.println(line); written++; }
    }
    f.close();
    if (!written) { SD.remove(TMP); return false; }
    SD.remove(PATH);
    return SD.rename(TMP, PATH);
}

bool settingsRestoreIfEmpty()
{
    if (!listEntries().empty()) return false;  // settings exist: don't overwrite them
    File f = SD.open(PATH, FILE_READ);
    if (!f) return false;
    int restored = 0;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (!line.length() || line[0] == '#') continue;
        int a = line.indexOf('|'), b = line.indexOf('|', a + 1), c = line.indexOf('|', b + 1);
        if (a < 1 || b < 0 || c < 0) continue;
        String ns = line.substring(0, a), key = line.substring(a + 1, b), type = line.substring(b + 1, c), val = line.substring(c + 1);
        if (!wanted(ns.c_str()) || key.length() > 15) continue;
        nvs_handle_t h;
        if (nvs_open(ns.c_str(), NVS_READWRITE, &h) != ESP_OK) continue;
        esp_err_t e = ESP_FAIL;
        if      (type == "u8")  e = nvs_set_u8(h, key.c_str(), (uint8_t)val.toInt());
        else if (type == "i8")  e = nvs_set_i8(h, key.c_str(), (int8_t)val.toInt());
        else if (type == "u16") e = nvs_set_u16(h, key.c_str(), (uint16_t)val.toInt());
        else if (type == "i16") e = nvs_set_i16(h, key.c_str(), (int16_t)val.toInt());
        else if (type == "u32") e = nvs_set_u32(h, key.c_str(), (uint32_t)strtoul(val.c_str(), nullptr, 10));
        else if (type == "i32") e = nvs_set_i32(h, key.c_str(), (int32_t)strtol(val.c_str(), nullptr, 10));
        else if (type == "str" || type == "blob") {
            std::vector<uint8_t> raw;
            if (fromHex(val, raw)) {
                if (type == "str") { raw.push_back(0); e = nvs_set_str(h, key.c_str(), (const char *)raw.data()); }
                else e = nvs_set_blob(h, key.c_str(), raw.data(), raw.size());
            }
        }
        if (e == ESP_OK && nvs_commit(h) == ESP_OK) restored++;
        nvs_close(h);
    }
    f.close();
    return restored > 0;
}
