// Detection pop-up for COPS+ROBBERS: drawn on lv_layer_top(), so it shows over any screen,
// including the main menu. One at a time; others queue. Plays a short non-blocking sound and a
// haptic buzz unless alert sound is muted.
#pragma once
#include <stdint.h>

enum DetectKind : uint8_t { DK_FLOCK, DK_SKIMMER };

struct DetectAlert {
    DetectKind kind;
    bool       ble;          // radio: BLE or Wi-Fi
    int        score;        // >= DETECT_SCORE_THRESHOLD = high confidence
    int        rssi;
    char       name[33];     // raw SSID / BLE name (uiSafe() is applied when drawn)
    uint8_t    mac[6];
    char       why[12];      // match reason: "OUI", "SSID", "OUI+SSID", "BLE NAME", "NAME", "MAC", "NAME+MAC"
};

void alertBegin();                 // loads the saved sound setting; call once in setup()
void alertShow(const DetectAlert &a);
bool alertActive();                // a pop-up is on screen
void alertDismiss();               // closes it (the next queued one follows)
void alertTick();                  // once per loop(): auto-dismiss, queue, sound steps
bool alertSoundOn();
void alertSetSound(bool on);       // saved across reboots
