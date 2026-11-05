// Audit Report: scans Wi-Fi, classifies AP security and writes a findings report to the SD card.
// Receive only.
#pragma once
#include "app.h"

extern const App appAudit;
void auBuildUi();
bool auIsScanning();
void auPollScan();
