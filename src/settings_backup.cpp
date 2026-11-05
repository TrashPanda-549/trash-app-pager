#include "settings_backup.h"
#include <SD.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <Crypto.h>
#include <AES.h>
#include <GCM.h>
#include <SHA256.h>
#include <vector>
#include "hexutil.h"

static const char *PATH = "/loot/settings.bak";
static const char *TMP  = "/loot/settings.tmp";

static const uint8_t ENC_MAGIC[8] = {'T', 'R', 'S', 'H', 'E', 'N', 'C', 0x01};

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
        if (ok) { std::vector<char> b(n); ok = nvs_get_str(h, e.key, b.data(), &n) == ESP_OK; if (ok) v = hexEncode((const uint8_t *)b.data(), n - 1).c_str(); }
        t = "str"; break; }
    case NVS_TYPE_BLOB: {
        size_t n = 0;
        ok = nvs_get_blob(h, e.key, nullptr, &n) == ESP_OK && n < 1024;
        if (ok) { std::vector<uint8_t> b(n ? n : 1); ok = nvs_get_blob(h, e.key, b.data(), &n) == ESP_OK; if (ok) v = hexEncode(b.data(), n).c_str(); }
        t = "blob"; break; }
    default: ok = false;   // 64-bit values aren't used by this app
    }
    nvs_close(h);
    if (ok) line = String(e.ns) + "|" + e.key + "|" + t + "|" + v;
    return ok;
}

static void deriveKey(uint8_t key[32])
{
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    SHA256 sha;
    sha.reset();
    sha.update(mac, 6);
    static const char SALT[] = "trash-app-settings-backup-v1";
    sha.update((const uint8_t *)SALT, sizeof(SALT) - 1);
    sha.finalize(key, 32);
}

