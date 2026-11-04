// MeshCore node: real identity, adverts, public-channel chat, a list of nodes heard advertising, and
// direct messages - built on the official MeshCore library (vendored under lib/MeshCoreLib, MIT licensed).
// Unlike meshsniff.cpp (which only ever listens), this one transmits: advertising itself and sending chat
// messages other real MeshCore nodes can see and reply to (public channel by default; the channel
// name/PSK and node name can both be changed from Settings).
//
// Shares the same physical SX1262 as every other radio feature, through its own separate
// RadioLib driver object (MeshCore's library needs to own its radio object outright - it can't
// share LilyGoLib's). Only one radio consumer may be active at a time: mcnEnter() takes over,
// mcnLeave() parks the radio in standby so Wardrive/Fox Hunt/Subghz/PMKID can reclaim it, the
// same discipline already used for Wi-Fi scanning across the rest of this app. The Pager only hears
// MeshCore while this app is open, so direct messages sent to it meanwhile are missed.
//
// Nodes are identified by their contact "slot" (a stable index into the library's contact table): pass
// the slots returned by mcnNodeList()/mcnConvList() to the functions below.
#pragma once
#include <Arduino.h>

struct McChatMsg {
    char from[32];
    char text[128];
};

struct McNodeInfo {
    char     name[32];
    uint8_t  type;       // 1 chat, 2 repeater, 3 room, 4 sensor (see mc_util.h)
    uint8_t  hops;       // hops the last advert took to reach us; 255 = not heard this session
    int8_t   rssi;       // signal of that advert; 0 when not heard this session
    uint32_t ageSec;     // seconds since the node was last heard
    bool     fav;        // marked as a favorite (kept across reboots)
    bool     hasLoc;     // the node shares a position
    double   lat, lon;
    char     idHex[13];  // first 6 bytes of the public key
};

enum McDmStatus : uint8_t { MCDM_SENDING = 0, MCDM_DELIVERED = 1, MCDM_FAILED = 2, MCDM_RECEIVED = 3 };

struct McDmMsg {
    bool     out;        // true = sent by us
    uint8_t  status;     // McDmStatus
    char     text[112];
};

void        mcnBegin();        // load or create the node identity and saved contacts; does not touch the radio
void        mcnEnter();        // take over the shared radio, bring the node up, send an advert
void        mcnLeave();        // park the radio in standby, release it for other apps; saves contacts
bool        mcnActive();
void        mcnLoop();         // pump the mesh stack, outbox, auto-advert and clock; call every loop() while active

// ---- public channel ----
bool        mcnPoll(McChatMsg &msg);   // true when an incoming public-channel message was decoded
void        mcnSendPublic(const char *text);

// ---- adverts ----
void        mcnSendAdvert();            // advertise now (also restarts the 30-minute auto-advert timer)
int         mcnAutoAdvertInSec();       // seconds until the next automatic advert
int         mcnLastAdvertAgoSec();      // seconds since our last advert; -1 if none yet this session

// ---- nodes heard advertising ----
// Known nodes, favorites first then most recently heard; returns the count. filter is an McFilter from mc_util.h
// (0 = all, 1 = favorites, 2 = chat nodes, 3 = repeaters).
int         mcnNodeList(int *slots, int max, int filter = 0);
void        mcnToggleFav(int slot);
bool        mcnNodeInfo(int slot, McNodeInfo &out);
int         mcnContactsMax();                   // capacity of the contact table

// ---- direct messages ----
int         mcnConvList(int *slots, int max);   // nodes we have a conversation with, newest first
int         mcnDmCount(int slot);
bool        mcnDmGet(int slot, int index, McDmMsg &out);   // index 0 = oldest kept message
bool        mcnSendDm(int slot, const char *text);         // queued and retried; false if the queue is full / not a chat node
int         mcnUnread(int slot);
int         mcnUnreadTotal();
void        mcnMarkRead(int slot);
bool        mcnPollDm(char *fromName, size_t n);           // true once per incoming DM, for a notification
// Seconds since the radio was last listening for MeshCore (0 while MC Chat is open; since boot if it never was).
// Direct messages sent to the Pager in that time were missed.
int         mcnAwaySec();

// ---- what the radio has heard, by packet type (for diagnosing why a node or DM isn't showing up) ----
void        mcnRxCounts(uint32_t &adverts, uint32_t &directMsgs, uint32_t &channel, uint32_t &other);

// ---- clock ----
// Sets the node clock from a trusted time (GPS or NTP). Adverts and messages carry this time; other nodes
// reject an advert that isn't newer than the last they saw from us, so it must never run backwards across reboots.
void        mcnSetClock(uint32_t epochSeconds);

// ---- identity and settings ----
const char *mcnNodeName();
void        mcnSetNodeName(const char *name);          // persists across reboots
void        mcnIdentityHex(char *out, size_t outLen);  // first bytes of the node's public key, as hex
bool        mcnIdentityReady();
bool        mcnSignalRecent();   // true if the radio has heard any packet (not just chat) in the last 5s
const char *mcnChannelName();
const char *mcnChannelPsk();     // base64, as entered - MeshCore channels are identified by this, not the name
// false if pskBase64 doesn't decode to a valid 16 or 32-byte key (nothing is changed in that case).
// Persists either way on success, and applies immediately if the node is already up.
bool        mcnSetChannel(const char *name, const char *pskBase64);
