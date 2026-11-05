// Deauth / disassoc flood detector for the T-LoRa-Pager's ESP32-S3 Wi-Fi radio.
//
// Puts the radio in promiscuous mode and watches management frames for deauthentication (subtype 12)
// and disassociation (subtype 10) - the frames a deauth attack sprays to knock clients off Wi-Fi. It
// can lock to one channel or hop across 1..13 to catch an attack on any channel.
//
// Receive only: unlike pmkid.cpp it never transmits. This is the blue-team counterpart to the attack
// tools - it tells you when someone is kicking clients off nearby networks, and what the frames name
// as the sender and the access point.
#pragma once
#include <Arduino.h>
#include "deauth_parse.h"

struct DeauthEvent {
    uint8_t  dst[6], src[6], bssid[6];
    uint16_t reason;
    bool     isDeauth;    // true deauth, false disassoc
    int8_t   rssi;
    uint8_t  channel;     // the channel it was heard on
};

void    deauthBegin();               // create the queue once, at startup
bool    deauthStart(int channel);    // promiscuous mode; channel 0 = hop 1..13, otherwise lock to it
void    deauthStop();                // back to normal STA mode
void    deauthTick();                // call often: advances the channel hop while hopping
bool    deauthPoll(DeauthEvent &ev); // drains one queued frame, if any
uint8_t deauthChannel();             // the channel currently tuned
bool    deauthHopping();             // true while hopping, false while locked to one channel
