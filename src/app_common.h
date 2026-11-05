#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <SD.h>
#include <LilyGoLib.h>
#include "app.h"
#include "theme.h"
#include "theme_hook.h"
#include "radio_arbiter.h"

extern bool sdOk;
extern bool upAutoStart;
extern bool jumpToUpload;
extern int  battPct;
extern bool battCharging;

extern uint32_t toastUntil;
extern char     toastText[64];

void batteryTick();

bool fixGood();
bool gpsClockValid();
bool battLow();
void toast(const char *fmt);
String uiSafe(const String &s);
String csvField(const String &s);
bool isWifiScanningActive();

bool openCsv(File &f, char *path, size_t pathSize, const char *prefix, const char *header);
extern const char *WIGLE_HEADER;
extern const char *BLE_HEADER;
#ifndef SerialGPS
#define SerialGPS Serial1
#endif

static const double   MAX_HDOP          = 5.0;   // ignore fixes worse than this
static const uint32_t MAX_FIX_AGE_MS    = 2000;
static const float    ACCURACY_PER_HDOP = 4.0f;
static const int      RELOG_RSSI_DELTA  = 6;

void pcapWriteGlobalHeader(File &f);
void pcapWriteFrame(File &f, const uint8_t *raw, uint32_t len);

