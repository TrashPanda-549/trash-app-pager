// Minimal MeshCore node: real identity, self-advert, and public-channel chat - built on the
// official MeshCore library (vendored under lib/MeshCoreLib, MIT licensed). Unlike meshsniff.cpp
// (which only ever listens), this one transmits: advertising itself and sending chat messages
// other real MeshCore nodes can see and reply to on a shared channel (public by default, but the
// channel name/PSK and node name can both be changed from Settings).
//
// Shares the same physical SX1262 as every other radio feature, through its own separate
// RadioLib driver object (MeshCore's library needs to own its radio object outright - it can't
// share LilyGoLib's). Only one radio consumer may be active at a time: mcnEnter() takes over,
// mcnLeave() parks the radio in standby so Wardrive/Fox Hunt/Subghz/PMKID can reclaim it, the
// same discipline already used for Wi-Fi scanning across the rest of this app.
#pragma once
#include <Arduino.h>

struct McChatMsg {
    char from[32];
    char text[128];
};

void        mcnBegin();        // load or create the node identity; does not touch the radio
void        mcnEnter();        // take over the shared radio, bring the node up, send an advert
void        mcnLeave();        // park the radio in standby, release it for other apps
bool        mcnActive();
void        mcnLoop();         // pump the mesh stack and the RTC clock; call every loop() while active
bool        mcnPoll(McChatMsg &msg);   // true when an incoming public-channel message was decoded
void        mcnSendPublic(const char *text);
void        mcnSendAdvert();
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
