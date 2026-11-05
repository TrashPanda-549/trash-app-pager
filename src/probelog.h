// Probe-request logger for the T-LoRa-Pager's ESP32-S3 Wi-Fi radio.
//
// Puts the radio in promiscuous mode and captures probe-request frames - the frames clients send when
// hunting for networks they know. Each one names the client's MAC and, when directed, the SSID it is
// looking for, which together reveal nearby devices and their preferred-network lists.
//
// Receive only; nothing is transmitted. Hops channels 1..13 or locks to one, like deauthdet.cpp.
#pragma once
#include <Arduino.h>
#include "probe_parse.h"

struct ProbeEvent {
    uint8_t mac[6];
    char    ssid[33];
    bool    hasSsid;
    int8_t  rssi;
    uint8_t channel;
};

void    probeBegin();               // create the queue once, at startup
bool    probeStart(int channel);    // promiscuous mode; channel 0 = hop 1..13, otherwise lock to it
void    probeStop();                // back to normal STA mode
void    probeTick();                // call often: advances the channel hop while hopping
bool    probePoll(ProbeEvent &ev);  // drains one queued frame, if any
uint8_t probeChannel();
bool    probeHopping();
