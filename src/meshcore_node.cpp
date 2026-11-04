// RADIOLIB_GODMODE must be defined before RadioLib's headers are first included in this file
// (MeshCore's wrapper needs direct access to a few normally-private RadioLib fields). It's scoped
// to just this translation unit - nothing else in the project sees it or is affected by it.
#define RADIOLIB_GODMODE 1

#include "meshcore_node.h"
#include "mc_util.h"
#include <LilyGoLib.h>
#include <Preferences.h>
#include <SD.h>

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

static const int      CONTACT_SLOTS   = MAX_CONTACTS + MAX_ANON_CONTACTS;   // size of the library's contacts[]
static const int      DM_KEEP         = 14;                                 // messages kept per conversation
static const int      OUTQ_N          = 4;                                  // direct messages waiting to be sent
static const uint32_t AUTO_ADVERT_MS  = 30UL * 60UL * 1000UL;               // advertise every 30 minutes
static const char    *CONTACTS_FILE   = "/loot/mesh_contacts.bin";
static const char    *CONTACTS_TMP    = "/loot/mesh_contacts.tmp";
static const char    *DMS_FILE        = "/loot/mesh_dms.bin";   // DM history: conversations by public key
static const char    *DMS_TMP         = "/loot/mesh_dms.tmp";

// Contact record in the saved file. Plain fixed-size fields, so a version change in the library's own
// struct can't make the file unreadable.
struct __attribute__((packed)) ContactRec {
    uint8_t  pub[PUB_KEY_SIZE];
    char     name[32];
    uint8_t  type, flags, outLen;
    uint8_t  outPath[MAX_PATH_SIZE];
    uint32_t lastAdv, lastMod;
    int32_t  lat, lon;
};

class PagerBoard : public mesh::MainBoard {
public:
    uint16_t getBattMilliVolts() override { return 0; }
    const char *getManufacturerName() const override { return "LilyGo T-LoRa-Pager"; }
    void reboot() override { ESP.restart(); }
    uint8_t getStartupReason() const override { return BD_STARTUP_NORMAL; }
};

class McMesh : public BaseChatMesh {
public:
    // ---- public channel ----
    ChannelDetails *pub = nullptr;
    char            pending[128];
    char            pendingFrom[32];
    volatile bool   hasPending = false;

    // ---- nodes heard, conversations, outbox ----
    struct Heard  { bool valid; int8_t rssi; uint8_t hops; uint32_t heardMs; };
    struct DmRec  { bool out; uint8_t status; uint32_t id; char text[112]; };
    struct Conv   { DmRec msgs[DM_KEEP]; uint8_t count; uint8_t unread; uint32_t lastMs; };
    struct OutDm  { int slot; uint32_t msgId; uint32_t ts; uint8_t attempt; uint32_t expectedAck; char text[112]; };

    Heard         heard[CONTACT_SLOTS];
    Conv         *convs[CONTACT_SLOTS];
    OutDm         outq[OUTQ_N];
    int           outCount = 0;
    OutDm         inflight;                 // the library tracks one unacknowledged message at a time
    bool          hasInflight = false;
    uint32_t      msgSeq = 1;
    volatile bool newDm = false;
    char          dmFrom[32];
    bool          contactsDirty = false;
    bool          dmsDirty = false;         // DM history changed since it was last saved
    uint32_t      rxAdvert = 0, rxDm = 0, rxGroup = 0, rxOther = 0;   // packets heard, by type

    McMesh(mesh::Radio &radio, StdRNG &rng, mesh::RTCClock &rtc, SimpleMeshTables &tables)
        : BaseChatMesh(radio, *new ArduinoMillis(), rng, rtc, *new StaticPoolPacketManager(8), tables) {
        memset(heard, 0, sizeof(heard));
        memset(convs, 0, sizeof(convs));
        memset(&inflight, 0, sizeof(inflight));
        dmFrom[0] = 0;
    }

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

    // ---- contacts by slot ----
    int slotOfPub(const uint8_t *key) {
        int n = getTotalContactSlots();
        for (int i = 0; i < n; i++) {
            ContactInfo c;
            if (getContactByIdx(i, c) && c.type != ADV_TYPE_NONE && memcmp(c.id.pub_key, key, PUB_KEY_SIZE) == 0) return i;
        }
        return -1;
    }

