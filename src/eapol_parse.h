// Pure helper: pulls the WPA 4-way-handshake fields out of a raw 802.11 data frame that carries an
// EAPOL-Key message. No Arduino or radio dependency, so it is unit-tested on a PC (see tests/). Used by
// the PW Test app to assemble a handshake from captured frames.
//
// It reports the handshake message's role from the Key Information flags (ACK/MIC/Install), the nonce
// it carries, the MIC, and where the EAPOL-Key frame sits inside the 802.11 frame - enough for the PW
// Test app to take message 1's ANonce and message 2's SNonce + MIC and run wpa_crack.h over them.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct EapolKey {
    bool     valid;
    uint8_t  version;       // key descriptor version (Key Info bits 0-2): 2 = HMAC-SHA1 MIC
    bool     pairwise, install, ack, mic;
    uint8_t  nonce[32];     // ANonce (message 1) or SNonce (message 2)
    uint8_t  keyMic[16];    // the MIC field as captured (zero on message 1)
    uint8_t  a1[6], a2[6];  // 802.11 addr1 (receiver), addr2 (transmitter)
    uint16_t eapolOffset;   // where the EAPOL-Key frame starts inside the 802.11 frame
    uint16_t eapolLen;      // full EAPOL-Key frame length (4-byte header + body)
    uint16_t micFieldOffset;// absolute offset of the 16-byte MIC field within the 802.11 frame
};

// Returns valid=true only for an EAPOL-Key frame. `p` points at the 802.11 MAC header; `len` is the
// captured length. A frame too short to hold the whole EAPOL-Key body is rejected (valid=false), since
// the MIC can only be checked over the complete frame.
static inline EapolKey eapolParse(const uint8_t *p, size_t len)
{
    EapolKey k;
    memset(&k, 0, sizeof(k));
    if (len < 24) return k;

    uint8_t type    = (p[0] >> 2) & 0x3;   // 2 = data
    uint8_t subtype = (p[0] >> 4) & 0xF;
    if (type != 2) return k;

    uint8_t fc1 = p[1];
    bool toDS = fc1 & 0x01, fromDS = fc1 & 0x02;
    size_t hdr = 24;
    if (subtype & 0x08) hdr += 2;          // QoS Control present on QoS-data subtypes
    if (toDS && fromDS) hdr += 6;          // 4-address (WDS) frames carry addr4

    if (len < hdr + 8) return k;
    const uint8_t *llc = p + hdr;          // LLC/SNAP: AA AA 03 00 00 00 88 8E (EAPOL)
    if (llc[0] != 0xAA || llc[1] != 0xAA || llc[2] != 0x03 ||
        llc[3] != 0x00 || llc[4] != 0x00 || llc[5] != 0x00 || llc[6] != 0x88 || llc[7] != 0x8E) return k;

    size_t e = hdr + 8;                    // EAPOL header start
    if (len < e + 99) return k;            // need through the key-data-length field
    if (p[e + 1] != 3) return k;           // EAPOL type 3 = EAPOL-Key

    uint16_t eapolLen = (uint16_t)(4 + ((p[e+2] << 8) | p[e+3]));
    if (len < e + eapolLen) return k;      // whole key frame must be present for a MIC check

    uint16_t ki = (uint16_t)((p[e+5] << 8) | p[e+6]);   // Key Information, big-endian
    k.version  = ki & 0x0007;
    k.pairwise = (ki >> 3) & 1;
    k.install  = (ki >> 6) & 1;
    k.ack      = (ki >> 7) & 1;
    k.mic      = (ki >> 8) & 1;

    memcpy(k.nonce,  p + e + 17, 32);      // Key Nonce
    memcpy(k.keyMic, p + e + 81, 16);      // Key MIC
    memcpy(k.a1, p + 4, 6);
    memcpy(k.a2, p + 10, 6);
    k.eapolOffset    = (uint16_t)e;
    k.eapolLen       = eapolLen;
    k.micFieldOffset = (uint16_t)(e + 81);
    k.valid = true;
    return k;
}
