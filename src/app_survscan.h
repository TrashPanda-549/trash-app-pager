// Surv Scan: passive detector for surveillance gear (Axon, Flock, Cradlepoint) and card-skimmer
// Bluetooth modules. Listens on BLE and 2.4 GHz Wi-Fi at the same time; never transmits or connects.
#pragma once
#include "app.h"

extern const App appSurvScan;
void svBuildUi();
