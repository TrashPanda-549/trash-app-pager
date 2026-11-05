// Pure helper: reads an AP's beacon (or probe response) and reports whether it advertises 802.11w /
// Protected Management Frames (PMF) - the only real defence against deauth/disassoc attacks. No Arduino
// or radio dependency, so it is unit-tested on a PC (see tests/). Used by the PMF Check app.
//
// PMF lives in the RSN information element's RSN Capabilities field: bit 6 = MFPR (required), bit 7 =
// MFPC (capable). An AP with neither can be knocked off with deauths; "required" is fully hardened.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct PmfInfo {
    bool    valid;        // a beacon / probe-response management frame
    uint8_t bssid[6];
    char    ssid[33];
    bool    hasRsn;       // RSN IE present (i.e. WPA2/WPA3 rather than open/WEP/WPA1)
    bool    mfpc;         // management frame protection capable
    bool    mfpr;         // management frame protection required
};

static inline PmfInfo pmfParse(const uint8_t *p, size_t len)
{
    PmfInfo o;
    memset(&o, 0, sizeof(o));
    if (len < 36) return o;

    uint8_t type    = (p[0] >> 2) & 0x3;
    uint8_t subtype = (p[0] >> 4) & 0xF;
    if (type != 0 || (subtype != 8 && subtype != 5)) return o;   // beacon or probe response
    memcpy(o.bssid, p + 16, 6);
    o.valid = true;

    size_t i = 36;   // tagged parameters follow the 24-byte header + 12-byte fixed fields
    while (i + 2 <= len) {
        uint8_t id = p[i], l = p[i + 1];
        if (i + 2 + (size_t)l > len) break;
        const uint8_t *d = p + i + 2;
        if (id == 0) {                                    // SSID element
            uint8_t sl = l > 32 ? 32 : l;
            memcpy(o.ssid, d, sl);
            o.ssid[sl] = 0;
        } else if (id == 48) {                            // RSN element
            o.hasRsn = true;
            if (l >= 8) {
                uint16_t pc = (uint16_t)(d[6] | (d[7] << 8));         // pairwise cipher count
                size_t off = 8 + 4 * (size_t)pc;
                if (off + 2 <= l) {
                    uint16_t ac = (uint16_t)(d[off] | (d[off + 1] << 8));   // AKM suite count
                    off += 2 + 4 * (size_t)ac;
                    if (off + 2 <= l) {
                        uint16_t caps = (uint16_t)(d[off] | (d[off + 1] << 8));
                        o.mfpr = (caps >> 6) & 1;
                        o.mfpc = (caps >> 7) & 1;
                    }
                }
            }
        }
        i += 2 + l;
    }
    return o;
}
