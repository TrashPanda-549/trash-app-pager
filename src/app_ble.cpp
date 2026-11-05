#include "app_ble.h"
#include "app_common.h"
#include "psram_alloc.h"

static File      bleFile;
static char      blePath[48];
static uint32_t  bleRows = 0, bleFileRows = 0;
uint32_t         bleTrackers = 0;
psram_unordered_map<uint64_t, int8_t> bleSeen;       // MAC -> strongest RSSI logged (PSRAM)
psram_unordered_map<uint64_t, bool>   bleTrackerSeen; // MACs already counted as trackers (PSRAM)
static bool      bleRunning = false;
uint32_t         lastTrackerMs = 0;
static String    bleRecent[4];
static lv_obj_t *bleScr, *bleHead, *bleInfo, *bleRecentLabel, *bleAlert, *bleAlertSub;
lv_obj_t        *trkBadge = nullptr;

static bool bleOpenLog() { return openCsv(bleFile, blePath, sizeof(blePath), "ble", BLE_HEADER); }

void bleCloseFiles()
{
    if (bleFile) { bleFile.flush(); bleFile.close(); bleFile = File(); }
    bleFileRows = 0;
}

void bleHandle(const BleEvent &ev)
{
    uint64_t key = 0;
    for (int k = 0; k < 6; k++) key = (key << 8) | ev.mac[k];

    if (ev.isTracker) {
        lastTrackerMs = millis();
        if (bleTrackerSeen.emplace(key, true).second) bleTrackers++;
    }

    String label = ev.name[0] ? uiSafe(String(ev.name))
                 : String(ev.mac[0], HEX) + ":" + String(ev.mac[1], HEX) + ":.." + String(ev.mac[5], HEX);
    bleRecent[3] = bleRecent[2]; bleRecent[2] = bleRecent[1]; bleRecent[1] = bleRecent[0];
    bleRecent[0] = String(ev.isTracker ? "#" HEX_MAG " TRK# " : "#" HEX_CYAN " BLE# ") + label +
                   "  " + String(ev.rssi) + " dB";

    auto it = bleSeen.find(key);
    bool known = it != bleSeen.end();
    if (known && ev.rssi < it->second + RELOG_RSSI_DELTA) return;
    bleSeen[key] = (int8_t)ev.rssi;

    if (!fixGood() || !bleOpenLog()) return;
    char mfgr[8] = ",";
    if (ev.company) snprintf(mfgr, sizeof(mfgr), "%04X", ev.company);
    char row[320];
    snprintf(row, sizeof(row),
             "%02X:%02X:%02X:%02X:%02X:%02X,%s,%s,%04u-%02u-%02u %02u:%02u:%02u,,,%d,%.6f,%.6f,%.1f,%.1f,,%s,BLE",
             ev.mac[0], ev.mac[1], ev.mac[2], ev.mac[3], ev.mac[4], ev.mac[5],
             csvField(String(ev.name)).c_str(), ev.isTracker ? ev.trackerNote : "",
             ::instance.gps.date.year(), ::instance.gps.date.month(), ::instance.gps.date.day(),
             ::instance.gps.time.hour(), ::instance.gps.time.minute(), ::instance.gps.time.second(),
             ev.rssi, ::instance.gps.location.lat(), ::instance.gps.location.lng(),
             ::instance.gps.altitude.isValid() ? ::instance.gps.altitude.meters() : 0.0,
             ::instance.gps.hdop.hdop() * ACCURACY_PER_HDOP, mfgr);
    bleFile.println(row);
    bleFile.flush();
    bleRows++;
    if (++bleFileRows >= 50000) bleCloseFiles();
}

