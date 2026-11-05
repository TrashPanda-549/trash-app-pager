#pragma once
#include "app.h"

extern const App appSettings;
void settingsBuildUi();
void settingsLoad();
void settingsSave();
extern uint8_t settingsBrightness;
extern int settingsTimeoutIdx;
extern const uint32_t SETTINGS_TIMEOUT_MS[];
extern const int SETTINGS_TIMEOUT_COUNT;

bool setWifiIsScanning();
void setWifiHandleScanResult();
void autoWifiTick();
void autoWifiStop();

extern bool mcNoteOn;
void mcNoteSave();

