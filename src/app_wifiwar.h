// Red-team active Wi-Fi tools: AP stress (deauth), beacon flood, evil twin (clone AP + portal),
// deauth+handshake capture and on-device weak-password check. These TRANSMIT; each gates behind a
// CONFIRM. For networks you own or are authorized to test.
#pragma once
#include "app.h"

extern const App appApStress;
extern const App appBeaconFlood;
extern const App appEvilTwin;
extern const App appDeauthCap;
extern const App appPwTest;

void asBuildUi();
void bfBuildUi();
void etBuildUi();
void dcBuildUi();
void ptBuildUi();

bool asIsScanning();
void asPollScan();
bool etIsScanning();
void etPollScan();
bool dcIsScanning();
void dcPollScan();
bool ptIsScanning();
void ptPollScan();
