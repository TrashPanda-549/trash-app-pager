// Pure helpers for WD Core with no Arduino or radio dependencies, so they can be unit-tested on a PC
// (see tests/). Used by wdcore.cpp.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const int WD_TEXT_MAX = 200;      // longest record text a node packet can carry

struct WdRecord {
    uint8_t  bssid[6];
    bool     ble;
    char     ssid[33];
    char     security[40];
    int      channel;
    int      rssi;
    uint8_t  nodeMac[6];
};

// "BSSID,SSID,security,channel,RSSI,W" (or B for BLE). Parsed from the right so an SSID containing
// commas still comes through; a BLE row has an empty SSID. Returns false for anything that isn't a record.
static inline bool wdParseLine(const char *text, size_t n, WdRecord &out)
{
    char buf[WD_TEXT_MAX + 1];
    if (n > (size_t)WD_TEXT_MAX) n = WD_TEXT_MAX;
    memcpy(buf, text, n);
    buf[n] = 0;
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;

    int first = -1;
    for (size_t i = 0; i < n; i++) if (buf[i] == ',') { first = (int)i; break; }
    if (first < 0) return false;

    int c[4];                                   // the last four commas; c[3] is the final one
    int found = 0;
    for (int i = (int)n - 1; i >= 0 && found < 4; i--)
        if (buf[i] == ',') c[3 - found++] = i;
    if (found < 4 || c[0] <= first) return false;   // fewer than the 5 commas a record has

    buf[first] = 0;
    for (int k = 0; k < 4; k++) buf[c[k]] = 0;
    unsigned b[6];
    if (sscanf(buf, "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return false;
    for (int i = 0; i < 6; i++) out.bssid[i] = (uint8_t)b[i];
    snprintf(out.ssid, sizeof(out.ssid), "%s", buf + first + 1);
    snprintf(out.security, sizeof(out.security), "%s", buf + c[0] + 1);
    out.channel = atoi(buf + c[1] + 1);
    out.rssi    = atoi(buf + c[2] + 1);
    out.ble     = buf[c[3] + 1] == 'B';
    return true;
}

/*
 *                          ▄▄▄      ▄▄▄▀▀█▄                   
 *            ▄▄▄▄    ▄▀▀▄ █▀ ██▄▄█▀▀     █▀                   
 *      ▄▄█▀▀▀    ▀▀▄▄█  ██   ▀▀  ▄▄▄  ▄██▄█▀▀▄                
 *   ▄█▀  ▄▄▄█▀▀▀█▄  ██       ▄▄█▀██  ▄██▀    █                
 *  █▀ ▄▄██▄█▀▀▀▀▀          ▀█▄  ▄█  ██▀ ▄██  ▀▀█▄             
 * █   ▀▀   ▄▄▄▄▄▀▀▀▀▀▀▀▀▀▄▄▄  ▀▄█  ██  ▄█▀     █   ▄▄▀▀▀▀▀▀█▄ 
 *  ▀█▄▄██▀▀▀█               █  ▀  ▄█  ██▀ ▄█  █   █▀▄▄█▀▀█▄ ▀█
 *     ▄▀  ▄█▀              ▄█     █  █▀  ▄▀█  █  █ █▀    ▄▀  █
 *     █  ██            ▄▄▀▀  ▄▄  ██    ▄█  ▀▄ █  ▀▄ ▀█  ▄▀  █ 
 *     ▀█  ▀█▄▄▄▄▄▄▄▄▀▀▀   ▄▄▀▀█  ██    ▀▀▄▄ █▄▀█   ▀▀▀▄█  ▄█▀ 
 *       ▀▄▄         ▄▄▄▀▀▀    █  █▀  ██▄  ▀▀▄█ █  ▄▄█▀  ▄█▀   
 *          ▀▀▀▀▀▀▀▀▀          █  ▀  ▀█ █▄██▄▄▄▄█▀▀▀ ▄▄█▀      
 *                       ▄▄▄▄▄▄██▄▄▄  █▄▄█▀▀▀▀   ▄▄█▀▀         
 *                      █▄▄█▀▀▀▀▀███▄▄▄▄▄▄▄██▀▀▀▀
 */
// The k-th of n nodes (0-based) gets channel indices [start, end] of a numCh-long list, split evenly.
// With more nodes than channels some get a single shared channel; end is never below start.
static inline void wdSplitChannels(int k, int n, int numCh, uint8_t &start, uint8_t &end)
{
    if (n < 1) n = 1;
    int s = (k * numCh) / n;
    int e = (((k + 1) * numCh) / n) - 1;
    if (e < s) e = s;
    if (s > numCh - 1) s = numCh - 1;
    if (e > numCh - 1) e = numCh - 1;
    start = (uint8_t)s;
    end = (uint8_t)e;
}