    // The live entry in the library's table (not a copy), needed to reset a path.
    ContactInfo *contactAt(int slot) {
        ContactInfo c;
        if (!getContactByIdx(slot, c) || c.type == ADV_TYPE_NONE) return nullptr;
        return lookupContactByPubKey(c.id.pub_key, PUB_KEY_SIZE);
    }

    // ---- conversations ----
    Conv *convFor(int slot, bool create) {
        if (slot < 0 || slot >= CONTACT_SLOTS) return nullptr;
        if (!convs[slot] && create) convs[slot] = new Conv();   // value-initialised: all zero
        return convs[slot];
    }

    uint32_t pushMsg(int slot, bool out, uint8_t status, const char *text) {
        Conv *c = convFor(slot, true);
        if (!c) return 0;
        if (c->count == DM_KEEP) {
            memmove(&c->msgs[0], &c->msgs[1], sizeof(DmRec) * (DM_KEEP - 1));
            c->count--;
        }
        DmRec &m = c->msgs[c->count++];
        m.out = out;
        m.status = status;
        m.id = msgSeq++;
        strncpy(m.text, text, sizeof(m.text) - 1);
        m.text[sizeof(m.text) - 1] = 0;
        c->lastMs = millis();
        dmsDirty = true;
        return m.id;
    }

    void setStatus(int slot, uint32_t id, uint8_t status) {
        Conv *c = convFor(slot, false);
        if (!c) return;
        for (int i = 0; i < c->count; i++)
            if (c->msgs[i].id == id) { c->msgs[i].status = status; dmsDirty = true; return; }
    }

    // ---- outbox: one message in flight, a short queue behind it ----
    bool queueDm(int slot, const char *text) {
        ContactInfo c;
        if (!getContactByIdx(slot, c) || !mcCanDm(c.type) || outCount >= OUTQ_N || !text[0]) return false;
        OutDm &o = outq[outCount++];
        memset(&o, 0, sizeof(o));
        o.slot = slot;
        o.msgId = pushMsg(slot, true, MCDM_SENDING, text);
        o.ts = getRTCClock()->getCurrentTime();
        strncpy(o.text, text, sizeof(o.text) - 1);
        return true;
    }

    // Sends `o`; true if it went out (and is now the one in flight).
    bool transmit(OutDm &o) {
        ContactInfo *c = contactAt(o.slot);
        if (!c) { setStatus(o.slot, o.msgId, MCDM_FAILED); return false; }
        uint32_t ack = 0, est = 0;
        int rc = sendMessage(*c, o.ts, o.attempt, o.text, ack, est);
        if (rc == MSG_SEND_FAILED) { setStatus(o.slot, o.msgId, MCDM_FAILED); return false; }
        o.expectedAck = ack;
        inflight = o;
        hasInflight = true;
        return true;
    }

    void pumpOutbox() {
        if (hasInflight || outCount == 0) return;
        OutDm o = outq[0];
        memmove(&outq[0], &outq[1], sizeof(OutDm) * (outCount - 1));
        outCount--;
        transmit(o);
    }

    // ---- saved contacts ----
    void saveContacts() {
        SD.mkdir("/loot");
        SD.remove(CONTACTS_TMP);
        File f = SD.open(CONTACTS_TMP, FILE_WRITE);
        if (!f) return;
        uint16_t count = 0;
        int n = getTotalContactSlots();
        f.write((const uint8_t *)"MCC1", 4);
        f.write((const uint8_t *)&count, 2);   // patched below: the real count isn't known until we've walked the table
        for (int i = 0; i < n; i++) {
            ContactInfo c;
            if (!getContactByIdx(i, c) || c.type == ADV_TYPE_NONE) continue;
            ContactRec r;
            memset(&r, 0, sizeof(r));
            memcpy(r.pub, c.id.pub_key, PUB_KEY_SIZE);
            strncpy(r.name, c.name, sizeof(r.name) - 1);
            r.type = c.type; r.flags = c.flags; r.outLen = c.out_path_len;
            memcpy(r.outPath, c.out_path, sizeof(r.outPath));
            r.lastAdv = c.last_advert_timestamp; r.lastMod = c.lastmod; r.lat = c.gps_lat; r.lon = c.gps_lon;
            f.write((const uint8_t *)&r, sizeof(r));
            count++;
        }
        f.seek(4);
        f.write((const uint8_t *)&count, 2);
        f.close();
        SD.remove(CONTACTS_FILE);
        SD.rename(CONTACTS_TMP, CONTACTS_FILE);
        contactsDirty = false;
    }

