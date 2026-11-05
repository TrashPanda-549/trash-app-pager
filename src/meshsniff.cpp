#include "meshsniff.h"
#include <LilyGoLib.h>

// US settings. Meshtastic LongFast defaults to slot 20: 902.0 + 0.125 + 19 * 0.25 = 906.875 MHz.
// MeshCore's "USA/Canada" preset is 910.525 MHz / 62.5 kHz / SF7. The coding rate is signalled in
// each packet's explicit header, so 4/5 here also receives 4/8 transmitters.
struct Profile {
    const char *name;
    float       freq;
    float       bw;
    uint8_t     sf;
    uint8_t     cr;
    uint8_t     sync;
    uint16_t    preamble;
};

static const Profile PROFILES[2] = {
    {"Meshtastic LongFast", 906.875f, 250.0f, 11, 5, 0x2B, 16},
    {"MeshCore US",         910.525f,  62.5f,  7, 5, 0x12, 16},
};

static const uint32_t DWELL_MS = 8000;   // time on each network when alternating

static volatile bool rxFlag = false;
static MeshMode      mode = MESH_BOTH;
static int           cur  = 0;
static uint32_t      profileStart = 0;
static bool          radioOk = false;

static void IRAM_ATTR onRx() { rxFlag = true; }

static bool applyProfile(int idx)
{
    const Profile &p = PROFILES[idx];
    radio.standby();
    bool ok = radio.setFrequency(p.freq) == RADIOLIB_ERR_NONE &&
              radio.setBandwidth(p.bw) == RADIOLIB_ERR_NONE &&
              radio.setSpreadingFactor(p.sf) == RADIOLIB_ERR_NONE &&
              radio.setCodingRate(p.cr) == RADIOLIB_ERR_NONE &&
              radio.setSyncWord(p.sync) == RADIOLIB_ERR_NONE &&
              radio.setPreambleLength(p.preamble) == RADIOLIB_ERR_NONE &&
              radio.setCRC(2) == RADIOLIB_ERR_NONE;
    if (ok) ok = radio.startReceive() == RADIOLIB_ERR_NONE;
    cur = idx;
    profileStart = millis();
    rxFlag = false;
    return ok;
}

void meshBegin()
{
    if (!(instance.getDeviceProbe() & HW_RADIO_ONLINE)) return;
    radio.setTCXO(3.0);
    radio.setDio2AsRfSwitch();
    radio.setRxBoostedGainMode(true);
    radio.setPacketReceivedAction(onRx);
    radioOk = applyProfile(mode == MESH_MESHCORE ? 1 : 0);
}

bool        meshAvailable() { return radioOk; }
MeshMode    meshMode()      { return mode; }

const char *meshModeName()
{
    switch (mode) {
    case MESH_MESHTASTIC: return "MT";
    case MESH_MESHCORE:   return "MC";
    case MESH_OFF:        return "OFF";
    default:              return "ALL";
    }
}

static bool paused = false;

// Stopping the wardrive also stops listening: the radio goes to standby until resumed.
void meshSetPaused(bool p)
{
    paused = p;
    if (!radioOk || mode == MESH_OFF) return;
    if (p) {
        radio.clearPacketReceivedAction();
        radio.standby();
    } else {
        radio.setPacketReceivedAction(onRx);
        applyProfile(cur);
    }
}

void meshSetMode(MeshMode m)
{
    mode = m;
    if (!radioOk || paused) return;
    if (m == MESH_OFF) {
        radio.standby();
    } else {
        applyProfile(m == MESH_MESHCORE ? 1 : 0);
    }
}

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static void copyName(char *dst, size_t dstSize, const uint8_t *src, size_t n)
{
    size_t o = 0;
    for (size_t i = 0; i < n && o + 1 < dstSize; i++) {
        uint8_t c = src[i];
        if (c == 0) break;
        dst[o++] = (c >= 0x20 && c <= 0x7E) ? (char)c : '?';
    }
    dst[o] = 0;
}

// Meshtastic: 16-byte plaintext header, then an encrypted payload we never touch.
static bool parseMeshtastic(const uint8_t *p, size_t len, MeshEvent &ev)
{
    if (len < 16) return false;
    uint32_t to = le32(p), from = le32(p + 4), id = le32(p + 8);
    uint8_t flags = p[12], chan = p[13], relay = p[15];
    if (from == 0 || from == 0xFFFFFFFF) return false;
    int hopLimit = flags & 0x07, hopStart = (flags >> 5) & 0x07;

    ev.meshtastic = true;
    ev.isNode = true;
    snprintf(ev.nodeId, sizeof(ev.nodeId), "!%08x", (unsigned)from);
    strcpy(ev.kind, "packet");
    ev.hops = hopStart ? hopStart - hopLimit : -1;
    if (to == 0xFFFFFFFF) {
        snprintf(ev.extra, sizeof(ev.extra), "to=broadcast ch=%02x relay=%02x hop=%d/%d id=%08x",
                 chan, relay, hopLimit, hopStart, (unsigned)id);
    } else {
        snprintf(ev.extra, sizeof(ev.extra), "to=!%08x ch=%02x relay=%02x hop=%d/%d id=%08x",
                 (unsigned)to, chan, relay, hopLimit, hopStart, (unsigned)id);
    }
    return true;
}

