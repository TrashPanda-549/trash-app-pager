// Wi-Fi side of the Surv Scan app, for the T-LoRa-Pager's ESP32-S3 (2.4 GHz only).
//
// Puts the radio in promiscuous mode, reads beacons, probe responses and probe requests, and queues
// only the frames whose transmitter MAC or SSID matches a signature in survsig.h. Matching runs in the
// Wi-Fi task so the busy 2.4 GHz band can't flood the queue with frames nobody wants.
//
// Receive only; nothing is transmitted. Hops channels 1..13 or locks to one, like probelog.cpp.
#pragma once
#include <Arduino.h>
#include "survsig.h"

struct SurvWifiEvent {
    uint8_t  mac[6];
    char     ssid[33];
    int8_t   rssi;
    uint8_t  channel;
    uint8_t  subtype;     // SURV_SUB_*
    SurvHit  hit;
};

void    survSniffBegin();                 // create the queue once, at startup
bool    survSniffStart(int channel);      // promiscuous mode; channel 0 = hop 1..13, otherwise lock to it
void    survSniffStop();                  // back to normal STA mode
void    survSniffTick();                  // call often: advances the channel hop while hopping
bool    survSniffPoll(SurvWifiEvent &ev); // drains one queued match, if any
uint8_t survSniffChannel();
bool    survSniffHopping();
uint32_t survSniffFrames();               // management frames inspected since start
uint32_t survSniffDropped();              // matches lost because the queue was full
