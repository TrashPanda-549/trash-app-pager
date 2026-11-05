// Pure helper: from an 802.11 data frame, work out which client station is talking to which AP, using
// the To-DS / From-DS bits and the address fields. No Arduino or radio dependency, so it is unit-tested
// on a PC (see tests/). Used by the Station List app.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

struct StaInfo {
    bool    valid;
    uint8_t client[6];
    uint8_t bssid[6];
};

// Returns valid=true for an infrastructure data frame between a unicast client and an AP. Ad-hoc,
// WDS (4-address) and group-addressed frames are skipped.
static inline StaInfo staParse(const uint8_t *p, size_t len)
{
    StaInfo s;
    memset(&s, 0, sizeof(s));
    if (len < 24) return s;

    uint8_t type = (p[0] >> 2) & 0x3;   // 2 = data
    if (type != 2) return s;

    uint8_t fc1 = p[1];
    bool toDS = fc1 & 0x01, fromDS = fc1 & 0x02;

    if (toDS && !fromDS) {              // client -> AP: addr1 = BSSID, addr2 = client
        memcpy(s.bssid,  p + 4,  6);
        memcpy(s.client, p + 10, 6);
    } else if (!toDS && fromDS) {       // AP -> client: addr1 = client, addr2 = BSSID
        memcpy(s.client, p + 4,  6);
        memcpy(s.bssid,  p + 10, 6);
    } else {
        return s;                       // ad-hoc (0/0) or WDS (1/1): no single client<->AP pair
    }

    if (s.client[0] & 0x01) return s;   // multicast/broadcast isn't a station
    s.valid = true;
    return s;
}
