#include "survsniff.h"
#include <WiFi.h>
#include <esp_wifi.h>

static QueueHandle_t     queue_     = nullptr;
static volatile bool     running_   = false;
static volatile uint8_t  channel_   = 1;
static bool              hop_       = true;
static uint32_t          lastHopMs_ = 0;
static volatile uint32_t frames_    = 0;
static volatile uint32_t dropped_   = 0;

static const int      HOP_MIN = 1, HOP_MAX = 13;
static const uint32_t HOP_INTERVAL_MS = 250;

// Runs in the Wi-Fi task for every management frame, so it only parses, matches and queues.
static void onPacket(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (!running_ || !queue_ || type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    SurvFrame fr;
    if (!survMgmtParse(pkt->payload, pkt->rx_ctrl.sig_len, fr)) return;
    frames_ = frames_ + 1;

    SurvHit hit = survClassifyWifi(fr.mac, fr.ssid, fr.subtype);
    if (hit.cat == SV_NONE) return;

    SurvWifiEvent ev{};
    memcpy(ev.mac, fr.mac, 6);
    memcpy(ev.ssid, fr.ssid, sizeof(ev.ssid));
    ev.rssi    = pkt->rx_ctrl.rssi;
    ev.channel = channel_;
    ev.subtype = fr.subtype;
    ev.hit     = hit;
    if (xQueueSend(queue_, &ev, 0) != pdTRUE) dropped_ = dropped_ + 1;
}

void survSniffBegin()
{
    if (!queue_) queue_ = xQueueCreate(32, sizeof(SurvWifiEvent));
}

bool survSniffStart(int channel)
{
    if (!queue_) return false;
    xQueueReset(queue_);
    hop_     = (channel == 0);
    channel_ = hop_ ? HOP_MIN : (uint8_t)channel;
    frames_  = 0;
    dropped_ = 0;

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

void survSniffStop()
{
    running_ = false;
    esp_wifi_set_promiscuous(false);
}

void survSniffTick()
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

bool survSniffPoll(SurvWifiEvent &ev)
{
    if (!queue_) return false;
    return xQueueReceive(queue_, &ev, 0) == pdTRUE;
}

uint8_t  survSniffChannel() { return channel_; }
bool     survSniffHopping() { return hop_; }
uint32_t survSniffFrames()  { return frames_; }
uint32_t survSniffDropped() { return dropped_; }
