#include "probelog.h"
#include <WiFi.h>
#include <esp_wifi.h>

static QueueHandle_t    queue_     = nullptr;
static volatile bool    running_   = false;
static volatile uint8_t channel_   = 1;
static bool             hop_       = true;
static uint32_t         lastHopMs_ = 0;

static const int      HOP_MIN = 1, HOP_MAX = 13;
static const uint32_t HOP_INTERVAL_MS = 250;

static void IRAM_ATTR onPacket(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (!running_ || !queue_ || type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    ProbeReq pr;
    if (!probeParse(pkt->payload, pkt->rx_ctrl.sig_len, pr)) return;

    ProbeEvent ev{};
    memcpy(ev.mac, pr.mac, 6);
    memcpy(ev.ssid, pr.ssid, sizeof(ev.ssid));
    ev.hasSsid  = pr.hasSsid;
    ev.rssi     = pkt->rx_ctrl.rssi;
    ev.channel  = channel_;
    xQueueSendFromISR(queue_, &ev, nullptr);
}

void probeBegin()
{
    if (!queue_) queue_ = xQueueCreate(32, sizeof(ProbeEvent));
}

bool probeStart(int channel)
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

void probeStop()
{
    running_ = false;
    esp_wifi_set_promiscuous(false);
}

void probeTick()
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

bool probePoll(ProbeEvent &ev)
{
    if (!queue_) return false;
    return xQueueReceive(queue_, &ev, 0) == pdTRUE;
}

uint8_t probeChannel() { return channel_; }
bool    probeHopping() { return hop_; }
