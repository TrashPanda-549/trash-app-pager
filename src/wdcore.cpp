#include "wdcore.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <esp_mac.h>
#include <atomic>
#include <string.h>

// ---- wire format of the C5 Wardriver node protocol (see wdcore.h) ----
static const uint8_t  ESPNOW_CHANNEL = 6;
static const char     MAGIC[4] = {'E', 'N', 'O', 'W'};
static const int      TEXT_MAX = 200;
// Types 1-5 are the C5 Wardriver protocol. Biscuit nodes use the same packet layout plus a few more
// types: 7 = node hello (firmware string), 10 = channel config from the Core ("channels=..;dwell=80"),
// 11 = node's ack of that, 15 = node's ack of the role message. Type 5 doubles as the Core's "role"
// message to a Biscuit node (text[0] = 1, wifi scanner) but as a packed channel-range struct to a C5.
enum : uint8_t { MSG_CORE_REQUEST = 1, MSG_CORE_REPLY = 2, MSG_HEARTBEAT = 3, MSG_TEXT = 4, MSG_ADMIN = 5,
                 MSG_HELLO = 7, MSG_CONFIG = 10, MSG_CONFIG_ACK = 11, MSG_ROLE_ACK = 15 };
enum : uint8_t { KIND_UNKNOWN = 0, KIND_BISCUIT = 1 };

typedef struct __attribute__((packed)) {
    char     magic[4];
    uint8_t  type;
    uint32_t counter;
    uint16_t len;
    char     text[TEXT_MAX + 1];
} TextMsg;

typedef struct __attribute__((packed)) {
    char     magic[4];
    uint8_t  type;
    uint8_t  assignmentVersion;
    uint8_t  nodeIndex;
    uint8_t  nodeCount;
    uint8_t  startChannelIdx;
    uint8_t  endChannelIdx;
} AdminMsg;

// Same channel list the nodes use; a node's assignment is an index range into it.
static const uint8_t SCAN_CHANNELS[] = {
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14,
    36, 40, 44, 48, 52, 56, 60, 64,
    100, 112, 116, 120, 124, 128, 132, 136, 140, 144,
    149, 153, 157, 161, 165, 169, 173, 177
};
static const int NUM_CH = sizeof(SCAN_CHANNELS) / sizeof(SCAN_CHANNELS[0]);

static const uint32_t NODE_TIMEOUT_MS = 60000;

// ---- receive queue: the Wi-Fi task writes, the app loop reads ----
struct Pkt { uint8_t src[6]; uint8_t len; uint8_t data[250]; };
static const int QN = 24;
static Pkt qbuf[QN];
static std::atomic<uint8_t>  qHead{0}, qTail{0};
static std::atomic<uint32_t> dropped{0};

static void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (!info || !data || len < 5 || len > 250 || memcmp(data, MAGIC, 4) != 0) return;
    uint8_t h = qHead.load(), n = (h + 1) % QN;
    if (n == qTail.load()) { dropped++; return; }
    memcpy(qbuf[h].src, info->src_addr, 6);
    qbuf[h].len = (uint8_t)len;
    memcpy(qbuf[h].data, data, len);
    qHead.store(n);
}

// ---- node table ----
struct Node {
    bool     active;
    uint8_t  mac[6];
    uint32_t lastMs;
    uint32_t regMs;                  // when it registered
    uint32_t records;
    uint8_t  startIdx, endIdx, adminVersionSent;
    bool     dirty;
    uint8_t  kind;                   // KIND_UNKNOWN (treated as a C5 node) or KIND_BISCUIT
    char     fw[16];                 // firmware string from a node's hello ("WarHog:2.7"), if it sent one
    bool     gotData;                // sent a heartbeat or record since registering
    uint8_t  reqAfterReg;            // handshake requests seen after the first one
};
static const size_t TEXT_OFFSET = 11;       // magic 4 + type 1 + counter 4 + len 2
static uint32_t cReq, cHb, cText, cTextBad, cOther;
static char     lastBad[48];
static uint8_t  lastOtherType;
static char     lastOtherText[40];
static Node    nodes[WDCORE_MAX_NODES];
static uint8_t assignmentVersion = 0;
static bool    running = false;
static uint32_t lastStaleCheck = 0;

