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

// ---- NODES filter ----
enum McFilter { MCF_ALL = 0, MCF_FAV = 1, MCF_CHAT = 2, MCF_RPT = 3, MCF_COUNT = 4 };

static inline const char *mcFilterName(int f)
{
    switch (f) {
    case MCF_FAV:  return "FAVORITES";
    case MCF_CHAT: return "CHAT NODES";
    case MCF_RPT:  return "REPEATERS";
    default:       return "ALL";
    }
}

static inline bool mcMatchesFilter(int f, uint8_t type, bool fav)
{
    switch (f) {
    case MCF_FAV:  return fav;
    case MCF_CHAT: return type == 1;
    case MCF_RPT:  return type == 2;
    default:       return true;
    }
}

static inline int mcNextFilter(int f) { return (f + 1) % MCF_COUNT; }

// ---- main-menu note about MeshCore ----
// The Pager only hears MeshCore while MC Chat is open, so direct messages sent at other times are missed. The
// menu says so once the radio has been off a while, and unread messages take priority. Returns 0 for no note,
// 1 for a warning, 2 for unread messages; the text goes in out.
static inline int mcMenuNote(int unread, uint32_t awaySec, int knownNodes, char *out, size_t n)
{
    if (n) out[0] = 0;
    if (unread > 0) {
        snprintf(out, n, "%d UNREAD DM%s - OPEN MC CHAT", unread, unread == 1 ? "" : "S");
        return 2;
    }
    if (knownNodes > 0 && awaySec >= 600) {
        char age[12];
        if (awaySec < 3600) snprintf(age, sizeof(age), "%um", (unsigned)(awaySec / 60));
        else if (awaySec < 86400) snprintf(age, sizeof(age), "%uh", (unsigned)(awaySec / 3600));
        else snprintf(age, sizeof(age), "%ud", (unsigned)(awaySec / 86400));
        snprintf(out, n, "MESHCORE OFF FOR %s - DMS SENT MEANWHILE ARE MISSED", age);
        return 1;
    }
    return 0;
}
