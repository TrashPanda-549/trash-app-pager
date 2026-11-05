#include "app_wdcore.h"
#include "app_common.h"
#include "psram_alloc.h"
#include "wdcore.h"

static lv_obj_t *coreScr, *coreHead, *coreInfo, *coreRecentLabel, *coreNodesLabel;
static File      coreFile;
static char      corePath[48];
static uint32_t  coreRows = 0, coreFileRows = 0, coreWifi = 0, coreBle = 0, coreNoFix = 0, coreLastFlush = 0;
static psram_unordered_map<uint64_t, bool> coreSeen;   // BSSID/MAC already logged (PSRAM-backed)
static String    coreRecent[3];
static int       coreTop = 0;                          // first node shown when the list outruns the panel
static bool      coreListening = false;

static const size_t CORE_SEEN_MAX = 60000;

static void coreCloseFile()
{
    if (coreFile) { coreFile.flush(); coreFile.close(); coreFile = File(); }
    coreFileRows = 0;
}

static void coreStart()
{
    if (coreListening) return;
    if (wdcoreBegin()) { coreListening = true; toast("#" HEX_GREEN " LISTENING FOR NODES#"); }
    else toast("#" HEX_RED " RADIO START FAILED#");
}

static void coreStop()
{
    if (!coreListening) return;
    wdcoreEnd();
    coreCloseFile();
    coreListening = false;
    toast("#" HEX_MAG " STOPPED#");
}

static const int CORE_PENDING_MAX = 150;
static WdRecord  corePending[CORE_PENDING_MAX];
static int       corePendingN = 0;

static void coreHold(const WdRecord &r)
{
    for (int i = 0; i < corePendingN; i++)
        if (memcmp(corePending[i].bssid, r.bssid, 6) == 0) { corePending[i] = r; return; }
    if (corePendingN == CORE_PENDING_MAX) {
        memmove(corePending, corePending + 1, sizeof(WdRecord) * (CORE_PENDING_MAX - 1));
        corePendingN--;
    }
    corePending[corePendingN++] = r;
}

static bool coreCanLog() { return fixGood() && sdOk && gpsClockValid(); }

static void coreLog(const WdRecord &r)
{
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | r.bssid[k];
    if (coreSeen.count(key)) return;
    String label = r.ssid[0] ? uiSafe(String(r.ssid)) : String(r.ble ? "<ble>" : "<hidden>");
    if (coreSeen.size() >= CORE_SEEN_MAX) coreSeen.clear();
    coreSeen[key] = true;

    String ssid(r.ssid);
    if (ssid.length() < 2 || ssid[0] != '"') ssid = csvField(ssid);

    char line[220];
    snprintf(line, sizeof(line),
             "%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%04u-%02u-%02u %02u:%02u:%02u,%u,%d,%d,"
             "%.6f,%.6f,%.1f,%.1f,%s,%s,%s",
             r.bssid[0], r.bssid[1], r.bssid[2], r.bssid[3], r.bssid[4], r.bssid[5],
             ssid.c_str(), r.security,
             ::instance.gps.date.year(), ::instance.gps.date.month(), ::instance.gps.date.day(),
             ::instance.gps.time.hour(), ::instance.gps.time.minute(), ::instance.gps.time.second(),
             r.channel, r.ble ? 0 : 2407 + r.channel * 5, r.rssi,
             ::instance.gps.location.lat(), ::instance.gps.location.lng(),
             ::instance.gps.altitude.isValid() ? ::instance.gps.altitude.meters() : 0.0,
             ::instance.gps.hdop.isValid() ? ::instance.gps.hdop.hdop() * 4.0 : 0.0,
             "", "", r.ble ? "BLE" : "WIFI");
    coreFile.println(line);
    coreRows++;
    coreFileRows++;
    if (r.ble) coreBle++; else coreWifi++;

    for (int k = 2; k > 0; k--) coreRecent[k] = coreRecent[k - 1];
    coreRecent[0] = String(r.ble ? "#" HEX_MAG " BLE# " : "#" HEX_CYAN " WF# ") + label + "  " + String(r.rssi) + " dB";
}