static int activeCount()
{
    int n = 0;
    for (auto &nd : nodes) if (nd.active) n++;
    return n;
}

static int findNode(const uint8_t *mac)
{
    for (int i = 0; i < WDCORE_MAX_NODES; i++)
        if (nodes[i].active && memcmp(nodes[i].mac, mac, 6) == 0) return i;
    return -1;
}

static bool ensurePeer(const uint8_t *mac)
{
    if (esp_now_is_peer_exist(mac)) return true;
    esp_now_peer_info_t p = {};
    memcpy(p.peer_addr, mac, 6);
    p.channel = 0;      // follow the home channel
    p.encrypt = false;
    return esp_now_add_peer(&p) == ESP_OK;
}

// Splits the channel list evenly across the active nodes, in table order.
static void topologyChanged()
{
    if (++assignmentVersion == 0) assignmentVersion = 1;
    int n = activeCount();
    if (n == 0) return;
    int k = 0;
    for (auto &nd : nodes) {
        if (!nd.active) continue;
        nd.startIdx = (uint8_t)((k * NUM_CH) / n);
        nd.endIdx   = (uint8_t)((((k + 1) * NUM_CH) / n) - 1);
        nd.dirty    = true;
        k++;
    }
}

// Returns the node's slot, adding it if there's room; -1 when the table is full.
static int touchNode(const uint8_t *mac, bool &isNew)
{
    isNew = false;
    int i = findNode(mac);
    if (i >= 0) { nodes[i].lastMs = millis(); return i; }
    for (i = 0; i < WDCORE_MAX_NODES; i++) {
        if (nodes[i].active) continue;
        memset(&nodes[i], 0, sizeof(Node));
        nodes[i].active = true;
        memcpy(nodes[i].mac, mac, 6);
        nodes[i].lastMs = millis();
        nodes[i].regMs  = millis();
        nodes[i].endIdx = NUM_CH - 1;
        nodes[i].dirty  = true;
        isNew = true;
        return i;
    }
    return -1;
}

// Counts what happened to every unicast we send: queued, delivered (node ACKed), or not delivered.
static uint32_t txQueued, txOk, txFail, txErr;
static esp_err_t lastTxErr;
static void onSend(const void *, esp_now_send_status_t st)
{
    if (st == ESP_NOW_SEND_SUCCESS) txOk++; else txFail++;
}
static void sendTo(const uint8_t *mac, const void *msg, size_t len)
{
    esp_err_t e = ensurePeer(mac) ? esp_now_send(mac, (const uint8_t *)msg, len) : ESP_ERR_ESPNOW_FULL;
    if (e == ESP_OK) txQueued++; else { txErr++; lastTxErr = e; }
}

static void sendReply(const uint8_t *mac)
{
    TextMsg m = {};
    memcpy(m.magic, MAGIC, 4);
    m.type = MSG_CORE_REPLY;
    sendTo(mac, &m, sizeof(m));
}

static void sendAdmin(int slot)
{
    Node &nd = nodes[slot];
    AdminMsg m = {};
    memcpy(m.magic, MAGIC, 4);
    m.type = MSG_ADMIN;
    m.assignmentVersion = assignmentVersion;
    m.nodeIndex = 0;
    int k = 0;
    for (int i = 0; i < slot; i++) if (nodes[i].active) k++;
    m.nodeIndex = (uint8_t)k;
    m.nodeCount = (uint8_t)activeCount();
    m.startChannelIdx = nd.startIdx;
    m.endChannelIdx = nd.endIdx;
    uint32_t before = txQueued;
    sendTo(nd.mac, &m, sizeof(m));
    if (txQueued != before) {
        nd.adminVersionSent = assignmentVersion;
        nd.dirty = false;
    }
}

