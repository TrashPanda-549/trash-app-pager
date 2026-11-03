// RADIOLIB_GODMODE must be defined before RadioLib's headers are first included in this file
// (MeshCore's wrapper needs direct access to a few normally-private RadioLib fields). It's scoped
// to just this translation unit - nothing else in the project sees it or is affected by it.
#define RADIOLIB_GODMODE 1

#include "meshcore_node.h"
#include <LilyGoLib.h>
#include <Preferences.h>

#include <Mesh.h>
#include <helpers/ArduinoHelpers.h>
#include <helpers/BaseChatMesh.h>   // MAX_GROUP_CHANNELS is set globally in platformio.ini
#include <helpers/StaticPoolPacketManager.h>
#include <helpers/SimpleMeshTables.h>
#include <helpers/radiolib/CustomSX1262Wrapper.h>

// Not #include <base64.hpp> - it defines decode_base64() without `inline`, so BaseChatMesh.cpp
// (which already includes it) and this file would each emit a copy and the linker would reject
// the duplicate symbol. Forward-declare the one overload actually used instead; it links fine
// against the definition BaseChatMesh.cpp.o already provides.
unsigned int decode_base64(const unsigned char input[], unsigned int input_length, unsigned char output[]);

// Same parameters meshsniff.cpp already uses to receive real MeshCore traffic (MeshCore's
// "USA/Canada" preset) - using anything else here would mean our own node can't be heard nearby.
static const float   MC_FREQ = 910.525f;
static const float   MC_BW   = 62.5f;
static const uint8_t MC_SF   = 7;
static const uint8_t MC_CR   = 5;
static const int8_t  MC_TX_POWER_DBM = 20;

// Defaults: "Public" / "Andy's public channel" - the default public channel most MeshCore nodes
// already listen on. Settings can change both to join a different (e.g. private) channel instead.
static const char *DEFAULT_CHANNEL_NAME = "Public";
static const char *DEFAULT_CHANNEL_PSK  = "izOH6cXN6mrJ5e26oRXNcg==";

class PagerBoard : public mesh::MainBoard {
public:
    uint16_t getBattMilliVolts() override { return 0; }
    const char *getManufacturerName() const override { return "LilyGo T-LoRa-Pager"; }
    void reboot() override { ESP.restart(); }
    uint8_t getStartupReason() const override { return BD_STARTUP_NORMAL; }
};

class McMesh : public BaseChatMesh {
public:
    ChannelDetails *pub = nullptr;
    char            pending[128];
    char            pendingFrom[32];
    volatile bool   hasPending = false;

    McMesh(mesh::Radio &radio, StdRNG &rng, mesh::RTCClock &rtc, SimpleMeshTables &tables)
        : BaseChatMesh(radio, *new ArduinoMillis(), rng, rtc, *new StaticPoolPacketManager(8), tables) {}

    // Joins (or re-joins) the single channel slot this app uses. setChannel() recomputes the
    // channel hash itself from channel.secret, so there's no separate hashing step needed here.
    // Works whether this is the first join or a later change - unlike addChannel(), which can
    // only ever succeed once per channel slot for the life of this object.
    bool joinChannel(const char *name, const char *pskBase64) {
        // decode_base64() stops at the first invalid character and returns however much it got
        // up to that point, so a valid key with garbage appended would otherwise decode "successfully"
        // to 16/32 bytes while silently dropping the trailing junk. Requiring the exact padded
        // length a real 16- or 32-byte key always has (24 or 44 base64 characters) closes that gap.
        size_t slen = strlen(pskBase64);
        if (slen != 24 && slen != 44) return false;

        ChannelDetails details;
        memset(&details, 0, sizeof(details));
        unsigned int len = decode_base64((const unsigned char *)pskBase64, strlen(pskBase64), details.channel.secret);
        if (len != 16 && len != 32) return false;
        strncpy(details.name, name, sizeof(details.name) - 1);
        bool first = (pub == nullptr);
        if (first) pub = addChannel(name, pskBase64);   // allocates the slot the first time
        return first ? (pub != nullptr) : setChannel(0, details);
    }

protected:
    float    getAirtimeBudgetFactor() const override { return 1.0f; }
    int      calcRxDelay(float, uint32_t) const override { return 0; }
    bool     allowPacketForward(const mesh::Packet *) override { return true; }
    void     onDiscoveredContact(ContactInfo &, bool, uint8_t, const uint8_t *) override {}
    void     onContactPathUpdated(const ContactInfo &) override {}
    ContactInfo *processAck(const uint8_t *) override { return nullptr; }
    void     onMessageRecv(const ContactInfo &, mesh::Packet *, uint32_t, const char *) override {}
    void     onCommandDataRecv(const ContactInfo &, mesh::Packet *, uint32_t, const char *) override {}
    void     onCLICommandRecv(const ContactInfo &, mesh::Packet *, uint32_t, const char *, char *) override {}
    void     onSignedMessageRecv(const ContactInfo &, mesh::Packet *, uint32_t, const uint8_t *, const char *) override {}
    uint8_t  onContactRequest(const ContactInfo &, uint32_t, const uint8_t *, uint8_t, uint8_t *) override { return 0; }
    void     onContactResponse(const ContactInfo &, const uint8_t *, uint8_t) override {}
    uint32_t calcFloodTimeoutMillisFor(uint32_t pkt_airtime_millis) const override { return 500 + (uint32_t)(16.0f * pkt_airtime_millis); }
    uint32_t calcDirectTimeoutMillisFor(uint32_t pkt_airtime_millis, uint8_t) const override { return 500 + pkt_airtime_millis * 6; }
    void     onSendTimeout() override {}

