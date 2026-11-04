#include "wdupload.h"
#include <SD.h>
#include <WiFi.h>
#include <NetworkClientSecure.h>
#include <Preferences.h>
#include <base64.h>
#include <time.h>
#include <sys/time.h>

static const char *DIR      = "/loot/wardrive";
static const char *INDEX    = "/loot/wardrive/uploaded.txt";   // lines "W|name" / "D|name"
static const char *BOUNDARY = "----TrashAppPagerBoundary7f3a";

// ---- credentials ----
static String prefGet(const char *k)
{
    Preferences p;
    p.begin("wdup", true);
    String v = p.getString(k, "");
    p.end();
    return v;
}

static bool importOne(const char *path, const char *key)
{
    if (!SD.exists(path)) return false;
    File f = SD.open(path, FILE_READ);
    if (!f) return false;
    String v = f.readStringUntil('\n');
    f.close();
    v.trim();
    if (v.length() < 4) return false;
    Preferences p;
    p.begin("wdup", false);
    p.putString(key, v);
    p.end();
    SD.remove(path);
    return true;
}

int wdupImportKeys()
{
    int n = 0;
    n += importOne("/loot/wigle_api_name.txt",  "wname");
    n += importOne("/loot/wigle_api_token.txt", "wtoken");
    n += importOne("/loot/wdg_key.txt",         "wdgkey");
    return n;
}

static const char *KEY_NAMES[3] = {"wname", "wtoken", "wdgkey"};

bool wdupKeySet(int which) { return which >= 0 && which < 3 && prefGet(KEY_NAMES[which]).length() > 0; }

void wdupSetKey(int which, const char *value)
{
    if (which < 0 || which > 2) return;
    String v(value ? value : "");
    v.trim();
    Preferences p;
    p.begin("wdup", false);
    if (v.length()) p.putString(KEY_NAMES[which], v); else p.remove(KEY_NAMES[which]);
    p.end();
}

bool wdupHasKey(WdService s)
{
    if (s == WDUP_WIGLE) return prefGet("wname").length() && prefGet("wtoken").length();
    return prefGet("wdgkey").length();
}

// ---- which files still need uploading ----
static bool wantedName(const char *n)
{
    size_t l = strlen(n);
    if (l < 5 || strcasecmp(n + l - 4, ".csv") != 0) return false;
    return strncmp(n, "wardrive-", 9) == 0 || strncmp(n, "ble-", 4) == 0 || strncmp(n, "core-", 5) == 0;
}

static bool isUploaded(char svc, const String &name)
{
    File f = SD.open(INDEX, FILE_READ);
    if (!f) return false;
    String want = String(svc) + "|" + name;
    bool found = false;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (line == want) { found = true; break; }
    }
    f.close();
    return found;
}

static void markUploaded(char svc, const String &name)
{
    File f = SD.open(INDEX, FILE_APPEND);
    if (!f) return;
    f.println(String(svc) + "|" + name);
    f.close();
}

// Walks the directory; calls back for every pending file. Stops early when cb returns true.
template <typename F> static void eachPending(WdService s, size_t minBytes, F cb)
{
    File d = SD.open(DIR);
    if (!d) return;
    for (File e = d.openNextFile(); e; e = d.openNextFile()) {
        if (e.isDirectory()) { e.close(); continue; }
        String name = e.name();
        size_t size = e.size();
        e.close();
        int slash = name.lastIndexOf('/');
        if (slash >= 0) name = name.substring(slash + 1);
        if (!wantedName(name.c_str()) || size <= minBytes) continue;
        if (isUploaded((char)s, name)) continue;
        if (cb(name)) break;
    }
    d.close();
}

int wdupPending(WdService s, size_t minBytes)
{
    int n = 0;
    eachPending(s, minBytes, [&](const String &) { n++; return false; });
    return n;
}

int wdupCollect(WdService s, size_t minBytes, String *out, int max)
{
    int n = 0;
    eachPending(s, minBytes, [&](const String &nm) {
        out[n++] = nm;
        return n >= max;
    });
    return n;
}

// ---- clock ----
void wdupStartNtp() { configTime(0, 0, "pool.ntp.org", "time.google.com"); }

bool wdupClockOk() { return time(nullptr) > 1735689600; }   // after 2025-01-01: a real clock, not the 2000 default

static int retryAfterSec = 0;   // from the last response's Retry-After header, 0 if none