// Biscuit nodes wait for two full-size packets before they start scanning: a role message, then the
// list of channels to scan. Sent in that order; the node acks each.
static void sendBiscuitConfig(int slot)
{
    Node &nd = nodes[slot];
    TextMsg role = {};
    memcpy(role.magic, MAGIC, 4);
    role.type = MSG_ADMIN;
    role.len = 1;
    role.text[0] = 1;                                  // role: Wi-Fi scanner
    sendTo(nd.mac, &role, sizeof(role));
    delay(3);

    TextMsg cfg = {};
    memcpy(cfg.magic, MAGIC, 4);
    cfg.type = MSG_CONFIG;
    char list[TEXT_MAX + 1];
    int n = snprintf(list, sizeof(list), "channels=");
    int lo = nd.startIdx < NUM_CH ? nd.startIdx : 0, hi = nd.endIdx < NUM_CH ? nd.endIdx : NUM_CH - 1;
    for (int i = lo; i <= hi && n < (int)sizeof(list) - 16; i++)
        n += snprintf(list + n, sizeof(list) - n, i == lo ? "%u" : ",%u", SCAN_CHANNELS[i]);
    n += snprintf(list + n, sizeof(list) - n, ";dwell=80");
    cfg.len = (uint16_t)n;
    memcpy(cfg.text, list, n + 1);
    sendTo(nd.mac, &cfg, sizeof(cfg));
    nd.dirty = false;
}

