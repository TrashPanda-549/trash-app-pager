// Passive BLE scanner for the T-LoRa-Pager's ESP32-S3. Listens for advertisements only;
// never connects, pairs or writes to anything.
#pragma once
#include <Arduino.h>

struct BleEvent {
    uint8_t  mac[6];
    char     name[32];      // advertised name, empty if none
    int      rssi;
    uint16_t company;       // Bluetooth SIG company ID from manufacturer data, 0 if none
    bool     isTracker;     // heuristic match below; false positives/negatives are possible
    char     trackerNote[24];
};

void bleBegin();
void bleSetPaused(bool paused);   // true stops the scan (radio off)
bool bleAvailable();
bool blePoll(BleEvent &ev);       // true when a new advertisement was decoded into ev
