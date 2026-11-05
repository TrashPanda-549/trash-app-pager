// Pure helper: recognises an 802.11 deauthentication or disassociation management frame and pulls
// out its three addresses and reason code. No Arduino or radio dependency, so it is unit-tested on a
// PC (see tests/). Used by deauthdet.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct DeauthFrame {
    bool     isDeauth;    // true: deauth (subtype 12); false: disassoc (subtype 10)
    uint8_t  dst[6];      // addr1: receiver - the station being kicked off (often broadcast)
    uint8_t  src[6];      // addr2: transmitter - who the frame says sent it
    uint8_t  bssid[6];    // addr3: the AP the frame claims to be about
    uint16_t reason;      // 802.11 reason code, or 0 if the frame is too short to carry one
};

// Looks at a raw 802.11 frame (from the MAC header onward). Returns true and fills `out` only for a
// deauth or disassoc management frame; returns false for anything else (other types, runts).
static inline bool deauthParse(const uint8_t *p, size_t len, DeauthFrame &out)
{
    if (len < 24) return false;                 // shorter than a management header
    uint8_t type    = (p[0] >> 2) & 0x3;        // 0 = management
    uint8_t subtype = (p[0] >> 4) & 0xF;        // 12 = deauth, 10 = disassoc
    if (type != 0) return false;
    if (subtype != 12 && subtype != 10) return false;
    out.isDeauth = (subtype == 12);
    memcpy(out.dst,   p + 4,  6);
    memcpy(out.src,   p + 10, 6);
    memcpy(out.bssid, p + 16, 6);
    out.reason = (len >= 26) ? (uint16_t)(p[24] | (p[25] << 8)) : 0;   // fixed field after the 24-byte header
    return true;
}
