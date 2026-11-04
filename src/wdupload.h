// Uploads finished WiGLE-format CSVs from /loot/wardrive to WiGLE and WDGWars over HTTPS.
// Credentials are kept in NVS (flash), never in the firmware image or the repo. To enter them, put
// any of these one-line text files in /loot on the SD card; they're imported and then deleted:
//   wigle_api_name.txt   wigle_api_token.txt   (from your WiGLE account page, "API Token")
//   wdg_key.txt                                  (your WDGWars API key)
#pragma once
#include <Arduino.h>

enum WdService : char { WDUP_WIGLE = 'W', WDUP_WDG = 'D' };

int  wdupImportKeys();                       // SD key files -> NVS, then delete them; returns how many were imported
bool wdupHasKey(WdService s);

// Files in /loot/wardrive (wardrive-, ble-, core-*.csv) bigger than minBytes that haven't gone to `s` yet.
int  wdupPending(WdService s, size_t minBytes);
int  wdupCollect(WdService s, size_t minBytes, String *out, int max);          // fills out[], returns the count

// Waits for a valid clock (NTP, falling back to GPS time already set by the caller) - TLS needs it.
bool wdupClockOk();
void wdupStartNtp();

// Uploads one file. ok=true on success (and the file is remembered as uploaded); msg is a short reason.
bool wdupUpload(WdService s, const String &name, String &msg);
