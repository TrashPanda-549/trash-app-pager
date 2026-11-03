#include "ble.h"
#include <NimBLEDevice.h>

static NimBLEScan      *scan_ = nullptr;
static QueueHandle_t    queue_ = nullptr;
static bool             running_ = false;

// Heuristic tracker flags from the Bluetooth SIG company ID in manufacturer data, plus Apple's
// "Find My" advertisement type byte (0x12). These identify the maker, not a specific product, so
// treat a match as "worth a look", not a confirmed tracker.
struct KnownMaker { uint16_t id; const char *note; };
static const KnownMaker TRACKER_MAKERS[] = {
    {0x004C, "APPLE"},     // further qualified below by the Find My type byte
    {0x00C4, "TILE?"},
    {0x0075, "SAMSUNG?"},  // SmartTag
};

class ScanCB : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice *d) override
    {
        if (!queue_) return;
        BleEvent ev{};
        memcpy(ev.mac, d->getAddress().getVal(), 6);
        ev.rssi = d->getRSSI();
        std::string nm = d->getName();
        strncpy(ev.name, nm.c_str(), sizeof(ev.name) - 1);

        if (d->haveManufacturerData()) {
            std::string m = d->getManufacturerData();
            if (m.size() >= 2) {
                ev.company = (uint8_t)m[0] | ((uint8_t)m[1] << 8);
                for (auto &k : TRACKER_MAKERS) {
                    if (k.id != ev.company) continue;
                    ev.isTracker = true;
                    strncpy(ev.trackerNote, k.note, sizeof(ev.trackerNote) - 1);
                    if (ev.company == 0x004C && m.size() >= 3 && (uint8_t)m[2] == 0x12) {
                        strncpy(ev.trackerNote, "FIND MY", sizeof(ev.trackerNote) - 1);
                    }
                    break;
                }
            }
        }
        // Queue is sized generously; if it's ever full, drop the event rather than block the BLE task.
        xQueueSend(queue_, &ev, 0);
    }
};
static ScanCB cb_;

void bleBegin()
{
    NimBLEDevice::init("");
    NimBLEDevice::setPower(ESP_PWR_LVL_N12);   // scanning only; keep TX power low regardless
    scan_ = NimBLEDevice::getScan();
    scan_->setScanCallbacks(&cb_, true);       // true: report every advertisement, not just new MACs
    scan_->setActiveScan(false);               // passive: no scan-request frames sent to devices
    scan_->setInterval(100);
    scan_->setWindow(100);
    queue_ = xQueueCreate(64, sizeof(BleEvent));
}

bool bleAvailable() { return queue_ != nullptr; }

void bleSetPaused(bool paused)
{
    if (!scan_) return;
    if (paused) {
        if (running_) scan_->stop();
        running_ = false;
    } else if (!running_) {
        scan_->start(0, false);   // duration 0 = scan until stopped
        running_ = true;
    }
}

bool blePoll(BleEvent &ev)
{
    if (!queue_) return false;
    return xQueueReceive(queue_, &ev, 0) == pdTRUE;
}
