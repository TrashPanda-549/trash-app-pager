// BLE tools, ported into the modular app layout. BLE Tracker is a passive anti-stalking watch on the
// shared scanner (ble.cpp); BLE Audit is an active client that connects to your own gear and walks its
// GATT (bleaudit.cpp). Both pause the passive scanner while an active connection is up.
#include "app_bleaudit.h"
#include "app_common.h"
#include "ble.h"
#include "bleaudit.h"
#include <string.h>

// ---------- BLE Tracker Watch app (blue team) ----------
// Watches for BLE trackers (Find My / Tile / SmartTag heuristics from the BLE scanner) that stay near
// you over time and across many sightings - the pattern of a tracker that may be following you. A
// rough anti-stalking aid, not a definitive judgement. Receive only.

static const int      BT_ROWS = 4;
static const int      BT_MAX  = 24;
static const uint32_t BT_FOLLOW_MS  = 5UL * 60UL * 1000UL;   // present at least this long, and...
static const uint32_t BT_FOLLOW_MIN = 10;                    // ...seen at least this many times
struct BtDev { uint8_t mac[6]; char note[24]; char name[32]; uint32_t firstMs, lastMs, count; int rssi; };
static BtDev     btDevs[BT_MAX];
static int       btCount = 0, btSel = 0, btTop = 0;
static lv_obj_t *btScr, *btHead, *btInfo, *btHint;
static lv_obj_t *btRowBox[BT_ROWS], *btRowBar[BT_ROWS], *btRowText[BT_ROWS];
static lv_obj_t *btDetail;

static bool btFollowing(const BtDev &d)
{
    return (d.lastMs - d.firstMs) >= BT_FOLLOW_MS && d.count >= BT_FOLLOW_MIN;
}

static void btUpsert(const BleEvent &ev)
{
    for (int i = 0; i < btCount; i++) {
        if (memcmp(btDevs[i].mac, ev.mac, 6) == 0) {
            btDevs[i].count++;
            btDevs[i].lastMs = millis();
            btDevs[i].rssi = ev.rssi;
            return;
        }
    }
    int slot;
    if (btCount < BT_MAX) {
        slot = btCount++;
    } else {
        slot = 0;
        for (int i = 1; i < btCount; i++) if (btDevs[i].lastMs < btDevs[slot].lastMs) slot = i;
    }
    BtDev &d = btDevs[slot];
    memcpy(d.mac, ev.mac, 6);
    snprintf(d.note, sizeof(d.note), "%s", ev.trackerNote);
    snprintf(d.name, sizeof(d.name), "%s", ev.name);
    d.firstMs = d.lastMs = millis();
    d.count = 1;
    d.rssi = ev.rssi;
}

static int btFollowCount()
{
    int c = 0;
    for (int i = 0; i < btCount; i++) if (btFollowing(btDevs[i])) c++;
    return c;
}