    // ---- saved DM history: conversations keyed by public key (slots can change between boots), oldest
    // conversation first so that loading in file order rebuilds the newest-first listing ----
    void saveDms() {
        SD.mkdir("/loot");
        SD.remove(DMS_TMP);
        File f = SD.open(DMS_TMP, FILE_WRITE);
        if (!f) return;
        uint16_t count = 0;
        f.write((const uint8_t *)"MDM1", 4);
        f.write((const uint8_t *)&count, 2);   // patched below
        bool done[CONTACT_SLOTS];
        memset(done, 0, sizeof(done));
        for (;;) {
            int best = -1;
            for (int i = 0; i < CONTACT_SLOTS; i++) {
                Conv *c = convs[i];
                if (!c || c->count == 0 || done[i]) continue;
                if (best < 0 || c->lastMs < convs[best]->lastMs) best = i;
            }
            if (best < 0) break;
            done[best] = true;
            ContactInfo ci;
            if (!getContactByIdx(best, ci) || ci.type == ADV_TYPE_NONE) continue;
            Conv *c = convs[best];
            f.write(ci.id.pub_key, PUB_KEY_SIZE);
            f.write(&c->count, 1);
            f.write(&c->unread, 1);
            for (int i = 0; i < c->count; i++) {
                uint8_t out = c->msgs[i].out ? 1 : 0;
                uint8_t st = c->msgs[i].status == MCDM_SENDING ? MCDM_FAILED : c->msgs[i].status;   // never delivered if we stopped
                f.write(&out, 1);
                f.write(&st, 1);
                f.write((const uint8_t *)c->msgs[i].text, sizeof(c->msgs[i].text));
            }
            count++;
        }
        f.seek(4);
        f.write((const uint8_t *)&count, 2);
        f.close();
        SD.remove(DMS_FILE);
        SD.rename(DMS_TMP, DMS_FILE);
        dmsDirty = false;
    }

    void loadDms() {
        File f = SD.open(DMS_FILE, FILE_READ);
        if (!f) return;
        char magic[4];
        uint16_t count = 0;
        if (f.read((uint8_t *)magic, 4) != 4 || memcmp(magic, "MDM1", 4) != 0 || f.read((uint8_t *)&count, 2) != 2) { f.close(); return; }
        for (uint16_t k = 0; k < count; k++) {
            uint8_t pub[PUB_KEY_SIZE], n = 0, unread = 0;
            if (f.read(pub, PUB_KEY_SIZE) != PUB_KEY_SIZE || f.read(&n, 1) != 1 || f.read(&unread, 1) != 1) break;
            if (n > DM_KEEP) break;   // not a file we wrote
            int slot = slotOfPub(pub);   // -1 if that node isn't in the saved contacts any more: skip its messages
            Conv *c = slot >= 0 ? convFor(slot, true) : nullptr;
            for (int i = 0; i < n; i++) {
                uint8_t out = 0, st = 0;
                char text[112];
                if (f.read(&out, 1) != 1 || f.read(&st, 1) != 1 || f.read((uint8_t *)text, sizeof(text)) != sizeof(text)) { f.close(); dmsDirty = false; return; }
                if (!c) continue;
                text[sizeof(text) - 1] = 0;
                pushMsg(slot, out != 0, st, text);
            }
            if (c) { c->unread = unread; c->lastMs = 1 + k; }   // file order is oldest first
        }
        f.close();
        dmsDirty = false;   // what we just loaded is what is on the card
    }

