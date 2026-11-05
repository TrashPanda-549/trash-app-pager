#include "app_help.h"
#include "app_common.h"

struct HelpPage { const char *title; const char *body; };
static const HelpPage HELP_PAGES[] = {
    {"GENERAL",
     "Wheel: move / adjust\nPress/Enter: open or OK\n1-9: pick a menu item\nBackspace: go back\nHold encoder at boot:\nopens Launcher"},
    {"WARDRIVE",
     "G start   S stop\nSpace toggles\nA scan mode:\nPASS300 / ACT100 / TABLE\n(active = sends probes)\nM mesh   E new session\nU upload (home Wi-Fi)\nWheel zooms the map"},
    {"WD CORE",
     "Collects from nodes\nG start   S stop\nWheel: scroll node list\nMAC: set it on a node\nHELD: waiting for GPS\nTag: W WarHog P Piglet\nB Biscuit, none = C5"},
    {"WD UPLOAD",
     "U or press: upload\nnew files to WiGLE and\nWDGWars. S cancels.\nKeys: Settings, UPLOAD\nKEYS, or text files in\n/loot: wigle_api_name\n.txt, wigle_api_token\n.txt, wdg_key.txt"},
    {"BLE SCAN",
     "Passive BLE scanner.\nFlags tracker makers\n(Apple Find My, Tile,\nSmartTag) as a hint.\nLogs to WiGLE CSV."},
    {"FOX HUNT",
     "Wheel: pick a device\nPress: lock on, track\nits signal on the radar\nBackspace: unlock, then\nback to the menu"},
    {"SUBGHZ VIEW",
     "Spectrum waterfall.\nB cycles the band:\n902-928, 433-435,\nwideband.\nEnergy detection only,\nnothing is sent."},
    {"MC CHAT",
     "Tabs: CHAT NODES DMS ME\nWheel: change tab\nPress: go in\nNODES: press = DM\nNODES: F fav, T filter\nME: press = advert\nBackspace: back a step\nThis app transmits."},
    {"SETTINGS",
     "Wheel selects; press\nedits.\nWI-FI: pick a network;\nknown ones auto-join\nfrom the menu.\nTHEME: pick from a list;\nthe Pager restarts.\nPOWER: off / sleep"},
};
static const int HELP_COUNT = sizeof(HELP_PAGES) / sizeof(HELP_PAGES[0]);

static lv_obj_t *helpScr, *helpHead, *helpList, *helpBody;
static int       helpSel = 0;

static void helpUpdateUi()
{
    String list;
    for (int i = 0; i < HELP_COUNT; i++) {
        list += String(i == helpSel ? "#" HEX_CYAN " > " : "#" HEX_DIM "   ") + HELP_PAGES[i].title + "#\n";
    }
    lv_label_set_text(helpList, list.c_str());
    lv_label_set_text_fmt(helpBody, "#" HEX_CYAN " %s#\n\n%s", HELP_PAGES[helpSel].title, HELP_PAGES[helpSel].body);
}

void helpBuildUi()
{
    helpScr = themeNewScreen();
    themeAddBgLeft(helpScr);

    helpHead = lv_label_create(helpScr);
    lv_label_set_recolor(helpHead, true);
    lv_obj_set_style_text_font(helpHead, &lv_font_montserrat_20, 0);
    lv_obj_set_width(helpHead, COL_W);
    lv_obj_align(helpHead, LV_ALIGN_TOP_LEFT, 5, 4);
    lv_label_set_text(helpHead, "#" HEX_CYAN " HELP#  #" HEX_DIM " WHEEL = PAGE#");
    themeBar(helpScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(helpScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    helpList = lv_label_create(helpScr);
    lv_label_set_recolor(helpList, true);
    lv_obj_set_style_text_font(helpList, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(helpList, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_width(helpList, COL_W);
    lv_obj_align(helpList, LV_ALIGN_TOP_LEFT, 5, 40);

    themeDivider(helpScr);

    lv_obj_t *panel = lv_obj_create(helpScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    helpBody = lv_label_create(panel);
    lv_label_set_recolor(helpBody, true);
    lv_obj_set_style_text_font(helpBody, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(helpBody, LV_LABEL_LONG_MODE_CLIP);
    lv_obj_set_size(helpBody, MAP_W - 16, MAP_H - 12);
    lv_obj_align(helpBody, LV_ALIGN_TOP_LEFT, 8, 6);
}

static void helpEnter()
{
    if (!helpScr) helpBuildUi();
    lv_screen_load(helpScr);
    helpUpdateUi();
}
static void helpLeave() {}
static bool helpBack() { return false; }
static void helpLoop(char c, int wheel, bool)
{
    int d = wheel + (c == 'j' ? 1 : (c == 'k' ? -1 : 0));
    if (d) { helpSel = ((helpSel + d) % HELP_COUNT + HELP_COUNT) % HELP_COUNT; helpUpdateUi(); }
}

const App appHelp = {
    "HELP", "KEYS FOR EACH APP",
    "A page per app listing its keys and what the on-screen counters mean. Wheel switches pages.",
    helpEnter, helpLeave, helpLoop, helpBack
};

