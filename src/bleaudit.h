// Active BLE client for the BLE Audit app: scans for devices, connects to one you pick, and walks its
// GATT table (services + characteristics with their properties) while reporting the connection's
// security (encrypted / authenticated / bonded). For auditing your own BLE gear. Built on the NimBLE
// 2.x client API (the same stack the passive BLE Scan uses). The app pauses the passive scanner while
// this runs, since one radio can only do one thing at a time.
#pragma once
#include <Arduino.h>

struct BaDev { uint8_t mac[6]; char name[24]; int rssi; };
struct BaRow { uint8_t kind; char text[64]; };   // kind: 0 = service, 1 = characteristic

void        baudScan(int ms);                      // blocking active scan; rebuilds the device list
int         baudDevCount();
bool        baudDev(int i, BaDev &d);
bool        baudConnect(int i);                    // blocking connect + GATT discovery; true on success
void        baudDisconnect();
bool        baudConnected();
void        baudSecurity(bool &enc, bool &authn, bool &bonded);
int         baudRowCount();
bool        baudRow(int i, BaRow &r);
const char *baudErr();