    void onChannelMessageRecv(const mesh::GroupChannel &, mesh::Packet *, uint32_t, const char *text) override {
        // Wire format is "<sender>: <text>" (see sendGroupMessage) - split it back apart for the UI.
        const char *sep = strstr(text, ": ");
        if (sep) {
            size_t nameLen = sep - text;
            if (nameLen >= sizeof(pendingFrom)) nameLen = sizeof(pendingFrom) - 1;
            memcpy(pendingFrom, text, nameLen);
            pendingFrom[nameLen] = 0;
            strncpy(pending, sep + 2, sizeof(pending) - 1);
        } else {
            strncpy(pendingFrom, "?", sizeof(pendingFrom));
            strncpy(pending, text, sizeof(pending) - 1);
        }
        pending[sizeof(pending) - 1] = 0;
        hasPending = true;
    }
};

static Preferences    mcPrefs;
static bool           radioBuilt   = false;
static bool           active       = false;
static bool           identityOk   = false;
static char           nodeName[32] = "TRASHAPP";
static char           chanName[32] = "Public";
static char           chanPsk[64]  = "izOH6cXN6mrJ5e26oRXNcg==";
static uint32_t        lastRecvCount = 0;
static uint32_t        lastSignalMs  = 0;   // 0 = nothing heard yet this session

static CustomSX1262         *mcRadioModule = nullptr;
static CustomSX1262Wrapper  *mcRadioDriver = nullptr;
static PagerBoard             mcBoard;
static StdRNG                 mcRng;
static VolatileRTCClock       mcClock;
static SimpleMeshTables       mcTables;
static McMesh                *mcMesh = nullptr;

static void buildRadioOnce()
{
    if (radioBuilt) return;
    mcRadioModule = new CustomSX1262(new Module(LORA_CS, LORA_IRQ, LORA_RST, LORA_BUSY, SPI));
    mcRadioDriver = new CustomSX1262Wrapper(*mcRadioModule, mcBoard);
    mcMesh = new McMesh(*mcRadioDriver, mcRng, mcClock, mcTables);
    radioBuilt = true;
}

void mcnBegin()
{
    mcPrefs.begin("meshcore", false);

    String name = mcPrefs.getString("name", "TRASHAPP");
    strncpy(nodeName, name.c_str(), sizeof(nodeName) - 1);
    String cn = mcPrefs.getString("chname", DEFAULT_CHANNEL_NAME);
    String cp = mcPrefs.getString("chpsk", DEFAULT_CHANNEL_PSK);
    strncpy(chanName, cn.c_str(), sizeof(chanName) - 1);
    strncpy(chanPsk, cp.c_str(), sizeof(chanPsk) - 1);

    buildRadioOnce();

    // Only the 64-byte private key needs to be persisted - LocalIdentity::readFrom() re-derives
    // the public key from it (Ed25519), so there's no separate pub_key to keep in sync.
    String prv = mcPrefs.getString("prv", "");
    uint8_t prvBytes[PRV_KEY_SIZE];
    if (prv.length() == PRV_KEY_SIZE * 2 && mesh::Utils::fromHex(prvBytes, PRV_KEY_SIZE, prv.c_str())) {
        mcMesh->self_id.readFrom(prvBytes, PRV_KEY_SIZE);
    } else {
        mcRng.begin((long)millis());
        mcMesh->self_id = mesh::LocalIdentity(&mcRng);
        mcMesh->self_id.writeTo(prvBytes, sizeof(prvBytes));   // buffer too small for prv+pub, so just prv_key
        char prvHex[PRV_KEY_SIZE * 2 + 1];
        mesh::Utils::toHex(prvHex, prvBytes, PRV_KEY_SIZE);
        mcPrefs.putString("prv", prvHex);
    }
    identityOk = true;

    // Channel join is pure data (base64 decode + hash), no radio involved - safe to do here,
    // and must happen only once for this object's lifetime (see McMesh::joinChannel).
    mcMesh->joinChannel(chanName, chanPsk);
}