    void loadContacts() {
        File f = SD.open(CONTACTS_FILE, FILE_READ);
        if (!f) return;
        char magic[4];
        uint16_t count = 0;
        if (f.read((uint8_t *)magic, 4) != 4 || memcmp(magic, "MCC1", 4) != 0 || f.read((uint8_t *)&count, 2) != 2) { f.close(); return; }
        for (uint16_t i = 0; i < count && i < MAX_CONTACTS; i++) {
            ContactRec r;
            if (f.read((uint8_t *)&r, sizeof(r)) != sizeof(r)) break;
            ContactInfo ci;
            memset(&ci, 0, sizeof(ci));
            ci.id = mesh::Identity(r.pub);
            r.name[sizeof(r.name) - 1] = 0;
            strncpy(ci.name, r.name, sizeof(ci.name) - 1);
            ci.type = r.type; ci.flags = r.flags; ci.out_path_len = r.outLen;
            memcpy(ci.out_path, r.outPath, sizeof(ci.out_path));
            ci.last_advert_timestamp = r.lastAdv; ci.lastmod = r.lastMod; ci.gps_lat = r.lat; ci.gps_lon = r.lon;
            ci.shared_secret_valid = false;
            addContact(ci);
        }
        f.close();
    }

protected:
    // Count every packet by type before the library handles it (a DM we can't decrypt still shows up here).
    mesh::DispatcherAction onRecvPacket(mesh::Packet *pkt) override {
        switch (pkt->getPayloadType()) {
        case PAYLOAD_TYPE_ADVERT:  rxAdvert++; break;
        case PAYLOAD_TYPE_TXT_MSG: rxDm++;     break;
        case PAYLOAD_TYPE_GRP_TXT: rxGroup++;  break;
        default:                   rxOther++;  break;
        }
        return BaseChatMesh::onRecvPacket(pkt);
    }

    float    getAirtimeBudgetFactor() const override { return 1.0f; }
    int      calcRxDelay(float, uint32_t) const override { return 0; }
    // A handheld chat node doesn't relay other people's packets: that's a repeater's job, and doing it
    // here costs battery and airtime for the whole mesh.
    bool     allowPacketForward(const mesh::Packet *) override { return false; }
    void     onContactPathUpdated(const ContactInfo &) override { contactsDirty = true; }
    void     onCommandDataRecv(const ContactInfo &, mesh::Packet *, uint32_t, const char *) override {}
    void     onCLICommandRecv(const ContactInfo &, mesh::Packet *, uint32_t, const char *, char *) override {}
    void     onSignedMessageRecv(const ContactInfo &, mesh::Packet *, uint32_t, const uint8_t *, const char *) override {}
    uint8_t  onContactRequest(const ContactInfo &, uint32_t, const uint8_t *, uint8_t, uint8_t *) override { return 0; }
    void     onContactResponse(const ContactInfo &, const uint8_t *, uint8_t) override {}
    uint32_t calcFloodTimeoutMillisFor(uint32_t pkt_airtime_millis) const override { return 500 + (uint32_t)(16.0f * pkt_airtime_millis); }
    uint32_t calcDirectTimeoutMillisFor(uint32_t pkt_airtime_millis, uint8_t) const override { return 500 + pkt_airtime_millis * 6; }

    // An advert arrived (new node, or one we already know): remember how well we heard it.
    void onDiscoveredContact(ContactInfo &c, bool, uint8_t path_len, const uint8_t *) override {
        int s = slotOfPub(c.id.pub_key);
        if (s >= 0) {
            heard[s].valid = true;
            heard[s].rssi = (int8_t)_radio->getLastRSSI();
            heard[s].hops = path_len & 63;   // low six bits are the hop count
            heard[s].heardMs = millis();
        }
        contactsDirty = true;
    }

    // A direct message addressed to us.
    void onMessageRecv(const ContactInfo &contact, mesh::Packet *, uint32_t, const char *text) override {
        int s = slotOfPub(contact.id.pub_key);
        if (s < 0) return;
        pushMsg(s, false, MCDM_RECEIVED, text);
        Conv *c = convFor(s, false);
        if (c && c->unread < 99) c->unread++;
        dmsDirty = true;
        strncpy(dmFrom, contact.name, sizeof(dmFrom) - 1);
        dmFrom[sizeof(dmFrom) - 1] = 0;
        newDm = true;
    }

    // The library hands us the 4-byte acknowledgement of a message it saw; it's ours if it matches the
    // one in flight.
    ContactInfo *processAck(const uint8_t *data) override {
        if (!hasInflight) return nullptr;
        uint32_t a;
        memcpy(&a, data, 4);
        if (a != inflight.expectedAck) return nullptr;
        setStatus(inflight.slot, inflight.msgId, MCDM_DELIVERED);
        ContactInfo *c = contactAt(inflight.slot);
        hasInflight = false;
        return c;
    }

