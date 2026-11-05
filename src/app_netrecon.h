#pragma once
#include "app.h"

extern const App appNetRecon;
void netBuildUi();
void netLoadCreds();

extern char netSsid[33];
extern char netPass[65];
extern bool netCredsOk;