void mcnEnter()
{
    if (active) return;
    buildRadioOnce();

    radio.standby();   // park LilyGoLib's shared radio object before this one takes the chip over

    // Not CustomSX1262::std_init() - that pulls LORA_FREQ/LORA_SF/etc as compile-time macros,
    // which this project deliberately doesn't define globally. Call RadioLib's begin() directly
    // with the same runtime parameters instead, same as mesh.cpp already does for the shared radio.
    mcRadioModule->begin(MC_FREQ, MC_BW, MC_SF, MC_CR, RADIOLIB_SX126X_SYNC_WORD_PRIVATE, MC_TX_POWER_DBM, 16, 3.0f, false);
    mcRadioDriver->setParams(MC_FREQ, MC_BW, MC_SF, MC_CR);

    mcMesh->begin();

    lastRecvCount = mcRadioDriver->getPacketsRecv();
    lastSignalMs = 0;   // clean slate each time the screen opens

    active = true;
    mcnSendAdvert();
}

void mcnLeave()
{
    if (!active) return;
    mcRadioModule->sleep(false);
    active = false;
}

bool mcnActive() { return active; }

void mcnLoop()
{
    if (!active) return;
    mcClock.tick();
    mcMesh->loop();

    uint32_t n = mcRadioDriver->getPacketsRecv();
    if (n != lastRecvCount) {
        lastRecvCount = n;
        lastSignalMs = millis();
    }
}

bool mcnSignalRecent()
{
    return active && lastSignalMs != 0 && millis() - lastSignalMs < 5000;
}

bool mcnPoll(McChatMsg &msg)
{
    if (!active || !mcMesh->hasPending) return false;
    mcMesh->hasPending = false;
    strncpy(msg.from, mcMesh->pendingFrom, sizeof(msg.from) - 1);
    msg.from[sizeof(msg.from) - 1] = 0;
    strncpy(msg.text, mcMesh->pending, sizeof(msg.text) - 1);
    msg.text[sizeof(msg.text) - 1] = 0;
    return true;
}

void mcnSendPublic(const char *text)
{
    if (!active || !mcMesh->pub) return;
    mcMesh->sendGroupMessage(mcClock.getCurrentTime(), mcMesh->pub->channel, nodeName, text, strlen(text));
}

void mcnSendAdvert()
{
    if (!active) return;
    auto pkt = mcMesh->createSelfAdvert(nodeName);
    if (pkt) mcMesh->sendFlood(pkt, 500);
}

const char *mcnNodeName() { return nodeName; }

void mcnSetNodeName(const char *name)
{
    strncpy(nodeName, name, sizeof(nodeName) - 1);
    nodeName[sizeof(nodeName) - 1] = 0;
    mcPrefs.putString("name", nodeName);
}

void mcnIdentityHex(char *out, size_t outLen)
{
    if (!identityOk || outLen < 1) { if (outLen) out[0] = 0; return; }
    char full[65];
    mesh::Utils::toHex(full, mcMesh->self_id.pub_key, PUB_KEY_SIZE);
    strncpy(out, full, outLen - 1);
    out[outLen - 1] = 0;
}

bool mcnIdentityReady() { return identityOk; }

const char *mcnChannelName() { return chanName; }
const char *mcnChannelPsk()  { return chanPsk; }

bool mcnSetChannel(const char *name, const char *pskBase64)
{
    size_t slen = strlen(pskBase64);   // see the matching check in McMesh::joinChannel for why
    if (slen != 24 && slen != 44) return false;
    uint8_t tmp[32];
    unsigned int len = decode_base64((const unsigned char *)pskBase64, strlen(pskBase64), tmp);
    if (len != 16 && len != 32) return false;

    strncpy(chanName, name, sizeof(chanName) - 1);
    chanName[sizeof(chanName) - 1] = 0;
    strncpy(chanPsk, pskBase64, sizeof(chanPsk) - 1);
    chanPsk[sizeof(chanPsk) - 1] = 0;
    mcPrefs.putString("chname", chanName);
    mcPrefs.putString("chpsk", chanPsk);

    if (mcMesh) mcMesh->joinChannel(chanName, chanPsk);   // applies live even if the radio isn't up
    return true;
}
