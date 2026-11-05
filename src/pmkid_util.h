#pragma once
#include <stdint.h>
#include <string.h>

struct PmkApSecurity {
    bool hasRsn = false;
    bool hasWpa1 = false;
    bool supportsCcmp = false;
    bool supportsTkip = false;
    bool supportsPsk = false;
    bool supportsSae = false;
    bool mfpRequired = false;
    bool mfpCapable = false;
};

// Parses Tag 48 (RSN) and Tag 221 (WPA) from an 802.11 Beacon / Probe Response frame.
// p points to the start of the 802.11 MAC header.
inline bool pmkParseBeacon(const uint8_t *p, uint32_t len, PmkApSecurity &sec)
{
    if (!p || len < 36) return false;
    // Management frame fixed parameters: 24-byte MAC header + 12-byte fixed parameters
    uint32_t offset = 36;
    while (offset + 2 <= len) {
        uint8_t tag = p[offset];
        uint8_t tagLen = p[offset + 1];
        offset += 2;
        if (offset + tagLen > len) break;

        const uint8_t *d = p + offset;
        if (tag == 0x30 && tagLen >= 14) { // Tag 48: RSN IE
            sec.hasRsn = true;
            uint16_t pwCount = (uint16_t)(d[6] | (d[7] << 8));
            uint32_t pos = 8;
            for (uint16_t i = 0; i < pwCount && pos + 4 <= tagLen; i++, pos += 4) {
                if (d[pos] == 0x00 && d[pos + 1] == 0x0F && d[pos + 2] == 0xAC) {
                    if (d[pos + 3] == 0x04) sec.supportsCcmp = true;
                    else if (d[pos + 3] == 0x02) sec.supportsTkip = true;
                }
            }
            if (pos + 2 <= tagLen) {
                uint16_t akmCount = (uint16_t)(d[pos] | (d[pos + 1] << 8));
                pos += 2;
                for (uint16_t i = 0; i < akmCount && pos + 4 <= tagLen; i++, pos += 4) {
                    if (d[pos] == 0x00 && d[pos + 1] == 0x0F && d[pos + 2] == 0xAC) {
                        if (d[pos + 3] == 0x02) sec.supportsPsk = true;
                        else if (d[pos + 3] == 0x08) sec.supportsSae = true;
                    }
                }
            }
            if (pos + 2 <= tagLen) {
                uint16_t rsnCap = (uint16_t)(d[pos] | (d[pos + 1] << 8));
                sec.mfpCapable = (rsnCap & (1 << 7)) != 0;
                sec.mfpRequired = (rsnCap & (1 << 6)) != 0;
            }
        } else if (tag == 0xDD && tagLen >= 14) { // Tag 221: Vendor Specific
            if (d[0] == 0x00 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 0x01) {
                sec.hasWpa1 = true;
                if (tagLen >= 12) {
                    uint16_t pwCount = (uint16_t)(d[10] | (d[11] << 8));
                    uint32_t pos = 12;
                    for (uint16_t i = 0; i < pwCount && pos + 4 <= tagLen; i++, pos += 4) {
                        if (d[pos] == 0x00 && d[pos + 1] == 0x50 && d[pos + 2] == 0xF2) {
                            if (d[pos + 3] == 0x04) sec.supportsCcmp = true;
                            else if (d[pos + 3] == 0x02) sec.supportsTkip = true;
                        }
                    }
                    if (pos + 2 <= tagLen) {
                        uint16_t akmCount = (uint16_t)(d[pos] | (d[pos + 1] << 8));
                        pos += 2;
                        for (uint16_t i = 0; i < akmCount && pos + 4 <= tagLen; i++, pos += 4) {
                            if (d[pos] == 0x00 && d[pos + 1] == 0x50 && d[pos + 2] == 0xF2) {
                                if (d[pos + 3] == 0x02) sec.supportsPsk = true;
                            }
                        }
                    }
                }
            }
        }
        offset += tagLen;
    }
    return sec.hasRsn || sec.hasWpa1;
}

