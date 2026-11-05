// Shared promiscuous raw-frame capture for the passive monitor apps (Station List, Karma Detect).
// Queues whole 802.11 frames (truncated to 256 bytes) that the app parses with its own pure helper.
// Receive only. One app uses it at a time; call rawcapStart with the promiscuous filter mask you want
// (WIFI_PROMIS_FILTER_MASK_DATA or ..._MGMT). Hops channels 1..13 or locks to one, like deauthdet.cpp.
#pragma once
#include <Arduino.h>

static const int RAWCAP_SNAP = 256;

struct RawFrame {
    uint16_t len;
    uint8_t  channel;
    uint8_t  raw[RAWCAP_SNAP];
};

void     rawcapBegin();
bool     rawcapStart(uint32_t filterMask, int channel);   // channel 0 = hop 1..13
void     rawcapStop();
void     rawcapTick();
bool     rawcapPoll(RawFrame &f);
uint8_t  rawcapChannel();
bool     rawcapHopping();