// Core liveness: nodes drop the Core after ~30 s of silence (Biscuit does), so beat every 5 s. One
// broadcast reaches everyone; with all 20 peer slots taken by nodes there's no room to register the
// broadcast address, so fall back to one unicast per node.
static uint32_t hbCounter = 0;
static void heartbeatAll()
{
    static const uint8_t BC[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    TextMsg m = {};
    memcpy(m.magic, MAGIC, 4);
    m.type = MSG_HEARTBEAT;
    m.counter = ++hbCounter;
    if (ensurePeer(BC)) { esp_now_send(BC, (const uint8_t *)&m, sizeof(m)); return; }
    for (auto &nd : nodes) {
        if (!nd.active) continue;
        sendTo(nd.mac, &m, sizeof(m));
        delay(3);
    }
}

// Every 5 s: heartbeat, keep Biscuit nodes' config fresh (they may have missed it mid-scan), and decide
// which silent nodes are Biscuit. A C5 node starts talking by itself after registering; a node that is
// still silent 8 s later and has asked to register again is waiting for a role message, so it's Biscuit.
static uint32_t lastBeat = 0;
static void periodic(uint32_t now)
{
    if (now - lastBeat < 5000) return;
    lastBeat = now;
    heartbeatAll();
    for (int i = 0; i < WDCORE_MAX_NODES; i++) {
        Node &nd = nodes[i];
        if (!nd.active) continue;
        if (nd.kind == KIND_UNKNOWN && !nd.gotData && nd.reqAfterReg >= 1 && now - nd.regMs >= 8000) {
            nd.kind = KIND_BISCUIT;
            nd.dirty = true;
        }
        if (nd.kind == KIND_BISCUIT) sendBiscuitConfig(i);
    }
}

static void removeStale()
{
    bool changed = false;
    uint32_t now = millis();
    for (auto &nd : nodes) {
        if (nd.active && (uint32_t)(now - nd.lastMs) > NODE_TIMEOUT_MS) {
            esp_now_del_peer(nd.mac);
            memset(&nd, 0, sizeof(Node));
            changed = true;
        }
    }
    if (changed) topologyChanged();
}

// "BSSID,SSID,security,channel,RSSI,W" (or B for BLE). Parsed from the right so an SSID containing
// commas still comes through; a BLE row has an empty SSID.
static bool parseLine(const char *text, size_t n, WdRecord &out)
{
    char buf[TEXT_MAX + 1];
    if (n > TEXT_MAX) n = TEXT_MAX;
    memcpy(buf, text, n);
    buf[n] = 0;
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;

    char *c1 = strchr(buf, ',');
    if (!c1) return false;
    char *c[4];                         // the last four commas, c[3] is the final one
    char *p = buf + n;
    for (int k = 3; k >= 0; k--) {
        while (p > buf && *p != ',') p--;
        if (*p != ',') return false;
        c[k] = p;
        p--;
        if (p < buf) { if (k) return false; }
    }
    if (c[0] <= c1) return false;       // fewer than the 5 commas a record has

    *c1 = 0; c[0][0] = 0; c[1][0] = 0; c[2][0] = 0; c[3][0] = 0;
    unsigned b[6];
    if (sscanf(buf, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for (int i = 0; i < 6; i++) out.bssid[i] = (uint8_t)b[i];
    snprintf(out.ssid, sizeof(out.ssid), "%s", c1 + 1);
    snprintf(out.security, sizeof(out.security), "%s", c[0] + 1);
    out.channel = atoi(c[1] + 1);
    out.rssi    = atoi(c[2] + 1);
    out.ble     = c[3][1] == 'B';
    return true;
}

// ---- public ----
bool wdcoreBegin()
{
    if (running) return true;
    WiFi.scanDelete();
    WiFi.disconnect();
    delay(50);
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_wifi_set_promiscuous(true);                 // required before the channel can be forced
    esp_err_t e = esp_wifi_set_channel(ESPNOW_CHANNEL, WIFI_SECOND_CHAN_NONE);
    esp_wifi_set_promiscuous(false);
    if (e != ESP_OK) return false;
    if (esp_now_init() != ESP_OK) return false;
    memset(nodes, 0, sizeof(nodes));
    qHead = 0; qTail = 0; dropped = 0;
    cReq = cHb = cText = cTextBad = cOther = 0;
    lastBad[0] = 0;
    lastOtherType = 0; lastOtherText[0] = 0;
    lastBeat = 0; hbCounter = 0;
    assignmentVersion = 0;
    lastStaleCheck = millis();
    esp_now_register_recv_cb(onRecv);
    esp_now_register_send_cb((esp_now_send_cb_t)onSend);   // only the status argument is read
    txQueued = txOk = txFail = txErr = 0;
    running = true;
    return true;
}

void wdcoreEnd()
{
    if (!running) return;
    esp_now_unregister_recv_cb();
    esp_now_deinit();
    memset(nodes, 0, sizeof(nodes));
    running = false;
}

bool wdcoreRunning() { return running; }

bool wdcorePoll(WdRecord &out)
{
    if (!running) return false;
    uint32_t now = millis();
    if (now - lastStaleCheck > 2000) { lastStaleCheck = now; removeStale(); }
    periodic(now);

    while (qTail.load() != qHead.load()) {
        uint8_t t = qTail.load();
        Pkt &p = qbuf[t];
        bool isNew = false, haveRecord = false;
        const uint8_t type = p.data[4];

        if ((type == MSG_CORE_REQUEST || type == MSG_HEARTBEAT) && p.len >= (int)sizeof(TextMsg)) {
            int s = touchNode(p.src, isNew);
            if (type == MSG_CORE_REQUEST) sendReply(p.src);
            if (s >= 0) {
                Node &nd = nodes[s];
                if (isNew) topologyChanged();
                else if (type == MSG_CORE_REQUEST && now - nd.regMs > 3000 && nd.reqAfterReg < 255) nd.reqAfterReg++;
                if (type == MSG_HEARTBEAT) nd.gotData = true;
                if (nd.dirty) { if (nd.kind == KIND_BISCUIT) sendBiscuitConfig(s); else sendAdmin(s); }
            }
            if (type == MSG_CORE_REQUEST) cReq++; else cHb++;
        } else if (type == MSG_TEXT && p.len > TEXT_OFFSET) {
            cText++;
            // Trust the bytes that actually arrived, not just the declared length or the full struct size.
            const TextMsg *m = (const TextMsg *)p.data;
            size_t avail = p.len - TEXT_OFFSET;
            size_t n = m->len < avail ? m->len : avail;
            int s = findNode(p.src);
            if (s >= 0) { nodes[s].lastMs = now; nodes[s].gotData = true; }   // a node that only talks stays alive
            if (n <= TEXT_MAX && parseLine(m->text, n, out)) {
                memcpy(out.nodeMac, p.src, 6);
                if (s >= 0) nodes[s].records++;
                haveRecord = true;
            } else {
                cTextBad++;
                snprintf(lastBad, sizeof(lastBad), "%.*s", (int)(n < sizeof(lastBad) - 1 ? n : sizeof(lastBad) - 1), m->text);
            }
        } else {
            cOther++;
            // Keep the last unrecognised packet so the screen can show what a new kind of node sends.
            lastOtherType = type;
            size_t n = p.len > TEXT_OFFSET ? p.len - TEXT_OFFSET : 0;
            if (n > sizeof(lastOtherText) - 1) n = sizeof(lastOtherText) - 1;
            memcpy(lastOtherText, p.data + TEXT_OFFSET, n);
            lastOtherText[n] = 0;
            for (size_t i = 0; i < n; i++) if ((uint8_t)lastOtherText[i] < 0x20 || (uint8_t)lastOtherText[i] > 0x7E) lastOtherText[i] = '.';
            // A hello or an ack of the role/config messages only comes from a Biscuit-style node.
            if (type == MSG_HELLO || type == MSG_CONFIG_ACK || type == MSG_ROLE_ACK) {
                int s = touchNode(p.src, isNew);
                if (s >= 0) {
                    if (isNew) topologyChanged();
                    if (type == MSG_HELLO) snprintf(nodes[s].fw, sizeof(nodes[s].fw), "%s", lastOtherText);
                    nodes[s].kind = KIND_BISCUIT;
                    nodes[s].gotData = true;
                    if (nodes[s].dirty) sendBiscuitConfig(s);
                }
            }
        }
        qTail.store((t + 1) % QN);
        if (haveRecord) return true;                // the rest of the queue waits for the next call
    }
    return false;
}

int wdcoreNodeCount() { return activeCount(); }

bool wdcoreNode(int activeIndex, WdNodeInfo &out)
{
    int k = 0;
    for (auto &nd : nodes) {
        if (!nd.active) continue;
        if (k++ != activeIndex) continue;
        memcpy(out.mac, nd.mac, 6);
        out.startCh = SCAN_CHANNELS[nd.startIdx < NUM_CH ? nd.startIdx : 0];
        out.endCh   = SCAN_CHANNELS[nd.endIdx < NUM_CH ? nd.endIdx : NUM_CH - 1];
        out.ageSec  = (millis() - nd.lastMs) / 1000;
        out.records = nd.records;
        out.biscuit = nd.kind == KIND_BISCUIT;
        // One-letter tag for the list: W = WarHog, P = Piglet, B = other Biscuit-style, blank = C5 Wardriver.
        out.tag = !nd.fw[0] ? (out.biscuit ? 'B' : ' ')
                : !strncasecmp(nd.fw, "warhog", 6) ? 'W' : !strncasecmp(nd.fw, "piglet", 6) ? 'P' : 'B';
        return true;
    }
    return false;
}

void wdcoreMac(char out[18])
{
    uint8_t m[6] = {0};
    esp_read_mac(m, ESP_MAC_WIFI_STA);
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

uint32_t wdcoreDropped() { return dropped.load(); }

bool wdcoreLastOther(uint32_t &count, int &type, const char *&text)
{
    count = cOther; type = lastOtherType; text = lastOtherText;
    return cOther > 0;
}

void wdcoreTxStats(uint32_t &queued, uint32_t &ok, uint32_t &fail, uint32_t &err, int &lastErr)
{
    queued = txQueued; ok = txOk; fail = txFail; err = txErr; lastErr = (int)lastTxErr;
}

void wdcoreStats(uint32_t &req, uint32_t &hb, uint32_t &text, uint32_t &bad, uint32_t &other, const char *&lastBadText)
{
    req = cReq; hb = cHb; text = cText; bad = cTextBad; other = cOther; lastBadText = lastBad;
}
