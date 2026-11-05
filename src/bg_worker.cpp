#include "bg_worker.h"
#include <LilyGoLib.h>
#include <SD.h>
#include "app_common.h"

#ifdef ARDUINO

static TaskHandle_t      bgTaskHandle_ = nullptr;
static QueueHandle_t     bgLogQueue_   = nullptr;
static SemaphoreHandle_t gpsMutex_     = nullptr;

void gpsLock()
{
    if (gpsMutex_) xSemaphoreTake(gpsMutex_, portMAX_DELAY);
}

void gpsUnlock()
{
    if (gpsMutex_) xSemaphoreGive(gpsMutex_);
}

bool bgLogQueueLine(const char *path, const char *line)
{
    if (!bgLogQueue_ || !path || !line) return false;
    BgLogMsg msg;
    strncpy(msg.path, path, sizeof(msg.path) - 1);
    msg.path[sizeof(msg.path) - 1] = 0;
    strncpy(msg.line, line, sizeof(msg.line) - 1);
    msg.line[sizeof(msg.line) - 1] = 0;
    return (xQueueSend(bgLogQueue_, &msg, 0) == pdTRUE);
}

/*
 *                          ▄▄▄      ▄▄▄▀▀█▄                   
 *            ▄▄▄▄    ▄▀▀▄ █▀ ██▄▄█▀▀     █▀                   
 *      ▄▄█▀▀▀    ▀▀▄▄█  ██   ▀▀  ▄▄▄  ▄██▄█▀▀▄                
 *   ▄█▀  ▄▄▄█▀▀▀█▄  ██       ▄▄█▀██  ▄██▀    █                
 *  █▀ ▄▄██▄█▀▀▀▀▀          ▀█▄  ▄█  ██▀ ▄██  ▀▀█▄             
 * █   ▀▀   ▄▄▄▄▄▀▀▀▀▀▀▀▀▀▄▄▄  ▀▄█  ██  ▄█▀     █   ▄▄▀▀▀▀▀▀█▄ 
 *  ▀█▄▄██▀▀▀█               █  ▀  ▄█  ██▀ ▄█  █   █▀▄▄█▀▀█▄ ▀█
 *     ▄▀  ▄█▀              ▄█     █  █▀  ▄▀█  █  █ █▀    ▄▀  █
 *     █  ██            ▄▄▀▀  ▄▄  ██    ▄█  ▀▄ █  ▀▄ ▀█  ▄▀  █ 
 *     ▀█  ▀█▄▄▄▄▄▄▄▄▀▀▀   ▄▄▀▀█  ██    ▀▀▄▄ █▄▀█   ▀▀▀▄█  ▄█▀ 
 *       ▀▄▄         ▄▄▄▀▀▀    █  █▀  ██▄  ▀▀▄█ █  ▄▄█▀  ▄█▀   
 *          ▀▀▀▀▀▀▀▀▀          █  ▀  ▀█ █▄██▄▄▄▄█▀▀▀ ▄▄█▀      
 *                       ▄▄▄▄▄▄██▄▄▄  █▄▄█▀▀▀▀   ▄▄█▀▀         
 *                      █▄▄█▀▀▀▀▀███▄▄▄▄▄▄▄██▀▀▀▀
 */
static void bgWorkerTask(void *param)
{
    (void)param;
    File activeFile;
    char activePath[64] = {0};
    uint32_t lastFlushMs = millis();
    uint32_t unwrittenBytes = 0;

    for (;;) {
        // 1. Drain GPS UART
        gpsLock();
        while (SerialGPS.available()) {
            ::instance.gps.encode(SerialGPS.read());
        }
        gpsUnlock();

        // 2. Process SD log batch queue
        BgLogMsg msg;
        while (bgLogQueue_ && xQueueReceive(bgLogQueue_, &msg, 0) == pdTRUE) {
            if (sdOk) {
                if (!activeFile || strcmp(activePath, msg.path) != 0) {
                    if (activeFile) {
                        activeFile.flush();
                        activeFile.close();
                    }
                    strncpy(activePath, msg.path, sizeof(activePath) - 1);
                    activePath[sizeof(activePath) - 1] = 0;
                    activeFile = SD.open(activePath, FILE_APPEND);
                }
                if (activeFile) {
                    activeFile.println(msg.line);
                    unwrittenBytes += strlen(msg.line) + 2;
                }
            }
        }

        // 3. Periodic flush (every 2 seconds or > 4KB unwritten)
        if (activeFile && (millis() - lastFlushMs > 2000 || unwrittenBytes >= 4096)) {
            activeFile.flush();
            lastFlushMs = millis();
            unwrittenBytes = 0;
        }

        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void bgWorkerInit()
{
    if (bgTaskHandle_) return;
    gpsMutex_ = xSemaphoreCreateMutex();
    bgLogQueue_ = xQueueCreate(64, sizeof(BgLogMsg));

    // Pin worker to Core 0 (leaving Core 1 exclusively for UI and app logic)
    xTaskCreatePinnedToCore(
        bgWorkerTask,
        "bg_worker",
        4096,
        nullptr,
        1,   // Priority 1
        &bgTaskHandle_,
        0    // Core 0
    );
}

void bgWorkerFlush()
{
    // Let background worker drain queued entries
    vTaskDelay(pdMS_TO_TICKS(50));
}

#else

void gpsLock() {}
void gpsUnlock() {}
bool bgLogQueueLine(const char *, const char *) { return true; }
void bgWorkerInit() {}
void bgWorkerFlush() {}

#endif

