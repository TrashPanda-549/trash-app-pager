#pragma once
#include <Arduino.h>

enum RadioOwner : uint8_t {
    RADIO_OWNER_NONE = 0,
    RADIO_OWNER_MESHSNIFF = 1,
    RADIO_OWNER_SUBGHZ = 2,
    RADIO_OWNER_MESHCORE = 3
};

class RadioArbiter {
public:
    static RadioArbiter &instance();

    // Requests ownership for a subsystem. Automatically releases and parks the previous owner.
    bool acquire(RadioOwner owner);

    // Releases ownership if currently held by owner.
    void release(RadioOwner owner);

    // Force-resets the radio to a clean standby state and clears all ISRs.
    void forceStandby();

    RadioOwner currentOwner() const { return owner_; }
    const char *ownerName() const;

private:
    RadioArbiter() = default;
    RadioOwner owner_ = RADIO_OWNER_NONE;
};