static void bleUpdateUi()
{
    lv_label_set_text_fmt(bleHead, "#%s %s#", bleRunning ? HEX_CYAN : HEX_MAG, bleRunning ? "SCANNING" : "STOPPED");
    lv_label_set_text_fmt(bleInfo,
        "#" HEX_DIM " SEEN# %u   #" HEX_DIM " TRACKERS# %u\n"
        "#" HEX_DIM " ROWS# %u   #" HEX_DIM " SD# %s",
        (unsigned)bleSeen.size(), (unsigned)bleTrackers, (unsigned)bleRows, sdOk ? (bleFile ? "OK" : "WAIT") : "NONE");
    lv_label_set_text_fmt(bleRecentLabel, "%s\n%s\n%s\n%s",
        bleRecent[0].c_str(), bleRecent[1].c_str(), bleRecent[2].c_str(), bleRecent[3].c_str());

    bool near = millis() - lastTrackerMs < 15000;
    lv_label_set_text(bleAlert, near ? "TRACKER\nNEARBY" : "NO TRACKER\nNEARBY");
    lv_obj_set_style_text_color(bleAlert, lv_color_hex(near ? C_MAG : C_CYAN), 0);
    lv_label_set_text_fmt(bleAlertSub, "#" HEX_DIM " TOTAL FLAGGED# %u", (unsigned)bleTrackers);
}

void bleBuildUi()
{
    bleScr = themeNewScreen();
    themeAddBgLeft(bleScr);

    bleHead = lv_label_create(bleScr);
    lv_label_set_recolor(bleHead, true);
    lv_obj_set_style_text_font(bleHead, &lv_font_montserrat_20, 0);
    lv_obj_set_width(bleHead, COL_W);
    lv_obj_align(bleHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(bleScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(bleScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    bleInfo = lv_label_create(bleScr);
    lv_label_set_recolor(bleInfo, true);
    lv_obj_set_style_text_font(bleInfo, &lv_font_montserrat_16, 0);
    lv_obj_set_width(bleInfo, COL_W);
    lv_obj_align(bleInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    bleRecentLabel = lv_label_create(bleScr);
    lv_label_set_recolor(bleRecentLabel, true);
    lv_obj_set_style_text_font(bleRecentLabel, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(bleRecentLabel, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(bleRecentLabel, COL_W);
    lv_obj_align(bleRecentLabel, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(bleScr);

    lv_obj_t *panel = lv_obj_create(bleScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    bleAlert = lv_label_create(panel);
    lv_obj_set_style_text_font(bleAlert, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_align(bleAlert, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(bleAlert, "NO TRACKER\nNEARBY");
    lv_obj_align(bleAlert, LV_ALIGN_CENTER, 0, -10);

    bleAlertSub = lv_label_create(panel);
    lv_label_set_recolor(bleAlertSub, true);
    lv_obj_set_style_text_font(bleAlertSub, &lv_font_montserrat_14, 0);
    lv_obj_align(bleAlertSub, LV_ALIGN_BOTTOM_MID, 0, -28);

    lv_obj_t *hint = lv_label_create(panel);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(hint, "AIRTAG / TILE / SMARTTAG HEURISTIC");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -8);
}

static void bleEnter()
{
    bleCloseFiles();
    bleSeen.clear();
    bleTrackerSeen.clear();
    bleRows = bleTrackers = 0;
    lastTrackerMs = 0;
    for (int k = 0; k < 4; k++) bleRecent[k] = "";
    lv_screen_load(bleScr);
    bleRunning = true;
    bleSetPaused(false);
    toast("#" HEX_GREEN " SCANNING#");
}

static void bleLeave()
{
    bleCloseFiles();
    bleRunning = false;
    bleSetPaused(true);
}

static bool bleBack() { return false; }

static void bleLoop(char c, int, bool)
{
    if (c == 'g' || c == 'G' || c == ' ') {
        if (!bleRunning) { bleRunning = true; bleSetPaused(false); toast("#" HEX_GREEN " SCANNING#"); }
    } else if (c == 's' || c == 'S') {
        if (bleRunning) { bleRunning = false; bleSetPaused(true); toast("#" HEX_MAG " STOPPED#"); }
    } else if (c == 'e' || c == 'E') {
        bleCloseFiles();
        toast("#" HEX_GREEN " FILE CLOSED#");
    }

    BleEvent ev;
    while (blePoll(ev)) bleHandle(ev);

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 500) {
        lastUi = millis();
        bleUpdateUi();
    }
}

const App appBle = {
    "BLE SCAN", "PASSIVE BLE SCANNER",
    "Listens for BLE advertisements (never connects) and flags devices from makers known for trackers (Apple Find My, Tile, Samsung SmartTag) as a heuristic, not a confirmed match. Logs to WiGLE CSV.",
    bleEnter, bleLeave, bleLoop, bleBack
};