static void coreHandle(const WdRecord &r)
{
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | r.bssid[k];
    if (coreSeen.count(key)) return;
    if (coreCanLog() && openCsv(coreFile, corePath, sizeof(corePath), "core", WIGLE_HEADER)) { coreLog(r); return; }
    coreNoFix++;
    coreHold(r);
    String label = r.ssid[0] ? uiSafe(String(r.ssid)) : String(r.ble ? "<ble>" : "<hidden>");
    for (int k = 2; k > 0; k--) coreRecent[k] = coreRecent[k - 1];
    coreRecent[0] = String("#" HEX_DIM " ") + (r.ble ? "BLE*# " : "WF*# ") + label + "  " + String(r.rssi) + " dB";
}

static void coreDrainHeld()
{
    for (int n = 0; n < 8 && corePendingN > 0 && coreCanLog(); n++) {
        if (!openCsv(coreFile, corePath, sizeof(corePath), "core", WIGLE_HEADER)) break;
        WdRecord r = corePending[0];
        memmove(corePending, corePending + 1, sizeof(WdRecord) * (corePendingN - 1));
        corePendingN--;
        coreLog(r);
    }
}

static /*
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
void coreUpdateUi()
{
    const char *fix, *fixCol;
    if (fixGood())                              { fix = "FIX";    fixCol = HEX_GREEN; }
    else if (::instance.gps.location.isValid()) { fix = "WEAK";   fixCol = HEX_YEL; }
    else                                        { fix = "NO FIX"; fixCol = HEX_MAG; }
    lv_label_set_text_fmt(coreHead, "#%s %s#  #%s %s#",
        coreListening ? HEX_CYAN : HEX_MAG, coreListening ? "CORE" : "STOPPED", fixCol, fix);
    if (!sdOk) lv_label_set_text(coreHead, "#" HEX_RED " NO SD CARD - NOT SAVING#");
    else if (battLow()) lv_label_set_text_fmt(coreHead, "#" HEX_RED " LOW BATTERY %d%%#", battPct);

    char mac[18];
    wdcoreMac(mac);
    uint32_t rxReq, rxHb, rxText, rxBad, rxOther;
    const char *lastBad;
    wdcoreStats(rxReq, rxHb, rxText, rxBad, rxOther, lastBad);
    uint32_t txQ, txOk, txFail, txErr;
    int txLastErr;
    wdcoreTxStats(txQ, txOk, txFail, txErr, txLastErr);
    unsigned lost = (unsigned)wdcoreDropped() + txFail + txErr;
    lv_label_set_text_fmt(coreInfo,
        "#" HEX_DIM " MAC# %s\n"
        "#" HEX_DIM " NODES# %d/%d   #" HEX_DIM " LOST# %u\n"
        "#" HEX_DIM " WIFI# %u   #" HEX_DIM " BLE# %u   #" HEX_DIM " HELD# %u\n"
        "#" HEX_DIM " ROWS# %u   #" HEX_DIM " SATS# %u\n"
        "#" HEX_DIM " SD# %s   #" HEX_DIM " RX# %u",
        mac, wdcoreNodeCount(), WDCORE_MAX_NODES, lost,
        (unsigned)coreWifi, (unsigned)coreBle, (unsigned)corePendingN,
        (unsigned)coreRows, ::instance.gps.satellites.isValid() ? (unsigned)::instance.gps.satellites.value() : 0u,
        sdOk ? (coreFile ? "OK" : "WAIT") : "NONE", (unsigned)rxText);
    (void)rxReq; (void)rxHb; (void)rxOther; (void)txQ; (void)txLastErr;
    if (rxBad && lastBad[0]) coreRecent[2] = String("#" HEX_YEL " BAD# ") + uiSafe(String(lastBad));
    else {
        uint32_t oc; int ot; const char *otx;
        if (wdcoreLastOther(oc, ot, otx)) coreRecent[2] = String("#" HEX_YEL " ?T") + ot + "# " + uiSafe(String(otx)) + " x" + oc;
    }
    lv_label_set_text_fmt(coreRecentLabel, "%s\n%s\n%s",
        coreRecent[0].c_str(), coreRecent[1].c_str(), coreRecent[2].c_str());

    int n = wdcoreNodeCount();
    const int ROWS_SHOWN = 10;
    if (coreTop > n - ROWS_SHOWN) coreTop = n - ROWS_SHOWN;
    if (coreTop < 0) coreTop = 0;
    String list = "#" HEX_DIM " NODE       CH      AGE   ROWS#\n";
    if (n == 0) list += "\n#" HEX_YEL " WAITING FOR NODES#\n#" HEX_DIM " Set this MAC as the#\n#" HEX_DIM " node's Core, or leave it#\n#" HEX_DIM " empty to auto-find.#";
    for (int i = coreTop; i < n && i < coreTop + ROWS_SHOWN; i++) {
        WdNodeInfo ni;
        if (!wdcoreNode(i, ni)) break;
        char line[64];
        snprintf(line, sizeof(line), "%s%02X:%02X:%02X%c %u-%u  %us  %u#\n",
                 ni.ageSec > 20 ? "#" HEX_MAG " " : "#" HEX_GREEN " ",
                 ni.mac[3], ni.mac[4], ni.mac[5], ni.tag,
                 ni.startCh, ni.endCh, (unsigned)ni.ageSec, (unsigned)ni.records);
        list += line;
    }
    if (n > ROWS_SHOWN) list += "#" HEX_DIM " (turn the wheel for more)#";
    lv_label_set_text(coreNodesLabel, list.c_str());
}

void coreBuildUi()
{
    coreScr = themeNewScreen();
    themeAddBgLeft(coreScr);

    coreHead = lv_label_create(coreScr);
    lv_label_set_recolor(coreHead, true);
    lv_obj_set_style_text_font(coreHead, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(coreHead, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(coreHead, COL_W);
    lv_obj_align(coreHead, LV_ALIGN_TOP_LEFT, 5, 4);

    themeBar(coreScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(coreScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    coreInfo = lv_label_create(coreScr);
    lv_label_set_recolor(coreInfo, true);
    lv_obj_set_style_text_font(coreInfo, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(coreInfo, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(coreInfo, COL_W);
    lv_obj_align(coreInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    coreRecentLabel = lv_label_create(coreScr);
    lv_label_set_recolor(coreRecentLabel, true);
    lv_obj_set_style_text_font(coreRecentLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(coreRecentLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(coreRecentLabel, COL_W);
    lv_obj_align(coreRecentLabel, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(coreScr);

    lv_obj_t *panel = lv_obj_create(coreScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    coreNodesLabel = lv_label_create(panel);
    lv_label_set_recolor(coreNodesLabel, true);
    lv_obj_set_style_text_font(coreNodesLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(coreNodesLabel, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(coreNodesLabel, MAP_W - 12);
    lv_obj_align(coreNodesLabel, LV_ALIGN_TOP_LEFT, 6, 6);
}

static void coreEnter()
{
    if (!coreScr) coreBuildUi();
    coreSeen.clear();
    coreRows = coreWifi = coreBle = coreNoFix = 0;
    corePendingN = 0;
    for (int k = 0; k < 3; k++) coreRecent[k] = "";
    coreTop = 0;
    lv_screen_load(coreScr);
    coreStart();
    coreUpdateUi();
}

static void coreLeave()
{
    coreStop();
}

static bool coreBack() { return false; }

static void coreLoop(char c, int wheel, bool)
{
    if (c == 'g' || c == 'G') coreStart();
    else if (c == 's' || c == 'S') coreStop();
    else if (c == ' ') { if (coreListening) coreStop(); else coreStart(); }
    coreTop += wheel > 0 ? 1 : (wheel < 0 ? -1 : 0);

    WdRecord r;
    for (int i = 0; i < 8 && wdcorePoll(r); i++) coreHandle(r);
    if (corePendingN) coreDrainHeld();

    if (coreFile && millis() - coreLastFlush > 2000) { coreLastFlush = millis(); coreFile.flush(); }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) { lastUi = millis(); coreUpdateUi(); }
}

const App appWdCore = {
    "WD CORE", "COLLECT FROM C5 NODES",
    "Receives Wi-Fi/BLE sightings from up to 20 ESP32-C5 Wardriver nodes over ESP-NOW (ch 6, unencrypted), adds this Pager's GPS and writes one merged WiGLE CSV. Needs GPS + SD.",
    coreEnter, coreLeave, coreLoop, coreBack
};