static void btRefreshList()
{
    for (int r = 0; r < BT_ROWS; r++) {
        int idx = btTop + r;
        bool used = idx < btCount;
        if (used) {
            const BtDev &d = btDevs[idx];
            unsigned mins = (unsigned)((d.lastMs - d.firstMs) / 60000);
            bool follow = btFollowing(d);
            lv_label_set_text_fmt(btRowText[r], "#%s %02X%02X# %s #" HEX_DIM " %um#",
                follow ? HEX_RED : HEX_CYAN, d.mac[4], d.mac[5], d.note[0] ? d.note : "tracker", mins);
            lv_obj_set_style_border_opa(btRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(btRowText[r], btCount == 0 ? "NONE YET" : "");
            lv_obj_set_style_border_opa(btRowBox[r], btCount == 0 && r == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == btSel;
        lv_obj_set_style_bg_opa(btRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(btRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void btUpdateUi()
{
    int following = btFollowCount();
    if (following > 0) lv_label_set_text_fmt(btHead, "#" HEX_RED " FOLLOWING %d#", following);
    else               lv_label_set_text(btHead, "#" HEX_GREEN " CLEAR#");

    lv_label_set_text_fmt(btInfo, "#" HEX_DIM " TRACKERS# %u   #" HEX_DIM " FOLLOWING# %d", (unsigned)btCount, following);

    btRefreshList();

    if (btCount > 0 && btSel < btCount) {
        const BtDev &d = btDevs[btSel];
        unsigned mins = (unsigned)((d.lastMs - d.firstMs) / 60000);
        bool follow = btFollowing(d);
        lv_label_set_text_fmt(btDetail,
            "#%s %s#\n\n#" HEX_DIM " MAC#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
            "#" HEX_DIM " KIND# %s\n#" HEX_DIM " NAME# %s\n\n"
            "#" HEX_DIM " SEEN# %ux over %um   #" HEX_DIM " RSSI# %d",
            follow ? HEX_RED : HEX_CYAN, follow ? "POSSIBLY FOLLOWING YOU" : "SEEN",
            d.mac[0], d.mac[1], d.mac[2], d.mac[3], d.mac[4], d.mac[5],
            d.note[0] ? d.note : "tracker", d.name[0] ? d.name : "(none)",
            (unsigned)d.count, mins, d.rssi);
    } else {
        lv_label_set_text(btDetail,
            "#" HEX_DIM " ANTI-STALKING#\n\n"
            "Lists BLE trackers nearby. One seen for over 5 minutes across 10+ sightings is flagged as possibly following you.\n\n"
            "Walk a bit: a tracker that stays with you stands out. A rough aid, not proof. RX only.");
    }
}

void btBuildUi()
{
    btScr = themeNewScreen();
    themeAddBgLeft(btScr);

    btHead = lv_label_create(btScr);
    lv_label_set_recolor(btHead, true);
    lv_obj_set_style_text_font(btHead, &lv_font_montserrat_20, 0);
    lv_obj_align(btHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(btScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(btScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    btInfo = lv_label_create(btScr);
    lv_label_set_recolor(btInfo, true);
    lv_obj_set_style_text_font(btInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(btInfo, COL_W);
    lv_obj_align(btInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(btScr, 5, 76, COL_W - 8, 30, 26, BT_ROWS, btRowBox, btRowBar, btRowText);

    btHint = lv_label_create(btScr);
    lv_obj_set_style_text_font(btHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(btHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(btHint, "WHEEL SCROLL   BACK EXIT");
    lv_obj_align(btHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(btScr);

    lv_obj_t *panel = lv_obj_create(btScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    btDetail = lv_label_create(panel);
    lv_label_set_recolor(btDetail, true);
    lv_obj_set_style_text_font(btDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(btDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(btDetail, MAP_W - 20);
}

static void btEnter()
{
    btCount = 0;
    btSel = 0;
    btTop = 0;
    bleSetPaused(false);
    lv_screen_load(btScr);
    btUpdateUi();
}

static void btLeave()
{
    bleSetPaused(true);
}

static bool btBack() { return false; }

static void btLoop(char /*c*/, int wheel, bool /*press*/)
{
    if (wheel && btCount > 0) {
        btSel = ((btSel + wheel) % btCount + btCount) % btCount;
        if (btSel < btTop) btTop = btSel;
        if (btSel >= btTop + BT_ROWS) btTop = btSel - BT_ROWS + 1;
    }

    BleEvent ev;
    int drained = 0;
    while (drained < 32 && blePoll(ev)) {
        if (ev.isTracker) btUpsert(ev);
        drained++;
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); btUpdateUi(); }
}

// ---------- BLE Audit app (blue/red - your own gear) ----------
// Active BLE: scan, connect to a device you pick, and walk its GATT (services + characteristics with
// R/W/N/I properties) while showing the link's security (encrypted / authenticated / bonded). For
// auditing your own BLE devices. The connect and discovery steps block for a few seconds. See
// bleaudit.cpp (NimBLE client).

enum BauPhase { BAU_SCAN, BAU_GATT };
static const int BAU_ROWS = 4;
static BauPhase   bauPhase = BAU_SCAN;
static int        bauSel = 0, bauTop = 0;      // device list
static int        bauRowSel = 0, bauRowTop = 0;// GATT rows
static bool       bauNeedScan = false;
static lv_obj_t  *bauScr, *bauHead, *bauInfo, *bauHint;
static lv_obj_t  *bauRowBox[BAU_ROWS], *bauRowBar[BAU_ROWS], *bauRowText[BAU_ROWS];
static lv_obj_t  *bauDetail;

static void bauRefreshList()
{
    int count = bauPhase == BAU_SCAN ? baudDevCount() : baudRowCount();
    int top   = bauPhase == BAU_SCAN ? bauTop : bauRowTop;
    int sel   = bauPhase == BAU_SCAN ? bauSel : bauRowSel;
    for (int r = 0; r < BAU_ROWS; r++) {
        int idx = top + r;
        bool used = idx < count;
        if (used && bauPhase == BAU_SCAN) {
            BaDev d; baudDev(idx, d);
            if (d.name[0]) lv_label_set_text_fmt(bauRowText[r], "#" HEX_CYAN " %.14s# %d", d.name, d.rssi);
            else           lv_label_set_text_fmt(bauRowText[r], "#" HEX_CYAN " %02X%02X# %d", d.mac[4], d.mac[5], d.rssi);
            lv_obj_set_style_border_opa(bauRowBox[r], LV_OPA_TRANSP, 0);
        } else if (used) {
            BaRow q; baudRow(idx, q);
            if (q.kind == 0) lv_label_set_text_fmt(bauRowText[r], "#" HEX_CYAN " %.22s#", q.text);
            else             lv_label_set_text_fmt(bauRowText[r], "#" HEX_DIM "  %.22s#", q.text);
            lv_obj_set_style_border_opa(bauRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            const char *e = bauNeedScan ? "SCANNING..." : (count == 0 ? "NONE" : "");
            lv_label_set_text(bauRowText[r], r == 0 ? e : "");
            lv_obj_set_style_border_opa(bauRowBox[r], r == 0 && count == 0 ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool s = used && idx == sel;
        lv_obj_set_style_bg_opa(bauRowBox[r], s ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(bauRowBar[r], s ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void bauUpdateUi()
{
    if (bauPhase == BAU_SCAN) {
        lv_label_set_text(bauHead, "#" HEX_CYAN " BLE AUDIT#");
        lv_label_set_text_fmt(bauInfo, "#" HEX_DIM " DEVICES# %d   %s", baudDevCount(), bauNeedScan ? "SCANNING" : "");
    } else {
        bool enc, authn, bonded; baudSecurity(enc, authn, bonded);
        lv_label_set_text(bauHead, baudConnected() ? "#" HEX_GREEN " LINKED#" : "#" HEX_RED " DROPPED#");
        lv_label_set_text_fmt(bauInfo, "#" HEX_DIM " ENC# %s  #" HEX_DIM " AUTH# %s  #" HEX_DIM " BOND# %s",
            enc ? "Y" : "n", authn ? "Y" : "n", bonded ? "Y" : "n");
    }

    bauRefreshList();

    if (bauPhase == BAU_SCAN) {
        BaDev d;
        if (baudDevCount() > 0 && baudDev(bauSel, d)) {
            lv_label_set_text_fmt(bauDetail,
                "#" HEX_CYAN " DEVICE#\n\n#" HEX_DIM " NAME# %s\n\n#" HEX_DIM " MAC#\n%02X:%02X:%02X:%02X:%02X:%02X\n\n"
                "#" HEX_DIM " RSSI# %d\n\nPress to connect.  R to rescan.",
                d.name[0] ? d.name : "(none)", d.mac[0],d.mac[1],d.mac[2],d.mac[3],d.mac[4],d.mac[5], d.rssi);
        } else {
            lv_label_set_text(bauDetail,
                "#" HEX_DIM " BLE DEVICE AUDIT#\n\nActive scan for nearby BLE devices. Scroll to your own device and press to connect and read its GATT.\n\nR rescans. For your own gear.");
        }
    } else {
        BaRow q;
        bool enc, authn, bonded; baudSecurity(enc, authn, bonded);
        if (baudRowCount() > 0 && baudRow(bauRowSel, q)) {
            lv_label_set_text_fmt(bauDetail,
                "#%s %s#\n\n%s\n\n#" HEX_DIM " LINK SECURITY#\nencrypted %s\nauthenticated %s\nbonded %s\n\nR,W,N,I = read/write/notify/indicate.",
                q.kind == 0 ? HEX_CYAN : HEX_DIM, q.kind == 0 ? "SERVICE" : "CHARACTERISTIC", q.text,
                enc ? "yes" : "no", authn ? "yes" : "no", bonded ? "yes" : "no");
        } else {
            lv_label_set_text(bauDetail, "#" HEX_DIM " NO GATT#\n\nNo services were read. The device may require pairing first.");
        }
    }
}

void bauBuildUi()
{
    bauScr = themeNewScreen();
    themeAddBgLeft(bauScr);
    bauHead = lv_label_create(bauScr);
    lv_label_set_recolor(bauHead, true);
    lv_obj_set_style_text_font(bauHead, &lv_font_montserrat_20, 0);
    lv_obj_align(bauHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(bauScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(bauScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);
    bauInfo = lv_label_create(bauScr);
    lv_label_set_recolor(bauInfo, true);
    lv_obj_set_style_text_font(bauInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(bauInfo, COL_W);
    lv_obj_align(bauInfo, LV_ALIGN_TOP_LEFT, 5, 38);
    themeRowList(bauScr, 5, 76, COL_W - 8, 30, 26, BAU_ROWS, bauRowBox, bauRowBar, bauRowText);
    bauHint = lv_label_create(bauScr);
    lv_obj_set_style_text_font(bauHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(bauHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(bauHint, "WHEEL SCROLL   PRESS CONNECT   R RESCAN");
    lv_obj_align(bauHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);
    themeDivider(bauScr);
    lv_obj_t *panel = lv_obj_create(bauScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    bauDetail = lv_label_create(panel);
    lv_label_set_recolor(bauDetail, true);
    lv_obj_set_style_text_font(bauDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(bauDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(bauDetail, MAP_W - 20);
}

static void bauEnter()
{
    bleSetPaused(true);              // free the radio from the passive scanner
    bauPhase = BAU_SCAN;
    bauSel = bauTop = 0;
    bauRowSel = bauRowTop = 0;
    bauNeedScan = true;
    lv_screen_load(bauScr);
    bauUpdateUi();
}

static void bauLeave()
{
    baudDisconnect();
}

static bool bauBack()
{
    if (bauPhase == BAU_GATT) { baudDisconnect(); bauPhase = BAU_SCAN; bauUpdateUi(); return true; }
    return false;
}

static void bauLoop(char c, int wheel, bool press)
{
    if (bauNeedScan) {               // blocking active scan, shown as "SCANNING" first
        bauNeedScan = false;
        baudScan(4000);
        bauSel = bauTop = 0;
        bauUpdateUi();
        return;
    }

    if (bauPhase == BAU_SCAN) {
        int n = baudDevCount();
        if (wheel && n > 0) {
            bauSel = ((bauSel + wheel) % n + n) % n;
            if (bauSel < bauTop) bauTop = bauSel;
            if (bauSel >= bauTop + BAU_ROWS) bauTop = bauSel - BAU_ROWS + 1;
        }
        if (press && n > 0) {
            toast("#" HEX_CYAN " CONNECTING...#");
            bauUpdateUi(); lv_timer_handler();
            if (baudConnect(bauSel)) { bauPhase = BAU_GATT; bauRowSel = bauRowTop = 0; }
            else { char t[48]; snprintf(t, sizeof(t), "#" HEX_RED " %s#", baudErr()); toast(t); }
        }
        if (c == 'r' || c == 'R') bauNeedScan = true;
    } else {
        int n = baudRowCount();
        if (wheel && n > 0) {
            bauRowSel = ((bauRowSel + wheel) % n + n) % n;
            if (bauRowSel < bauRowTop) bauRowTop = bauRowSel;
            if (bauRowSel >= bauRowTop + BAU_ROWS) bauRowTop = bauRowSel - BAU_ROWS + 1;
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) { lastUi = millis(); bauUpdateUi(); }
}


const App appBleTracker = {
    "BLE TRACKER", "ANTI-STALKING WATCH",
    "Lists nearby BLE trackers (Find My / Tile / SmartTag heuristics) and flags any that stay with you over time and many sightings - a rough aid for spotting one that may be following you. Receive only.",
    btEnter, btLeave, btLoop, btBack
};
const App appBleAudit = {
    "BLE AUDIT", "GATT + PAIRING SECURITY",
    "Active BLE: scan, connect to a device you pick, and walk its GATT (services + characteristics with R/W/N/I) while showing link security (encrypted / authenticated / bonded). For auditing your own BLE gear.",
    bauEnter, bauLeave, bauLoop, bauBack
};