// ---- HTTPS multipart upload ----
// Sends `path` as multipart field "file". Returns the HTTP status (0 on a connection failure) and
// fills `body` with the start of the response.
static int postFile(const char *host, const char *urlPath, const String &authLine,
                    const String &filePath, const String &fileName, String &body)
{
    body = "";
    File f = SD.open(filePath, FILE_READ);
    if (!f) { body = "can't open file"; return 0; }

    String pre = String("--") + BOUNDARY + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"" + fileName +
                 "\"\r\nContent-Type: text/csv\r\n\r\n";
    String post = String("\r\n--") + BOUNDARY + "--\r\n";
    size_t total = pre.length() + f.size() + post.length();

    NetworkClientSecure c;
    c.useBuiltinCACertBundle();        // verify the server's certificate chain
    c.setHandshakeTimeout(15);
    c.setTimeout(15000);
    if (!c.connect(host, 443)) {
        f.close();
        char err[80] = "";
        c.lastError(err, sizeof(err));
        body = err[0] ? err : "connect failed";
        return 0;
    }

    c.print(String("POST ") + urlPath + " HTTP/1.1\r\nHost: " + host + "\r\n" + authLine +
            "\r\nUser-Agent: TrashAppPager/0.1\r\nAccept: application/json\r\n"
            "Content-Type: multipart/form-data; boundary=" + BOUNDARY + "\r\nContent-Length: " + String((unsigned)total) +
            "\r\nConnection: close\r\n\r\n");
    c.print(pre);
    uint8_t buf[1024];
    bool ok = true;
    while (ok && f.available()) {
        size_t n = f.read(buf, sizeof(buf));
        if (!n) break;
        ok = c.write(buf, n) == n;
    }
    f.close();
    if (ok) c.print(post);
    if (!ok) { c.stop(); body = "send failed"; return 0; }

    uint32_t t0 = millis();
    String status = c.readStringUntil('\n');
    int code = 0;
    if (status.startsWith("HTTP/")) code = status.substring(9, 12).toInt();
    retryAfterSec = 0;
    while (c.connected() && millis() - t0 < 20000) {          // headers; keep Retry-After for rate limits
        String h = c.readStringUntil('\n');
        if (h == "\r" || h.length() == 0) break;
        if (h.startsWith("Retry-After:") || h.startsWith("retry-after:")) retryAfterSec = h.substring(12).toInt();
    }
    while ((c.connected() || c.available()) && body.length() < 400 && millis() - t0 < 20000) {
        if (c.available()) body += (char)c.read(); else delay(5);
    }
    c.stop();
    return code;
}

static String jsonField(const String &body, const char *key)
{
    String k = String("\"") + key + "\":";
    int i = body.indexOf(k);
    if (i < 0) return "";
    i += k.length();
    while (i < (int)body.length() && (body[i] == ' ' || body[i] == '"')) i++;
    int j = i;
    while (j < (int)body.length() && body[j] != '"' && body[j] != ',' && body[j] != '}') j++;
    return body.substring(i, j);
}

void wdupMarkUploaded(WdService s, const String &name) { markUploaded((char)s, name); }
void wdupRemove(const String &name) { SD.remove(String(DIR) + "/" + name); }

int wdupMerge(const String *names, int n, const String &outName, size_t maxBytes)
{
    String outPath = String(DIR) + "/" + outName;
    SD.remove(outPath);
    File out = SD.open(outPath, FILE_WRITE);
    if (!out) return 0;
    int merged = 0;
    size_t total = 0;
    for (int i = 0; i < n; i++) {
        File in = SD.open(String(DIR) + "/" + names[i], FILE_READ);
        if (!in) break;                                   // vanished: stop here, the rest go next time
        if (merged > 0 && total + in.size() > maxBytes) { in.close(); break; }
        int lineNo = 0;
        while (in.available()) {
            String line = in.readStringUntil('\n');
            if (merged > 0 && lineNo < 2) { lineNo++; continue; }   // later files: skip their two header lines
            lineNo++;
            out.print(line);
            out.print('\n');
        }
        total += in.size();
        in.close();
        merged++;
    }
    out.close();
    if (merged == 0) SD.remove(outPath);
    return merged;
}

bool wdupUpload(WdService s, const String &name, String &msg, bool mark)
{
    String path = String(DIR) + "/" + name;
    String body;
    int code;
    bool ok;

    if (s == WDUP_WIGLE) {
        String auth = "Authorization: Basic " + base64::encode(prefGet("wname") + ":" + prefGet("wtoken"));
        code = postFile("api.wigle.net", "/api/v2/file/upload", auth, path, name, body);
        ok = code == 200 && jsonField(body, "success") == "true";
        if (code == 401) msg = "bad API name/token";
        else if (ok) msg = "uploaded";
        else if (code == 200) { msg = jsonField(body, "message"); if (!msg.length()) msg = "rejected"; }
    } else {
        String auth = "X-API-Key: " + prefGet("wdgkey");
        code = postFile("wdgwars.pl", "/api/upload-csv", auth, path, name, body);
        if (code == 404) code = postFile("wdgwars.pl", "/endpoint/upload-csv", auth, path, name, body);
        ok = code >= 200 && code < 300;
        if (code == 409) { ok = true; msg = "already on server"; }   // WDGWars refuses a repeat: nothing to do
        else if (code == 401 || code == 403) msg = "bad API key";
        else if (ok) msg = "uploaded";
    }
    if (!ok && !msg.length()) {
        if (code == 429) {
            msg = "rate limit";
            if (retryAfterSec > 0) msg += retryAfterSec >= 120 ? String(", retry in ") + (retryAfterSec / 60) + " min"
                                                             : String(", retry in ") + retryAfterSec + " s";
        }
        else if (code == 0) msg = body.length() ? body : "no connection";
        else if (code == 413) msg = "file too big";
        else {
            // Say what the server said, in a few words: its own message field, else the start of the body.
            String why = jsonField(body, "message");
            if (!why.length()) why = jsonField(body, "error");
            if (!why.length()) why = body;
            why.replace("\r", " "); why.replace("\n", " ");
            why.trim();
            if (why.length() > 60) why = why.substring(0, 60);
            msg = String("HTTP ") + code + (why.length() ? " " + why : "");
        }
    }
    if (ok && mark) markUploaded((char)s, name);
    return ok;
}
