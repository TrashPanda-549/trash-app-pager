#pragma once
#include <lvgl.h>
#include "app.h"
#include "ble.h"
#include "psram_alloc.h"

extern const App appBle;
void bleBuildUi();
void bleCloseFiles();
void bleHandle(const BleEvent &ev);

extern uint32_t bleTrackers;
extern uint32_t lastTrackerMs;
extern lv_obj_t *trkBadge;

extern psram_unordered_map<uint64_t, int8_t> bleSeen;
extern psram_unordered_map<uint64_t, bool>   bleTrackerSeen;
