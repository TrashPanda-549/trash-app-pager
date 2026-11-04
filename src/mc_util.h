// Small pure helpers for the MeshCore screens, with no Arduino or radio dependencies so they can be
// unit-tested on a PC (see tests/).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

// "45s", "12m", "3h", "2d". Anything under 5 seconds is "now".
static inline void mcAgeText(uint32_t sec, char *out, size_t n)
{
    if (n == 0) return;
    if (sec < 5)            snprintf(out, n, "now");
    else if (sec < 60)      snprintf(out, n, "%us", (unsigned)sec);
    else if (sec < 3600)    snprintf(out, n, "%um", (unsigned)(sec / 60));
    else if (sec < 86400)   snprintf(out, n, "%uh", (unsigned)(sec / 3600));
    else                    snprintf(out, n, "%ud", (unsigned)(sec / 86400));
}

// Advert type byte (ADV_TYPE_* in the MeshCore library) as a short label for the list.
static inline const char *mcTypeName(uint8_t type)
{
    switch (type) {
    case 1:  return "CHT";
    case 2:  return "RPT";
    case 3:  return "ROM";
    case 4:  return "SNS";
    default: return "???";
    }
}

// Only chat nodes can be sent a direct message (repeaters and sensors don't chat; rooms need a login).
static inline bool mcCanDm(uint8_t type) { return type == 1; }

// Truncates to at most maxChars characters, replacing the last three with "..." when it cut something.
// out must hold maxChars + 1 bytes.
static inline void mcClip(const char *in, char *out, size_t maxChars)
{
    size_t i = 0;
    while (in[i] && i < maxChars) { out[i] = in[i]; i++; }
    if (in[i] && maxChars >= 3) { out[maxChars - 3] = out[maxChars - 2] = out[maxChars - 1] = '.'; }
    out[i] = 0;
}

// Fixed-point "lat/lon * 1e6" to degrees, for display.
static inline double mcDegrees(int32_t micro) { return micro / 1000000.0; }

// The node clock never starts below this (2025-01-01). Earlier builds sent adverts stamped from a 2024 base plus
// uptime, so any later advert must be stamped above all of those or other nodes drop it as a replay.
static const uint32_t MC_CLOCK_FLOOR = 1735689600u;
static inline uint32_t mcClockBase(uint32_t volatileNow) { return volatileNow < MC_CLOCK_FLOOR ? MC_CLOCK_FLOOR : volatileNow; }

// Saved-time rule for the node clock: never start below the last time we used, so adverts always carry a
// newer timestamp than the ones other nodes stored from us before a reboot.
static inline uint32_t mcStartTime(uint32_t volatileNow, uint32_t savedLast)
{
    return savedLast >= volatileNow ? savedLast + 1 : volatileNow;
}
