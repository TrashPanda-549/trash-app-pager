#include "deauthdet.h"
#include <WiFi.h>
#include <esp_wifi.h>

static QueueHandle_t    queue_     = nullptr;
static volatile bool    running_   = false;
static volatile uint8_t channel_   = 1;
static bool             hop_       = true;
static uint32_t         lastHopMs_ = 0;

static const int      HOP_MIN = 1, HOP_MAX = 13;   // 2.4 GHz channels to sweep while hopping
static const uint32_t HOP_INTERVAL_MS = 250;

static void IRAM_ATTR onPacket(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (!running_ || !queue_ || type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    DeauthFrame f;
    if (!deauthParse(pkt->payload, pkt->rx_ctrl.sig_len, f)) return;

    DeauthEvent ev{};
    memcpy(ev.dst,   f.dst,   6);
    memcpy(ev.src,   f.src,   6);
    memcpy(ev.bssid, f.bssid, 6);
    ev.reason   = f.reason;
    ev.isDeauth = f.isDeauth;
    ev.rssi     = pkt->rx_ctrl.rssi;
    ev.channel  = channel_;
    xQueueSendFromISR(queue_, &ev, nullptr);
}

void deauthBegin()
{
    if (!queue_) queue_ = xQueueCreate(32, sizeof(DeauthEvent));
}

bool deauthStart(int channel)
{
    if (!queue_) return false;
    xQueueReset(queue_);
    hop_     = (channel == 0);
    channel_ = hop_ ? HOP_MIN : (uint8_t)channel;

    esp_wifi_set_promiscuous(false);
    wifi_promiscuous_filter_t filter = {WIFI_PROMIS_FILTER_MASK_MGMT};
    esp_wifi_set_promiscuous_filter(&filter);
    esp_wifi_set_promiscuous_rx_cb(&onPacket);
    if (esp_wifi_set_promiscuous(true) != ESP_OK) return false;
    esp_wifi_set_channel(channel_, WIFI_SECOND_CHAN_NONE);
    lastHopMs_ = millis();
    running_   = true;
    return true;
}

void deauthStop()
{
    running_ = false;
    esp_wifi_set_promiscuous(false);
}

void deauthTick()
{
    if (!running_ || !hop_) return;
    uint32_t now = millis();
    if (now - lastHopMs_ < HOP_INTERVAL_MS) return;
    lastHopMs_ = now;
    uint8_t c = channel_ + 1;
    if (c > HOP_MAX) c = HOP_MIN;
    channel_ = c;
    esp_wifi_set_channel(channel_, WIFI_SECOND_CHAN_NONE);
}

bool deauthPoll(DeauthEvent &ev)
{
    if (!queue_) return false;
    return xQueueReceive(queue_, &ev, 0) == pdTRUE;
}

uint8_t deauthChannel() { return channel_; }
bool    deauthHopping() { return hop_; }
