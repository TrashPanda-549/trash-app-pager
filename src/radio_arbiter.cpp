#include "radio_arbiter.h"
#include <LilyGoLib.h>
#include "meshsniff.h"
#include "meshcore_node.h"

RadioArbiter &RadioArbiter::instance()
{
    static RadioArbiter arbiter;
    return arbiter;
}

const char *RadioArbiter::ownerName() const
{
    switch (owner_) {
    case RADIO_OWNER_MESHSNIFF: return "MESHSNIFF";
    case RADIO_OWNER_SUBGHZ:    return "SUBGHZ";
    case RADIO_OWNER_MESHCORE:  return "MESHCORE";
    default:                    return "NONE";
    }
}

void RadioArbiter::forceStandby()
{
    if (::instance.getDeviceProbe() & HW_RADIO_ONLINE) {
        radio.clearPacketReceivedAction();
        radio.standby();
    }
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
bool RadioArbiter::acquire(RadioOwner newOwner)
{
    if (owner_ == newOwner) return true;

    // Gracefully park current owner
    if (owner_ == RADIO_OWNER_MESHCORE) {
        if (mcnActive()) mcnLeave();
    } else if (owner_ == RADIO_OWNER_MESHSNIFF) {
        meshSetPaused(true);
    } else if (owner_ == RADIO_OWNER_SUBGHZ) {
        forceStandby();
    }

    forceStandby();
    owner_ = newOwner;
    return true;
}

void RadioArbiter::release(RadioOwner owner)
{
    if (owner_ == owner || owner == RADIO_OWNER_NONE) {
        if (owner_ == RADIO_OWNER_MESHCORE) {
            if (mcnActive()) mcnLeave();
        } else if (owner_ == RADIO_OWNER_MESHSNIFF) {
            meshSetPaused(true);
        }
        forceStandby();
        owner_ = RADIO_OWNER_NONE;
    }
}

