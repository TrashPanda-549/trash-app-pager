// Pure helpers that lay out libpcap file bytes - the global file header and each packet's record
// header - so a promiscuous capture can be written to an SD card and opened in Wireshark or fed to
// hcxpcapngtool / hashcat. No Arduino or SD dependency, so the byte layout is unit-tested on a PC
// (see tests/). Used by the PCAP Sniffer app.
//
// Classic .pcap format, little-endian. Link type 105 (DLT_IEEE802_11) means each record is a raw
// 802.11 frame with no radiotap header.
#pragma once
#include <stdint.h>
#include <stddef.h>

static const uint32_t PCAP_MAGIC          = 0xA1B2C3D4;
static const uint32_t PCAP_DLT_IEEE802_11 = 105;
static const size_t   PCAP_GLOBAL_LEN     = 24;
static const size_t   PCAP_RECORD_LEN     = 16;

static inline void pcapPutU16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v & 0xFF);
    b[1] = (uint8_t)((v >> 8) & 0xFF);
}

static inline void pcapPutU32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)(v & 0xFF);
    b[1] = (uint8_t)((v >> 8) & 0xFF);
    b[2] = (uint8_t)((v >> 16) & 0xFF);
    b[3] = (uint8_t)((v >> 24) & 0xFF);
}

// 24-byte global header, written once at the start of the file.
static inline void pcapGlobalHeader(uint8_t *b, uint32_t snaplen, uint32_t linktype)
{
    pcapPutU32(b + 0,  PCAP_MAGIC);
    pcapPutU16(b + 4,  2);            // version major
    pcapPutU16(b + 6,  4);            // version minor
    pcapPutU32(b + 8,  0);            // thiszone (GMT offset)
    pcapPutU32(b + 12, 0);            // sigfigs
    pcapPutU32(b + 16, snaplen);      // max captured length per packet
    pcapPutU32(b + 20, linktype);
}

// 16-byte record header, written before each packet's bytes.
static inline void pcapRecordHeader(uint8_t *b, uint32_t tsSec, uint32_t tsUsec, uint32_t inclLen, uint32_t origLen)
{
    pcapPutU32(b + 0,  tsSec);
    pcapPutU32(b + 4,  tsUsec);
    pcapPutU32(b + 8,  inclLen);      // bytes actually stored
    pcapPutU32(b + 12, origLen);      // bytes the frame originally had
}
