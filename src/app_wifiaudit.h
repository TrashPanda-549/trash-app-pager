// Blue-team passive Wi-Fi monitors: deauth-flood detector, probe-request logger, new-device watch,
// PCAP sniffer, beacon-anomaly detector, station list and karma detector. Receive only.
#pragma once
#include "app.h"

extern const App appDeauthDet;
extern const App appProbeLog;
extern const App appNewDev;
extern const App appPcapSniff;
extern const App appBeaconAnom;
extern const App appStationList;
extern const App appKarmaDet;

void deauthBuildUi();
void probeBuildUi();
void ndwBuildUi();
void psBuildUi();
void baBuildUi();
void slBuildUi();
void kdBuildUi();

bool ndwIsScanning();
void ndwPollScan();
bool baIsScanning();
void baPollScan();
