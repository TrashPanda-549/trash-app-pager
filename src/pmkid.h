// PMKID / handshake capture engine for the T-LoRa-Pager's ESP32-S3 Wi-Fi radio.
//
// Puts the radio in promiscuous mode on one channel and queues raw 802.11 frames to/from one
// target BSSID (beacons, for its RSN info element, and EAPOL data frames). It can also inject a
// single Open-System Authentication + Association Request using a dynamic RSN/WPA IE matching the
// target AP (supporting standard WPA2-PSK, WPA3 Transition Mode, and TKIP fallback),
// to prompt the AP into starting the 4-way handshake (which carries the PMKID in its first
// message) without needing to wait for - or deauth - a real client.
//
// This only captures and forwards raw frames; it never parses the EAPOL/PMKID fields itself.
// What it hands the app is written straight to a .pcap file, and the actual key-material
// extraction happens on a PC with hcxpcapngtool + hashcat, the normal workflow for this.
//
// WARNING: unlike every other radio module in this project, pmkSendAuth()/pmkSendAssoc() transmit
// frames to a real access point. Only use this against a network you own or are explicitly
// authorized to test.
#pragma once
#include <Arduino.h>
#include "pmkid_util.h"

struct PmkCapEvent {
    bool    isBeacon;     // true: beacon/probe response
    bool    isSae;        // true: WPA3 SAE Auth frame (Commit or Confirm)
    uint16_t len;
    uint8_t raw[384];     // raw 802.11 frame from the MAC header onward
    int8_t  rssi;
};

void pmkBegin();
bool pmkStartCapture(const uint8_t bssid[6], int channel);   // promiscuous mode, filtered to this BSSID
void pmkStopCapture();                                        // back to normal STA mode
void pmkSendAuth(const uint8_t bssid[6], int channel);
void pmkSendSaeCommit(const uint8_t bssid[6], int channel);
void pmkSendAssoc(const uint8_t bssid[6], int channel, const char *ssid, int retry = 0);
bool pmkPoll(PmkCapEvent &ev);                                 // drains one queued frame, if any
const PmkApSecurity &pmkTargetSecurity();
