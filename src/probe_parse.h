// Pure helper: recognises an 802.11 probe-request management frame and pulls out the client's MAC and
// the SSID it is asking for. No Arduino or radio dependency, so it is unit-tested on a PC (see tests/).
// Used by probelog.cpp.
//
// A probe request is how a device hunts for networks it knows. A directed one names an SSID (revealing
// the device's preferred-network list); a broadcast one carries an empty SSID and asks "anyone there?".
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct ProbeReq {
    uint8_t mac[6];       // addr2: the client doing the probing
    char    ssid[33];     // requested SSID, null-terminated ("" when broadcast or unreadable)
    bool    hasSsid;      // true only for a directed probe with a non-empty, readable SSID
};

// Looks at a raw 802.11 frame (from the MAC header onward). Returns true and fills `out` for any probe
// request; returns false for anything else. A malformed or over-long SSID element is treated as no SSID
// rather than rejecting the frame, so the client MAC is still reported.
static inline bool probeParse(const uint8_t *p, size_t len, ProbeReq &out)
{
    if (len < 24) return false;
    uint8_t type    = (p[0] >> 2) & 0x3;   // 0 = management
    uint8_t subtype = (p[0] >> 4) & 0xF;   // 4 = probe request
    if (type != 0 || subtype != 4) return false;

    memcpy(out.mac, p + 10, 6);            // addr2 = transmitter = the client
    out.ssid[0] = 0;
    out.hasSsid = false;

    // Tagged parameters start at offset 24; a probe request's first element is the SSID (tag 0).
    if (len >= 26 && p[24] == 0) {
        uint8_t slen = p[25];
        if (slen <= 32 && (size_t)26 + slen <= len) {
            memcpy(out.ssid, p + 26, slen);
            out.ssid[slen] = 0;
            out.hasSsid = (slen > 0);
        }
    }
    return true;
}
