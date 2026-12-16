// COPS+ROBBERS: passive detector for Flock ALPR cameras (Wi-Fi OUI/SSID + BLE name) and Bluetooth
// card skimmers (BLE name + MAC prefix); logs hits to /loot/cops/ on the SD card. Signatures live
// in detect_signatures.{h,cpp}.
#pragma once
#include "app.h"

extern const App appFlock;
void flockBuildUi();
void flockPollScan();     // called from loop() so a Wi-Fi scan can finish after leaving the app
bool flockIsScanning();
// Menu hook: app_settings.cpp's idle auto-Wi-Fi scan passes each result index here, so Flock
// matches found while sitting on the main menu pop up and are logged too.
void flockIdleScanEntry(int i);
