#include "app_mc.h"
#include "app_common.h"
#include "meshcore_node.h"
#include "mc_util.h"
#include "settings_backup.h"
#include <time.h>

enum McTab { MCT_CHAT, MCT_NODES, MCT_DMS, MCT_ME, MCT_COUNT };
static const char *MC_TAB_NAME[MCT_COUNT] = {"CHAT", "NODES", "DMS", "ME"};

static lv_obj_t *mcScr, *mcHead, *mcInfo, *mcLog, *mcHint, *mcTitle, *mcDetail;
static lv_obj_t *mcTa;
static lv_obj_t *mcSigCheck;
static lv_obj_t *mcRowBox[5], *mcRowBar[5], *mcRowText[5];
static String    mcLines[6];
static int       mcTab = MCT_CHAT, mcLevel = 0, mcSel = 0, mcDmSlot = -1;
static int       mcFilter = 0;                // NODES filter, an McFilter (all / favorites / chat / repeaters)
static int       mcList[40], mcListN = 0;     // contact slots shown in the NODES or DMS list
static uint32_t  mcClockSetMs = 0;

static void mcPushLine(const String &s)
{
    for (int i = 5; i > 0; i--) mcLines[i] = mcLines[i - 1];
    mcLines[0] = s;
}

static void mcShow(lv_obj_t *o, bool on)
{
    if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN); else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

static uint32_t mcRealEpoch()
{
    if (gpsClockValid()) {
        struct tm t = {};
        t.tm_year = ::instance.gps.date.year() - 1900;
        t.tm_mon  = ::instance.gps.date.month() - 1;
        t.tm_mday = ::instance.gps.date.day();
        t.tm_hour = ::instance.gps.time.hour();
        t.tm_min  = ::instance.gps.time.minute();
        t.tm_sec  = ::instance.gps.time.second();
        return (uint32_t)mktime(&t);
    }
    time_t now = time(nullptr);
    return now > 1735689600 ? (uint32_t)now : 0;
}

static const char *mcTypeFull(uint8_t t)
{
    return t == 1 ? "CHAT" : t == 2 ? "REPEATER" : t == 3 ? "ROOM" : t == 4 ? "SENSOR" : "UNKNOWN";
}

static void mcRefreshList()
{
    mcListN = mcTab == MCT_NODES ? mcnNodeList(mcList, 40, mcFilter) : (mcTab == MCT_DMS ? mcnConvList(mcList, 40) : 0);
    if (mcSel >= mcListN) mcSel = mcListN ? mcListN - 1 : 0;
}

static String mcDmLine(const McDmMsg &m, const char *name)
{
    String who;
    if (m.out) {
        const char *st = m.status == MCDM_DELIVERED ? "#" HEX_GREEN " OK# "
                       : m.status == MCDM_FAILED    ? "#" HEX_RED " FAIL# " : "#" HEX_DIM " .. # ";
        who = String("#" HEX_GREEN " ME# ") + st;
    } else {
        who = String("#" HEX_CYAN " ") + uiSafe(String(name)) + "# ";
    }
    return who + uiSafe(String(m.text));
}

