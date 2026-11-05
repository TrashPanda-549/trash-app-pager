// Transmit side of the authorized Wi-Fi test tools (AP Stress, Beacon Flood) for the T-LoRa-Pager's
// ESP32-S3 radio. Builds frames with frame_build.h and sends them with esp_wifi_80211_tx.
//
// WARNING: unlike the detector/logger apps, these functions transmit. The tools that call them are for
// a network you own or are explicitly authorized to test.
#pragma once
#include <Arduino.h>

// Bracket a transmit session. Raw injection and channel changes are most reliable with promiscuous
// mode on (the same path pmkid.cpp uses), so an app enables it before sending and disables it after.
void waTxBegin();
void waTxEnd();

// Send one deauth frame to the broadcast address on behalf of access point `ap`, on `channel`. Returns
// true if the driver accepted the frame. The caller decides how often to call this.
bool waSendDeauth(const uint8_t ap[6], uint8_t channel, uint16_t reason);

// Send one beacon advertising open network `ssid` from `bssid` on `channel`.
bool waSendBeacon(const char *ssid, const uint8_t bssid[6], uint8_t channel);
