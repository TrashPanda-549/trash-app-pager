// Wardrive Core: receives wardriving records from ESP32-C5 Wardriver nodes over ESP-NOW.
// Speaks the ESP32DualBandWardriver (justcallmekoko, MIT) node protocol, plaintext mode, so stock
// C5 nodes work unchanged: node sends CORE_REQUEST + HEARTBEAT + TEXT, core replies CORE_REPLY and
// hands each node a slice of the channel list in an ADMIN packet.
//
// The radio callback only queues packets; wdcorePoll() (called from the app loop) answers the
// handshake and returns decoded records, so nothing slow runs in the Wi-Fi task.
#pragma once
#include <Arduino.h>

static const int WDCORE_MAX_NODES = 20;

struct WdRecord {
    uint8_t  bssid[6];
    bool     ble;
    char     ssid[33];
    char     security[40];
    int      channel;
    int      rssi;
    uint8_t  nodeMac[6];
};

struct WdNodeInfo {
    uint8_t  mac[6];
    uint8_t  startCh, endCh;     // channel numbers assigned to this node (first/last of its slice)
    uint32_t ageSec;             // seconds since the node was last heard
    uint32_t records;            // records received from it
    bool     biscuit;            // Biscuit-style node (needs role + channel-config messages), else C5 Wardriver
    char     tag;                // W WarHog, P Piglet, B other Biscuit-style, ' ' C5 Wardriver
};

bool     wdcoreBegin();                       // lock to channel 6, start ESP-NOW; false if it fails
void     wdcoreEnd();                         // stop ESP-NOW and drop all nodes
bool     wdcoreRunning();
bool     wdcorePoll(WdRecord &out);           // handles handshake packets; true when a record is ready
int      wdcoreNodeCount();
bool     wdcoreNode(int activeIndex, WdNodeInfo &out);
void     wdcoreMac(char out[18]);             // this device's Wi-Fi MAC, the "Core MAC" to enter on a node
// Packet counters since start, plus the most recent record text that failed to parse.
void     wdcoreStats(uint32_t &req, uint32_t &hb, uint32_t &text, uint32_t &bad, uint32_t &other, const char *&lastBadText);
// The most recent packet of a type this Core doesn't process (count so far, type byte, its text).
bool     wdcoreLastOther(uint32_t &count, int &type, const char *&text);
// Our own sends (replies, admin): queued, delivered, not delivered, rejected before sending, last esp_err.
void     wdcoreTxStats(uint32_t &queued, uint32_t &ok, uint32_t &fail, uint32_t &err, int &lastErr);
uint32_t wdcoreDropped();                 // packets lost because the queue was full
