#include "pcapsniff.h"
#include <WiFi.h>
#include <esp_wifi.h>

static QueueHandle_t      queue_     = nullptr;
static volatile bool      running_   = false;
static volatile uint8_t   channel_   = 1;
static volatile uint32_t  dropped_   = 0;
static bool               hop_       = true;
static uint32_t           lastHopMs_ = 0;

static const int      HOP_MIN = 1, HOP_MAX = 13;
static const uint32_t HOP_INTERVAL_MS = 250;

static void IRAM_ATTR onPacket(void *buf, wifi_promiscuous_pkt_type_t type)
{
    if (!running_ || !queue_ || type != WIFI_PKT_MGMT) return;
    const wifi_promiscuous_pkt_t *pkt = (const wifi_promiscuous_pkt_t *)buf;
    uint32_t len = pkt->rx_ctrl.sig_len;
    if (len < 10) return;

    PcapFrame f;
    f.origLen = (uint16_t)len;
    uint32_t n = len > PCAP_SNAP ? PCAP_SNAP : len;
    memcpy(f.raw, pkt->payload, n);
    f.len = (uint8_t)n;
    f.channel = channel_;
    if (xQueueSendFromISR(queue_, &f, nullptr) != pdTRUE) dropped_++;
}

void pcapBegin()
{
    if (!queue_) queue_ = xQueueCreate(16, sizeof(PcapFrame));
}

bool pcapStart(int channel)
{
    if (!queue_) return false;
    xQueueReset(queue_);
    dropped_ = 0;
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

void pcapStop()
{
    running_ = false;
    esp_wifi_set_promiscuous(false);
}

void pcapTick()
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

bool pcapPoll(PcapFrame &f)
{
    if (!queue_) return false;
    return xQueueReceive(queue_, &f, 0) == pdTRUE;
}

uint8_t  pcapChannel() { return channel_; }
bool     pcapHopping() { return hop_; }
uint32_t pcapDropped() { return dropped_; }
