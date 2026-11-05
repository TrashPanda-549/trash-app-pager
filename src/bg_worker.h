#pragma once
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>

// Background Core 0 Worker Task:
// Handles continuous GPS UART streaming without dropped sentences, and
// asynchronous non-blocking SD card write batching.

struct BgLogMsg {
    char path[64];
    char line[192];
};

void bgWorkerInit();
bool bgLogQueueLine(const char *path, const char *line);
void bgWorkerFlush();
void gpsLock();
void gpsUnlock();

