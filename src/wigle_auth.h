// Maps the security labels nodes send ("[WPA2_PSK]", C5 Wardriver and Biscuit styles) to the capability
// strings WiGLE's CSV uses ("[WPA2-PSK-CCMP][ESS]"). Anything not listed (BLE rows, labels that are
// already standard) passes through unchanged. Pure C++ so it can be unit-tested on a PC.
#pragma once
#include <string.h>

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
static inline const char *wigleAuth(const char *s)
{
    static const struct { const char *from, *to; } MAP[] = {
        {"[OPEN]",           "[ESS]"},
        {"[WEP]",            "[WEP][ESS]"},
        {"[WPA_PSK]",        "[WPA-PSK-TKIP][ESS]"},
        {"[WPA2_PSK]",       "[WPA2-PSK-CCMP][ESS]"},
        {"[WPA_WPA2_PSK]",   "[WPA-PSK-TKIP][WPA2-PSK-CCMP][ESS]"},
        {"[WPA2]",           "[WPA2-EAP-CCMP][ESS]"},     // the C5 node uses this label for WPA2-Enterprise
        {"[WPA2_ENTERPRISE]","[WPA2-EAP-CCMP][ESS]"},     // Biscuit's label for the same
        {"[WPA3_PSK]",       "[WPA3-SAE-CCMP][ESS]"},
        {"[WPA2_WPA3_PSK]",  "[WPA2-PSK-CCMP][WPA3-SAE-CCMP][ESS]"},
        {"[WAPI_PSK]",       "[WAPI-PSK][ESS]"},
    };
    for (const auto &m : MAP) if (strcmp(s, m.from) == 0) return m.to;
    return s;
}
