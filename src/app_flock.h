// COPS+ROBBERS: passive Flock ALPR camera detector (Wi-Fi OUI/SSID + BLE name), logs hits to
// /loot/flock/ on the SD card. Signatures live in flock_signatures.{h,cpp}.
#pragma once
#include "app.h"

extern const App appFlock;
void flockBuildUi();
void flockPollScan();     // called from loop() so a Wi-Fi scan can finish after leaving the app
bool flockIsScanning();
