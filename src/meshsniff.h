// Passive Meshtastic / MeshCore receiver for the T-LoRa-Pager's SX1262.
// The radio only listens; nothing here transmits or decrypts message contents.
#pragma once
#include <Arduino.h>

enum MeshMode : uint8_t { MESH_BOTH, MESH_MESHTASTIC, MESH_MESHCORE, MESH_OFF };

struct MeshEvent {
    bool    meshtastic;      // true = Meshtastic, false = MeshCore
    bool    isNode;          // nodeId names one specific transmitter (counts toward unique nodes)
    bool    hasLoc;          // the node advertised its own position
    char    nodeId[20];      // "!1a2b3c4d" or 12 hex chars of a MeshCore public key
    char    name[40];        // advertised name (MeshCore adverts only)
    char    role[10];        // "", "chat", "repeater", "room", "sensor"
    char    kind[16];        // packet kind: "packet", "advert", "txt", ...
    char    extra[80];       // route, relay and header details
    int16_t hops;            // hops travelled, -1 when unknown
    float   rssi;
    float   snr;
    float   freqMHz;
    double  lat, lon;        // the node's advertised position, valid when hasLoc
};

void        meshBegin();
void        meshSetMode(MeshMode mode);
void        meshSetPaused(bool paused);   // true puts the radio in standby (wardrive stopped)
MeshMode    meshMode();
const char *meshModeName();          // "ALL", "MT", "MC", "OFF"
bool        meshAvailable();         // false when the radio is missing or failed to start
bool        meshPoll(MeshEvent &ev); // call every loop; true when a packet was decoded into ev