    // No acknowledgement in time: try again, and on the last try drop any stale direct path so the
    // message goes out as a flood; after three tries it's marked failed.
    void onSendTimeout() override {
        if (!hasInflight) return;
        ContactInfo *c = contactAt(inflight.slot);
        if (!c || ++inflight.attempt >= 3) {
            setStatus(inflight.slot, inflight.msgId, MCDM_FAILED);
            hasInflight = false;
            return;
        }
        if (inflight.attempt == 2) resetPathTo(*c);
        OutDm o = inflight;
        hasInflight = false;
        transmit(o);
    }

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
static uint32_t        lastAdvertMs  = 0;   // 0 = no advert sent yet this session
static uint32_t        lastContactSaveMs = 0;
static uint32_t        lastTimeSaveMs    = 0;
static uint32_t        lastDmSaveMs      = 0;
static uint32_t        leftMs            = 0;   // millis() when MC Chat was last left; 0 = not yet this boot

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

static void saveClock() { mcPrefs.putUInt("lastt", mcClock.getCurrentTime()); lastTimeSaveMs = millis(); }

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

    // Never start the node clock below the last time it used: other nodes drop an advert that isn't newer
    // than the last one they stored from us, and a clock that restarts low after each reboot would make
    // them ignore us.
    mcClock.setCurrentTime(mcStartTime(mcClockBase(mcClock.getCurrentTime()), mcPrefs.getUInt("lastt", 0)));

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

    mcMesh->loadContacts();   // the nodes heard in earlier sessions
    mcMesh->loadDms();        // and the conversations with them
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
    lastContactSaveMs = lastTimeSaveMs = lastDmSaveMs = millis();

    active = true;
    mcnSendAdvert();
}

void mcnLeave()
{
    if (!active) return;
    mcMesh->saveContacts();
    mcMesh->saveDms();
    saveClock();
    mcRadioModule->sleep(false);
    active = false;
    leftMs = millis() ? millis() : 1;
}

bool mcnActive() { return active; }

