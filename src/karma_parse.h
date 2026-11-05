// Pure helper: pulls the BSSID and advertised SSID out of an 802.11 probe-response frame. No Arduino
// or radio dependency, so it is unit-tested on a PC (see tests/). Used by the Karma Detect app, which
// flags an AP that answers probe requests for many different SSIDs - the signature of a karma / Wi-Fi
// Pineapple style evil AP.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct ProbeResp {
    bool    valid;
    uint8_t bssid[6];
    char    ssid[33];     // "" for a wildcard/empty SSID element
};

// Returns valid=true only for a management probe-response frame (type 0, subtype 5).
static inline ProbeResp probeRespParse(const uint8_t *p, size_t len)
{
    ProbeResp r;
    memset(&r, 0, sizeof(r));
    if (len < 24) return r;

    uint8_t type    = (p[0] >> 2) & 0x3;
    uint8_t subtype = (p[0] >> 4) & 0xF;
    if (type != 0 || subtype != 5) return r;   // probe response

    memcpy(r.bssid, p + 16, 6);                 // addr3 = BSSID
    // tagged parameters start at offset 36 (24 header + 12 fixed: timestamp, interval, capability)
    if (len >= 38 && p[36] == 0) {
        uint8_t sl = p[37];
        if (sl <= 32 && (size_t)38 + sl <= len) { memcpy(r.ssid, p + 38, sl); r.ssid[sl] = 0; }
    }
    r.valid = true;
    return r;
}