static void mcUpdateUi()
{
    bool dm = mcLevel == 2;
    bool chat = mcTab == MCT_CHAT && !dm, nodes = mcTab == MCT_NODES && !dm;
    bool dms = mcTab == MCT_DMS && !dm, me = mcTab == MCT_ME && !dm;
    if (nodes || dms) mcRefreshList();

    if (dm) {
        McNodeInfo ni;
        lv_label_set_text_fmt(mcHead, "#" HEX_CYAN " DM#  #" HEX_DIM " %s#", mcnNodeInfo(mcDmSlot, ni) ? uiSafe(String(ni.name)).c_str() : "?");
    } else {
        String bar;
        for (int t = 0; t < MCT_COUNT; t++) {
            bool on = t == mcTab;
            bar += String("#") + (on ? (mcLevel == 0 ? HEX_GREEN : HEX_CYAN) : HEX_DIM) + " " + MC_TAB_NAME[t];
            if (t == MCT_DMS && mcnUnreadTotal() > 0) bar += String(" ") + mcnUnreadTotal();
            bar += "# ";
        }
        lv_label_set_text(mcHead, bar.c_str());
    }

    mcShow(mcInfo, chat);
    mcShow(mcLog, chat || dm || me);
    for (int r = 0; r < 5; r++) mcShow(mcRowBox[r], nodes || dms);
    mcShow(mcTa, chat || dm);
    mcShow(mcTitle, chat || dm);
    mcShow(mcDetail, nodes || dms || me);

    if (chat) {
        char idHex[13];
        mcnIdentityHex(idHex, sizeof(idHex));
        lv_label_set_text_fmt(mcInfo, "#" HEX_DIM " NAME# %s\n#" HEX_DIM " ID# %s\n#" HEX_DIM " CHANNEL# %s",
            mcnNodeName(), idHex, mcnChannelName());
        lv_label_set_text_fmt(mcLog, "%s\n%s\n%s\n%s\n%s\n%s",
            mcLines[0].c_str(), mcLines[1].c_str(), mcLines[2].c_str(),
            mcLines[3].c_str(), mcLines[4].c_str(), mcLines[5].c_str());
        lv_label_set_text(mcTitle, "PUBLIC CHANNEL MESSAGE");
    }

    if (dm) {
        McNodeInfo ni;
        char t[48];
        snprintf(t, sizeof(t), "MESSAGE TO %s", mcnNodeInfo(mcDmSlot, ni) ? ni.name : "?");
        lv_label_set_text(mcTitle, t);
        mcnMarkRead(mcDmSlot);
        String log;
        int n = mcnDmCount(mcDmSlot), from = n > 7 ? n - 7 : 0;
        for (int i = from; i < n; i++) {
            McDmMsg m;
            if (mcnDmGet(mcDmSlot, i, m)) log += mcDmLine(m, ni.name) + "\n";
        }
        lv_label_set_text(mcLog, log.c_str());
    }

    if (nodes || dms) {
        for (int r = 0; r < 5; r++) {
            int idx = (mcSel / 5) * 5 + r;
            bool used = idx < mcListN;
            bool sel = used && idx == mcSel;
            if (used) {
                McNodeInfo ni;
                if (mcnNodeInfo(mcList[idx], ni)) {
                    char nm[20];
                    mcClip(ni.name, nm, 17);
                    int un = mcnUnread(mcList[idx]);
                    String extra = (dms && un > 0) ? String("  (") + un + ")" : String("");
                    lv_label_set_text_fmt(mcRowText[r], "#%06X %c%s %s%s#", sel ? C_TEXT : C_DIM, ni.fav ? '*' : ' ', mcTypeName(ni.type), uiSafe(String(nm)).c_str(), extra.c_str());
                } else lv_label_set_text(mcRowText[r], "");
            } else lv_label_set_text(mcRowText[r], "");
            lv_obj_set_style_bg_opa(mcRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
            lv_obj_set_style_bg_opa(mcRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        if (mcListN == 0 && nodes && mcFilter != MCF_ALL) {
            String t = String("#" HEX_YEL " NO MATCHES#\n\nNo nodes under the filter ") + mcFilterName(mcFilter) + ". Press T to change it.";
            lv_label_set_text(mcDetail, t.c_str());
        } else if (mcListN == 0) {
            lv_label_set_text(mcDetail, nodes
                ? "#" HEX_YEL " NO NODES YET#\n\nA node shows up here once it advertises. Ask the other device to send an advert (flood) while you are close. Yours goes out when you open this app and every 30 minutes; the ME tab sends one now."
                : "#" HEX_YEL " NO CONVERSATIONS#\n\nOpen a node in NODES and press to start a direct message.");
        } else {
            McNodeInfo ni;
            if (mcnNodeInfo(mcList[mcSel], ni)) {
                if (nodes) {
                    char age[12], pos[40], hops[16];
                    mcAgeText(ni.ageSec, age, sizeof(age));
                    if (ni.hasLoc) snprintf(pos, sizeof(pos), "%.4f, %.4f", ni.lat, ni.lon); else snprintf(pos, sizeof(pos), "not shared");
                    if (ni.hops == 255) snprintf(hops, sizeof(hops), "-"); else snprintf(hops, sizeof(hops), "%u", (unsigned)ni.hops);
                    lv_label_set_text_fmt(mcDetail,
                        "#" HEX_CYAN " %s#\n#" HEX_DIM " TYPE# %s\n#" HEX_DIM " ID# %s\n#" HEX_DIM " HOPS# %s   #" HEX_DIM " SIGNAL# %d dB\n"
                        "#" HEX_DIM " HEARD# %s ago\n#" HEX_DIM " POSITION# %s\n#" HEX_DIM " FILTER# %s\n\n#" HEX_DIM " %s#",
                        uiSafe(String(ni.name)).c_str(), mcTypeFull(ni.type), ni.idHex, hops, (int)ni.rssi, age, pos, mcFilterName(mcFilter),
                        mcCanDm(ni.type) ? "PRESS TO MESSAGE" : "NOT A CHAT NODE - NO DMS");
                } else {
                    String log = String("#" HEX_CYAN " ") + uiSafe(String(ni.name)) + "#\n";
                    int n = mcnDmCount(mcList[mcSel]), from = n > 5 ? n - 5 : 0;
                    for (int i = from; i < n; i++) {
                        McDmMsg m;
                        if (mcnDmGet(mcList[mcSel], i, m)) log += mcDmLine(m, ni.name) + "\n";
                    }
                    lv_label_set_text(mcDetail, log.c_str());
                }
            }
        }
    }

    if (me) {
        char idHex[13], last[16], nxt[16];
        mcnIdentityHex(idHex, sizeof(idHex));
        int ago = mcnLastAdvertAgoSec(), in = mcnAutoAdvertInSec();
        if (ago >= 0) mcAgeText(ago, last, sizeof(last)); else snprintf(last, sizeof(last), "never");
        if (in >= 0) { char t[12]; mcAgeText(in, t, sizeof(t)); snprintf(nxt, sizeof(nxt), "in %s", t); } else snprintf(nxt, sizeof(nxt), "-");
        int known = mcnNodeList(mcList, 40);
        uint32_t rxA, rxD, rxG, rxO;
        mcnRxCounts(rxA, rxD, rxG, rxO);
        lv_label_set_text_fmt(mcLog,
            "#" HEX_DIM " NAME# %s\n#" HEX_DIM " ID# %s\n#" HEX_DIM " CHANNEL# %s\n#" HEX_DIM " RELAY# off (not a repeater)\n"
            "#" HEX_DIM " NODES# %d / %d known\n#" HEX_DIM " LAST ADVERT# %s ago\n#" HEX_DIM " NEXT AUTO# %s\n#" HEX_DIM " HEARD# adv %u  dm %u  chan %u",
            mcnNodeName(), idHex, mcnChannelName(), known, mcnContactsMax(), last, nxt, (unsigned)rxA, (unsigned)rxD, (unsigned)rxG);
        lv_label_set_text(mcDetail,
            "#" HEX_GREEN " PRESS TO ADVERTISE NOW#\n\nAn advert tells nearby nodes your name and key so they can find and message you. One goes out when you open this app and every 30 minutes while it is open.\n\nYour position is not shared.");
    }

    const char *hint;
    if (dm)                       hint = "TYPE   ENTER SENDS   BACK = LIST";
    else if (mcLevel == 0)        hint = me ? "PRESS = ADVERTISE   WHEEL = TAB" : "WHEEL = TAB   PRESS / TYPE = ENTER";
    else if (chat)                hint = "TYPE   ENTER SENDS   BACKSPACE DELETES";
    else if (nodes)               hint = "WHEEL  PRESS=DM  F=FAV  T=FILTER";
    else                          hint = "WHEEL SELECT   PRESS = OPEN   BACK";
    lv_label_set_text(mcHint, hint);
    lv_obj_set_style_line_color(mcSigCheck, lv_color_hex(mcnSignalRecent() ? C_GREEN : C_DIM), 0);
}

void mcBuildUi()
{
    mcScr = themeNewScreen();
    themeAddBgLeft(mcScr);

    mcHead = lv_label_create(mcScr);
    lv_label_set_recolor(mcHead, true);
    lv_obj_set_style_text_font(mcHead, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(mcHead, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(mcHead, 200);
    lv_obj_align(mcHead, LV_ALIGN_TOP_LEFT, 5, 7);
    themeBar(mcScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(mcScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    mcSigCheck = lv_line_create(mcScr);
    lv_obj_set_pos(mcSigCheck, 222, 8);
    lv_obj_set_size(mcSigCheck, 16, 16);
    static lv_point_precise_t mcCheckPts[3] = {{0, 7}, {5, 13}, {15, 0}};
    lv_line_set_points(mcSigCheck, mcCheckPts, 3);
    lv_obj_set_style_line_width(mcSigCheck, 3, 0);
    lv_obj_set_style_line_rounded(mcSigCheck, true, 0);
    lv_obj_set_style_line_color(mcSigCheck, lv_color_hex(C_DIM), 0);

    mcInfo = lv_label_create(mcScr);
    lv_label_set_recolor(mcInfo, true);
    lv_obj_set_style_text_font(mcInfo, &lv_font_montserrat_12, 0);
    lv_obj_align(mcInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    mcLog = lv_label_create(mcScr);
    lv_label_set_recolor(mcLog, true);
    lv_obj_set_style_text_font(mcLog, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(mcLog, lv_color_hex(C_TEXT), 0);
    lv_label_set_long_mode(mcLog, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(mcLog, COL_W - 10);
    lv_obj_align(mcLog, LV_ALIGN_TOP_LEFT, 5, 84);

    themeRowList(mcScr, 5, 38, COL_W - 8, 32, 28, 5, mcRowBox, mcRowBar, mcRowText);
    for (int r = 0; r < 5; r++) lv_label_set_recolor(mcRowText[r], true);

    mcHint = lv_label_create(mcScr);
    lv_obj_set_style_text_font(mcHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(mcHint, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(mcHint, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(mcHint, COL_W - 8);
    lv_obj_align(mcHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(mcScr);

    lv_obj_t *panel = lv_obj_create(mcScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    mcTitle = lv_label_create(panel);
    lv_obj_set_style_text_font(mcTitle, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(mcTitle, lv_color_hex(C_DIM), 0);
    lv_label_set_long_mode(mcTitle, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(mcTitle, MAP_W - 20);
    lv_label_set_text(mcTitle, "PUBLIC CHANNEL MESSAGE");
    lv_obj_align(mcTitle, LV_ALIGN_TOP_LEFT, 0, 0);

    mcTa = lv_textarea_create(panel);
    lv_obj_set_size(mcTa, MAP_W - 20, 70);
    lv_obj_set_pos(mcTa, 0, 24);
    lv_textarea_set_max_length(mcTa, 110);
    lv_obj_set_style_text_font(mcTa, &lv_font_montserrat_14, 0);
    lv_obj_set_style_bg_color(mcTa, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(mcTa, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(mcTa, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_border_width(mcTa, 1, 0);
    lv_obj_set_style_text_color(mcTa, lv_color_hex(C_TEXT), 0);

    mcDetail = lv_label_create(panel);
    lv_label_set_recolor(mcDetail, true);
    lv_obj_set_style_text_font(mcDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(mcDetail, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(mcDetail, MAP_W - 20, MAP_H - 24);
    lv_obj_align(mcDetail, LV_ALIGN_TOP_LEFT, 0, 0);
}

static void mcEnter()
{
    RadioArbiter::instance().acquire(RADIO_OWNER_MESHCORE);
    for (int i = 0; i < 6; i++) mcLines[i] = "";
    mcTab = MCT_CHAT;
    mcLevel = 0;
    mcSel = 0;
    mcDmSlot = -1;
    lv_textarea_set_text(mcTa, "");
    lv_screen_load(mcScr);
    mcnEnter();
    mcClockSetMs = 0;
    mcUpdateUi();
}

static void mcLeave()
{
    mcnLeave();
    RadioArbiter::instance().release(RADIO_OWNER_MESHCORE);
    if (sdOk) settingsBackupNow();
}

static bool mcBack()
{
    const char *cur = lv_textarea_get_text(mcTa);
    bool typing = (mcLevel == 2) || (mcLevel == 1 && mcTab == MCT_CHAT);
    if (typing && cur && cur[0]) { lv_textarea_delete_char(mcTa); mcUpdateUi(); return true; }
    if (mcLevel > 0) { mcLevel--; mcUpdateUi(); return true; }
    return false;
}

static void mcLoop(char c, int wheel, bool press)
{
    bool activate = press || c == '\n' || c == '\r';
    bool printable = c >= 0x20 && c <= 0x7E;

    if (mcLevel == 0) {
        if (wheel) { mcTab = ((mcTab + wheel) % MCT_COUNT + MCT_COUNT) % MCT_COUNT; mcSel = 0; }
        if (mcTab == MCT_CHAT && printable) { lv_textarea_add_char(mcTa, c); mcLevel = 1; }
        else if (activate) {
            if (mcTab == MCT_ME) { mcnSendAdvert(); toast("#" HEX_GREEN " ADVERT SENT#"); }
            else { mcLevel = 1; mcSel = 0; }
        }
    } else if (mcLevel == 1) {
        if (mcTab == MCT_CHAT) {
            if (printable) lv_textarea_add_char(mcTa, c);
            if (activate) {
                const char *text = lv_textarea_get_text(mcTa);
                if (text && text[0]) {
                    mcnSendPublic(text);
                    mcPushLine(String("#" HEX_GREEN " ME# ") + uiSafe(String(text)));
                    lv_textarea_set_text(mcTa, "");
                }
            }
        } else {
            if (mcTab == MCT_NODES && (c == 'f' || c == 'F')) {
                mcRefreshList();
                McNodeInfo fn;
                if (mcListN && mcnNodeInfo(mcList[mcSel], fn)) {
                    mcnToggleFav(mcList[mcSel]);
                    toast(fn.fav ? "#" HEX_DIM " FAVORITE OFF#" : "#" HEX_GREEN " FAVORITE ON#");
                }
            }
            if (mcTab == MCT_NODES && (c == 't' || c == 'T')) { mcFilter = mcNextFilter(mcFilter); mcSel = 0; }
            mcRefreshList();
            if (wheel && mcListN) mcSel = ((mcSel + wheel) % mcListN + mcListN) % mcListN;
            if (activate && mcListN) {
                McNodeInfo ni;
                if (mcnNodeInfo(mcList[mcSel], ni) && mcCanDm(ni.type)) {
                    mcDmSlot = mcList[mcSel];
                    mcnMarkRead(mcDmSlot);
                    lv_textarea_set_text(mcTa, "");
                    mcLevel = 2;
                } else {
                    toast("#" HEX_YEL " ONLY CHAT NODES TAKE DMS#");
                }
            }
        }
    } else {
        if (printable) lv_textarea_add_char(mcTa, c);
        if (activate) {
            const char *text = lv_textarea_get_text(mcTa);
            if (text && text[0]) {
                if (mcnSendDm(mcDmSlot, text)) lv_textarea_set_text(mcTa, "");
                else toast("#" HEX_YEL " QUEUE FULL - WAIT#");
            }
        }
    }

    McChatMsg msg;
    while (mcnPoll(msg)) {
        mcPushLine(String("#" HEX_CYAN " ") + uiSafe(String(msg.from)) + "# " + uiSafe(String(msg.text)));
    }
    char dmFrom[32];
    while (mcnPollDm(dmFrom, sizeof(dmFrom))) {
        if (mcLevel != 2) toast((String("#" HEX_CYAN " DM FROM ") + uiSafe(String(dmFrom)) + "#").c_str());
    }

    mcnLoop();

    if (mcClockSetMs == 0 || millis() - mcClockSetMs > 300000) {
        uint32_t e = mcRealEpoch();
        if (e) { mcnSetClock(e); mcClockSetMs = millis(); }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 400 || activate || wheel || printable) {
        lastUi = millis();
        mcUpdateUi();
    }
}

const App appMcChat = {
    "MC CHAT", "LORA MESH MESSAGING",
    "A real MeshCore node - not just a listener. Advertises itself and sends/receives plain chat on the shared public channel, which real MeshCore nodes nearby can see and reply to. Transmits.",
    mcEnter, mcLeave, mcLoop, mcBack
};