void mcnLoop()
{
    if (!active) return;
    mcClock.tick();
    mcMesh->loop();
    mcMesh->pumpOutbox();

    uint32_t now = millis();
    if (now - lastAdvertMs >= AUTO_ADVERT_MS) mcnSendAdvert();
    if (mcMesh->contactsDirty && now - lastContactSaveMs > 60000) { mcMesh->saveContacts(); lastContactSaveMs = now; }
    if (mcMesh->dmsDirty && now - lastDmSaveMs > 60000) { mcMesh->saveDms(); lastDmSaveMs = now; }
    if (now - lastTimeSaveMs > 600000) saveClock();

    uint32_t n = mcRadioDriver->getPacketsRecv();
    if (n != lastRecvCount) {
        lastRecvCount = n;
        lastSignalMs = now;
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
    auto pkt = mcMesh->createSelfAdvert(nodeName);   // no position: adverts don't tell the mesh where we are
    if (pkt) mcMesh->sendFlood(pkt, 500);
    lastAdvertMs = millis();
}

int mcnAutoAdvertInSec()
{
    if (!active || lastAdvertMs == 0) return -1;
    uint32_t since = millis() - lastAdvertMs;
    return since >= AUTO_ADVERT_MS ? 0 : (int)((AUTO_ADVERT_MS - since) / 1000);
}

int mcnLastAdvertAgoSec() { return (active && lastAdvertMs) ? (int)((millis() - lastAdvertMs) / 1000) : -1; }

// ---- nodes heard ----
int mcnContactsMax() { return MAX_CONTACTS; }

int mcnNodeList(int *slots, int max, int filter)
{
    if (!mcMesh) return 0;
    if (max > CONTACT_SLOTS) max = CONTACT_SLOTS;
    int n = 0, total = mcMesh->getTotalContactSlots();
    uint32_t mod[CONTACT_SLOTS];
    for (int i = 0; i < total && n < max; i++) {
        ContactInfo c;
        if (!mcMesh->getContactByIdx(i, c) || c.type == ADV_TYPE_NONE) continue;
        if (!mcMatchesFilter(filter, c.type, c.isFav())) continue;
        uint32_t key = c.lastmod + (c.isFav() ? 0x80000000u : 0);   // favorites first, then newest
        int j = n++;   // insertion sort, largest key first
        while (j > 0 && mod[j - 1] < key) { mod[j] = mod[j - 1]; slots[j] = slots[j - 1]; j--; }
        mod[j] = key;
        slots[j] = i;
    }
    return n;
}

bool mcnNodeInfo(int slot, McNodeInfo &out)
{
    ContactInfo c;
    if (!mcMesh || slot < 0 || slot >= CONTACT_SLOTS || !mcMesh->getContactByIdx(slot, c) || c.type == ADV_TYPE_NONE) return false;
    memset(&out, 0, sizeof(out));
    strncpy(out.name, c.name, sizeof(out.name) - 1);
    out.type = c.type;
    out.fav = c.isFav();
    const McMesh::Heard &h = mcMesh->heard[slot];
    out.hops = h.valid ? h.hops : 255;
    out.rssi = h.valid ? h.rssi : 0;
    uint32_t now = mcClock.getCurrentTime();
    out.ageSec = now > c.lastmod ? now - c.lastmod : 0;
    out.hasLoc = c.gps_lat != 0 || c.gps_lon != 0;
    out.lat = mcDegrees(c.gps_lat);
    out.lon = mcDegrees(c.gps_lon);
    char full[PUB_KEY_SIZE * 2 + 1];
    mesh::Utils::toHex(full, c.id.pub_key, PUB_KEY_SIZE);
    memcpy(out.idHex, full, 12);
    out.idHex[12] = 0;
    return true;
}

// ---- direct messages ----
int mcnConvList(int *slots, int max)
{
    if (!mcMesh) return 0;
    if (max > CONTACT_SLOTS) max = CONTACT_SLOTS;
    int n = 0;
    uint32_t last[CONTACT_SLOTS];
    for (int i = 0; i < CONTACT_SLOTS && n < max; i++) {
        McMesh::Conv *c = mcMesh->convs[i];
        if (!c || c->count == 0) continue;
        int j = n++;
        while (j > 0 && last[j - 1] < c->lastMs) { last[j] = last[j - 1]; slots[j] = slots[j - 1]; j--; }
        last[j] = c->lastMs;
        slots[j] = i;
    }
    return n;
}

int mcnDmCount(int slot)
{
    McMesh::Conv *c = mcMesh ? mcMesh->convFor(slot, false) : nullptr;
    return c ? c->count : 0;
}

bool mcnDmGet(int slot, int index, McDmMsg &out)
{
    McMesh::Conv *c = mcMesh ? mcMesh->convFor(slot, false) : nullptr;
    if (!c || index < 0 || index >= c->count) return false;
    out.out = c->msgs[index].out;
    out.status = c->msgs[index].status;
    strncpy(out.text, c->msgs[index].text, sizeof(out.text) - 1);
    out.text[sizeof(out.text) - 1] = 0;
    return true;
}

bool mcnSendDm(int slot, const char *text) { return active && mcMesh && mcMesh->queueDm(slot, text); }

int mcnUnread(int slot)
{
    McMesh::Conv *c = mcMesh ? mcMesh->convFor(slot, false) : nullptr;
    return c ? c->unread : 0;
}

int mcnUnreadTotal()
{
    int t = 0;
    if (mcMesh) for (int i = 0; i < CONTACT_SLOTS; i++) if (mcMesh->convs[i]) t += mcMesh->convs[i]->unread;
    return t;
}

void mcnMarkRead(int slot)
{
    McMesh::Conv *c = mcMesh ? mcMesh->convFor(slot, false) : nullptr;
    if (c && c->unread) { c->unread = 0; mcMesh->dmsDirty = true; }
}

void mcnToggleFav(int slot)
{
    ContactInfo *c = mcMesh ? mcMesh->contactAt(slot) : nullptr;
    if (!c) return;
    c->flags ^= 0x01;   // the library's own favorite bit, saved with the contact
    mcMesh->contactsDirty = true;
}

int mcnAwaySec() { return active ? 0 : (int)((millis() - leftMs) / 1000); }

bool mcnPollDm(char *fromName, size_t n)
{
    if (!mcMesh || !mcMesh->newDm) return false;
    mcMesh->newDm = false;
    strncpy(fromName, mcMesh->dmFrom, n - 1);
    fromName[n - 1] = 0;
    return true;
}

void mcnRxCounts(uint32_t &adverts, uint32_t &directMsgs, uint32_t &channel, uint32_t &other)
{
    adverts = mcMesh ? mcMesh->rxAdvert : 0;
    directMsgs = mcMesh ? mcMesh->rxDm : 0;
    channel = mcMesh ? mcMesh->rxGroup : 0;
    other = mcMesh ? mcMesh->rxOther : 0;
}

void mcnSetClock(uint32_t epochSeconds)
{
    if (epochSeconds < 1735689600u) return;   // before 2025-01-01: not a real time
    mcClock.setCurrentTime(epochSeconds);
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