static bool restoreLine(const String &line)
{
    int a = line.indexOf('|'), b = line.indexOf('|', a + 1), c = line.indexOf('|', b + 1);
    if (a < 1 || b < 0 || c < 0) return false;
    String ns = line.substring(0, a), key = line.substring(a + 1, b), type = line.substring(b + 1, c), val = line.substring(c + 1);
    if (!wanted(ns.c_str()) || key.length() > 15) return false;
    nvs_handle_t h;
    if (nvs_open(ns.c_str(), NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t e = ESP_FAIL;
    if      (type == "u8")  e = nvs_set_u8(h, key.c_str(), (uint8_t)val.toInt());
    else if (type == "i8")  e = nvs_set_i8(h, key.c_str(), (int8_t)val.toInt());
    else if (type == "u16") e = nvs_set_u16(h, key.c_str(), (uint16_t)val.toInt());
    else if (type == "i16") e = nvs_set_i16(h, key.c_str(), (int16_t)val.toInt());
    else if (type == "u32") e = nvs_set_u32(h, key.c_str(), (uint32_t)strtoul(val.c_str(), nullptr, 10));
    else if (type == "i32") e = nvs_set_i32(h, key.c_str(), (int32_t)strtol(val.c_str(), nullptr, 10));
    else if (type == "str" || type == "blob") {
        std::vector<uint8_t> raw;
        if (hexDecode(val.c_str(), raw)) {
            if (type == "str") { raw.push_back(0); e = nvs_set_str(h, key.c_str(), (const char *)raw.data()); }
            else e = nvs_set_blob(h, key.c_str(), raw.data(), raw.size());
        }
    }
    bool ok = (e == ESP_OK && nvs_commit(h) == ESP_OK);
    nvs_close(h);
    return ok;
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
bool settingsBackupNow()
{
    std::vector<Entry> list = listEntries();
    if (list.empty()) return false;            // nothing to save: leave any existing backup alone
    SD.mkdir("/loot");
    SD.remove(TMP);

    String plaintext;
    plaintext.reserve(1024);
    plaintext += "# trash-app settings backup (encrypted)\n";
    int count = 0;
    for (const Entry &e : list) {
        String line;
        if (dumpEntry(e, line)) {
            plaintext += line;
            plaintext += "\n";
            count++;
        }
    }
    if (!count) return false;

    uint8_t key[32];
    deriveKey(key);

    uint8_t iv[12];
    esp_fill_random(iv, sizeof(iv));

    size_t plainLen = plaintext.length();
    std::vector<uint8_t> ciphertext(plainLen);
    uint8_t tag[16];

    GCM<AES256> gcm;
    gcm.setKey(key, sizeof(key));
    gcm.setIV(iv, sizeof(iv));
    gcm.encrypt(ciphertext.data(), (const uint8_t *)plaintext.c_str(), plainLen);
    gcm.computeTag(tag, sizeof(tag));

    File f = SD.open(TMP, FILE_WRITE);
    if (!f) return false;
    f.write(ENC_MAGIC, sizeof(ENC_MAGIC));
    f.write(iv, sizeof(iv));
    f.write(tag, sizeof(tag));
    uint32_t sz = (uint32_t)plainLen;
    f.write((const uint8_t *)&sz, sizeof(sz));
    f.write(ciphertext.data(), plainLen);
    f.close();

    SD.remove(PATH);
    return SD.rename(TMP, PATH);
}

bool settingsRestoreIfEmpty()
{
    if (!listEntries().empty()) return false;  // settings exist: don't overwrite them
    File f = SD.open(PATH, FILE_READ);
    if (!f) return false;

    size_t fileSz = f.size();
    if (fileSz < sizeof(ENC_MAGIC)) {
        f.close();
        return false;
    }

    uint8_t magic[8];
    if (f.read(magic, sizeof(magic)) != sizeof(magic)) {
        f.close();
        return false;
    }

    int restored = 0;
    if (memcmp(magic, ENC_MAGIC, sizeof(ENC_MAGIC)) == 0) {
        // Modern encrypted backup
        uint8_t iv[12];
        uint8_t tag[16];
        uint32_t plainLen = 0;
        if (f.read(iv, sizeof(iv)) != sizeof(iv) ||
            f.read(tag, sizeof(tag)) != sizeof(tag) ||
            f.read((uint8_t *)&plainLen, sizeof(plainLen)) != sizeof(plainLen)) {
            f.close();
            return false;
        }

        if (plainLen == 0 || plainLen > 65536) {
            f.close();
            return false;
        }

        std::vector<uint8_t> cipher(plainLen);
        if (f.read(cipher.data(), plainLen) != plainLen) {
            f.close();
            return false;
        }
        f.close();

        uint8_t key[32];
        deriveKey(key);

        std::vector<uint8_t> plain(plainLen + 1, 0);
        GCM<AES256> gcm;
        gcm.setKey(key, sizeof(key));
        gcm.setIV(iv, sizeof(iv));
        gcm.decrypt(plain.data(), cipher.data(), plainLen);
        if (!gcm.checkTag(tag, sizeof(tag))) {
            // Tampered, corrupted, or key from different physical board
            return false;
        }

        const char *p = (const char *)plain.data();
        const char *end = p + plainLen;
        while (p < end) {
            const char *next = (const char *)memchr(p, '\n', end - p);
            size_t lineLen = next ? (next - p) : (end - p);
            String line;
            line.concat(p, lineLen);
            line.trim();
            if (line.length() && line[0] != '#') {
                if (restoreLine(line)) restored++;
            }
            if (!next) break;
            p = next + 1;
        }
    } else {
        // Legacy plaintext backup
        f.seek(0);
        while (f.available()) {
            String line = f.readStringUntil('\n');
            line.trim();
            if (!line.length() || line[0] == '#') continue;
            if (restoreLine(line)) restored++;
        }
        f.close();
        if (restored > 0) {
            // Automatically upgrade legacy backup to encrypted on SD
            settingsBackupNow();
        }
    }

    return restored > 0;
}