static const char *MC_ROUTE[4] = {"tflood", "flood", "direct", "tdirect"};
static const char *mcKind(uint8_t t)
{
    switch (t) {
    case 0x00: return "req";
    case 0x01: return "response";
    case 0x02: return "txt";
    case 0x03: return "ack";
    case 0x04: return "advert";
    case 0x05: return "grp_txt";
    case 0x06: return "grp_data";
    case 0x07: return "anon_req";
    case 0x08: return "path";
    case 0x09: return "trace";
    case 0x0A: return "multipart";
    case 0x0B: return "control";
    default:   return "other";
    }
}

// MeshCore: [header][transport codes?][path_len][path][payload]. Adverts are unencrypted and carry
// the node's public key, type, optional position and name. Signatures are not verified.
static bool parseMeshCore(const uint8_t *p, size_t len, MeshEvent &ev)
{
    if (len < 3) return false;
    uint8_t hdr = p[0];
    uint8_t route = hdr & 0x03, ptype = (hdr >> 2) & 0x0F, ver = hdr >> 6;
    if (ver != 0) return false;

    size_t i = 1;
    if (route == 0 || route == 3) i += 4;
    if (i >= len) return false;
    uint8_t pl = p[i++];
    uint8_t hops = pl & 0x3F, hashSize = (pl >> 6) + 1;
    if (hashSize == 4) return false;
    size_t pathLen = (size_t)hops * hashSize;
    if (pathLen > 64 || i + pathLen > len) return false;
    const uint8_t *path = p + i;
    i += pathLen;
    const uint8_t *pay = p + i;
    size_t payLen = len - i;

    ev.meshtastic = false;
    ev.hops = hops;
    strncpy(ev.kind, mcKind(ptype), sizeof(ev.kind) - 1);

    // Last repeater that forwarded the packet (hashes are 1 to 3 bytes).
    char last[8] = "";
    if (hops) {
        const uint8_t *h = path + (hops - 1) * hashSize;
        for (uint8_t k = 0; k < hashSize; k++) snprintf(last + k * 2, 3, "%02x", h[k]);
    }
    snprintf(ev.extra, sizeof(ev.extra), "route=%s hops=%u last=%s", MC_ROUTE[route], hops, last[0] ? last : "-");

    if (ptype == 0x04 && payLen >= 101) {
        ev.isNode = true;
        for (int k = 0; k < 6; k++) snprintf(ev.nodeId + k * 2, 3, "%02x", pay[k]);
        const uint8_t *app = pay + 100;
        size_t appLen = payLen - 100;
        uint8_t flags = app[0];
        switch (flags & 0x0F) {
        case 1: strcpy(ev.role, "chat"); break;
        case 2: strcpy(ev.role, "repeater"); break;
        case 3: strcpy(ev.role, "room"); break;
        case 4: strcpy(ev.role, "sensor"); break;
        default: break;
        }
        size_t off = 1;
        if ((flags & 0x10) && off + 8 <= appLen) {
            ev.lat = (int32_t)le32(app + off) / 1e6;
            ev.lon = (int32_t)le32(app + off + 4) / 1e6;
            ev.hasLoc = fabs(ev.lat) <= 90.0 && fabs(ev.lon) <= 180.0 && (ev.lat != 0.0 || ev.lon != 0.0);
            off += 8;
        }
        if (flags & 0x20) off += 2;
        if (flags & 0x40) off += 2;
        if ((flags & 0x80) && off < appLen) copyName(ev.name, sizeof(ev.name), app + off, appLen - off);
    }
    return true;
}

bool meshPoll(MeshEvent &ev)
{
    if (!radioOk || mode == MESH_OFF || paused) return false;

    if (mode == MESH_BOTH && millis() - profileStart > DWELL_MS) {
        applyProfile(cur ^ 1);
    }
    if (!rxFlag) return false;
    rxFlag = false;

    uint8_t buf[256];
    size_t len = radio.getPacketLength();
    if (len == 0 || len > sizeof(buf)) return false;
    if (radio.readData(buf, len) != RADIOLIB_ERR_NONE) return false;   // includes CRC failures

    memset(&ev, 0, sizeof(ev));
    ev.rssi = radio.getRSSI();
    ev.snr = radio.getSNR();
    ev.freqMHz = PROFILES[cur].freq;
    return cur == 0 ? parseMeshtastic(buf, len, ev) : parseMeshCore(buf, len, ev);
}
