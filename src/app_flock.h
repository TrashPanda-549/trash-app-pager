// COPS+ROBBERS: passive Flock ALPR camera detector (Wi-Fi OUI/SSID + BLE name), logs hits to
// /loot/flock/ on the SD card. Signatures live in flock_signatures.{h,cpp}.
#pragma once
#include "app.h"

extern const App appFlock;
void flockBuildUi();
void flockPollScan();     // called from loop() so a Wi-Fi scan can finish after leaving the app
bool flockIsScanning();
// Menu hook: app_settings.cpp's idle auto-Wi-Fi scan passes each result index here, so Flock
// matches found while sitting on the main menu pop up and are logged too.
void flockIdleScanEntry(int i);
