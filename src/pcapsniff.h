// Promiscuous 802.11 management-frame capture for the PCAP Sniffer app. Queues raw frames that the app
// writes to an SD .pcap file (see pcap.h) for Wireshark / hcxpcapngtool. Receive only.
//
// Management frames only, to keep the SD write rate and queue manageable; data-frame capture would
// flood both. Hops channels 1..13 or locks to one, like deauthdet.cpp.
#pragma once
#include <Arduino.h>

static const int PCAP_SNAP = 256;   // bytes captured per frame (snap length)

struct PcapFrame {
    uint8_t  len;                   // bytes stored in raw[] (<= PCAP_SNAP)
    uint16_t origLen;               // the frame's original length before truncation
    uint8_t  channel;
    uint8_t  raw[PCAP_SNAP];
};

void     pcapBegin();               // create the queue once, at startup
bool     pcapStart(int channel);    // promiscuous; channel 0 = hop 1..13, otherwise lock
void     pcapStop();
void     pcapTick();                // call often: advances the channel hop while hopping
bool     pcapPoll(PcapFrame &f);    // drains one queued frame, if any
uint8_t  pcapChannel();
bool     pcapHopping();
uint32_t pcapDropped();             // frames dropped because the queue was full