// Builds the RSN or WPA1 IE buffer to include in the Association Request.
// Returns the number of bytes written to out (max 32).
inline int pmkBuildSecurityIe(const PmkApSecurity &sec, int retry, uint8_t *out)
{
    // If only WPA1 was detected and no RSN
    if (sec.hasWpa1 && !sec.hasRsn) {
        uint8_t cipher = (sec.supportsCcmp && (retry % 2 == 1)) ? 0x04 : (sec.supportsTkip ? 0x02 : 0x04);
        static const uint8_t WPA1_TEMPLATE[] = {
            0xDD, 0x16,                          // Tag 221, len 22
            0x00, 0x50, 0xF2, 0x01,              // OUI MS, Type 1
            0x01, 0x00,                          // Version 1
            0x00, 0x50, 0xF2, 0x02,              // Multicast cipher: TKIP
            0x01, 0x00, 0x00, 0x50, 0xF2, 0x02,  // Unicast cipher count 1: TKIP
            0x01, 0x00, 0x00, 0x50, 0xF2, 0x02   // AKM count 1: PSK
        };
        memcpy(out, WPA1_TEMPLATE, sizeof(WPA1_TEMPLATE));
        out[17] = cipher;
        return (int)sizeof(WPA1_TEMPLATE);
    }

    // Standard RSN IE (Tag 48, len 20)
    uint8_t cipher = 0x04; // CCMP default
    if (sec.supportsTkip && !sec.supportsCcmp) {
        cipher = 0x02; // TKIP only
    } else if (sec.supportsCcmp && sec.supportsTkip && (retry % 2 == 1)) {
        cipher = 0x02; // Alternate to TKIP on odd retries
    }

    uint8_t capByte0 = 0x00;
    uint8_t capByte1 = 0x00;

    uint8_t rsn[22] = {
        0x30, 0x14,                          // Tag 48 (RSN), length 20
        0x01, 0x00,                          // Version 1
        0x00, 0x0F, 0xAC, 0x04,              // Group cipher: CCMP
        0x01, 0x00, 0x00, 0x0F, 0xAC, cipher,// Pairwise cipher count=1: CCMP or TKIP
        0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02,  // AKM count=1: PSK (0x02)
        capByte0, capByte1                   // RSN capabilities
    };
    memcpy(out, rsn, sizeof(rsn));
    return (int)sizeof(rsn);
}

// Checks if an 802.11 management frame is an Authentication frame with Algorithm=3 (SAE)
inline bool pmkIsSaeAuth(const uint8_t *p, uint32_t len, uint16_t &transSeq, uint16_t &status)
{
    if (!p || len < 30) return false;
    uint8_t fcByte0 = p[0];
    uint8_t type11 = (fcByte0 >> 2) & 0x3, subtype = (fcByte0 >> 4) & 0xF;
    if (type11 != 0 || subtype != 11) return false; // 0=mgmt, 11=auth
    uint16_t algo = (uint16_t)(p[24] | (p[25] << 8));
    transSeq = (uint16_t)(p[26] | (p[27] << 8));
    status = (uint16_t)(p[28] | (p[29] << 8));
    return (algo == 3); // 3 = SAE
}

// Builds an 802.11 SAE Commit authentication body to prompt AP SAE response.
// Writes auth body (algo=3, trans=1, status=0, group=19, scalar, element) to out (104 bytes).
inline int pmkBuildSaeCommitBody(uint8_t *out, uint16_t group = 19)
{
    // 2B algo (3=SAE), 2B seq (1=commit), 2B status (0)
    out[0] = 0x03; out[1] = 0x00;
    out[2] = 0x01; out[3] = 0x00;
    out[4] = 0x00; out[5] = 0x00;
    // Group ID: 19 = 0x0013 (NIST P-256)
    out[6] = (uint8_t)(group & 0xFF);
    out[7] = (uint8_t)((group >> 8) & 0xFF);
    // Deterministic non-zero client test scalar (32 bytes)
    for (int i = 0; i < 32; i++) out[8 + i] = (uint8_t)(0x41 + (i % 23));
    // Deterministic client test finite cyclic element (64 bytes)
    for (int i = 0; i < 64; i++) out[40 + i] = (uint8_t)(0x55 + (i % 19));
    return 104;
}


