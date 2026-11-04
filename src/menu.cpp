#include "menu.h"
#include "theme.h"
#include "theme_hook.h"   // label text carries default-palette colours; the hook maps them to the active theme
#include <WiFi.h>

#ifndef APP_VERSION
#define APP_VERSION "dev"
#endif

static const int ROW_Y0 = 40;      // first row
static const int ROW_H  = 34;
static const int ROWS   = 5;       // rows visible at once

// Wi-Fi status icon, top-right of the title row: 4 ascending signal bars, green when connected,
// red with a diagonal slash through them when not.
static const int WIFI_ICON_X = 205, WIFI_ICON_Y = 5, WIFI_ICON_H = 21;
static const int WIFI_BAR_W = 4, WIFI_BAR_STEP = 7;
static const int WIFI_BAR_H[4] = {6, 11, 16, 21};
static lv_obj_t *wifiBars_[4];
static lv_obj_t *wifiSlash_;
static int        wifiIconState_ = -1;   // -1 forces the first refresh

static const App          *apps_ = nullptr;
static const MenuCategory *cats_ = nullptr;
static int                 catCount_ = 0;

enum MenuLevel { MENU_CATS, MENU_APPS };
static MenuLevel level_  = MENU_CATS;
static int catSel_ = 0, catTop_ = 0;
static int appSel_ = 0, appTop_ = 0;   // selection within whichever category is open
static int curCat_ = -1;               // which category is open, while level_ == MENU_APPS

static lv_obj_t *scr_;
static lv_obj_t *titleLabel_;
static lv_obj_t *rowBox_[ROWS];
static lv_obj_t *rowBar_[ROWS];
static lv_obj_t *rowText_[ROWS];
static lv_obj_t *nameLabel_, *tagLabel_, *descLabel_, *statusLabel_, *hintLabel_, *noteLabel_;

static int  curCount() { return level_ == MENU_CATS ? catCount_ : cats_[curCat_].appCount; }
static const char *rowLabel(int i)
{
    return level_ == MENU_CATS ? cats_[i].name : apps_[cats_[curCat_].appIndices[i]].name;
}

static void refresh()
{
    int n = curCount();
    int sel = level_ == MENU_CATS ? catSel_ : appSel_;
    int top = level_ == MENU_CATS ? catTop_ : appTop_;

    lv_label_set_text(titleLabel_, level_ == MENU_CATS ? "MAIN MENU" : cats_[curCat_].name);

    for (int r = 0; r < ROWS; r++) {
        int i = top + r;
        bool used = i < n;
        bool on = used && i == sel;
        if (used) {
            lv_label_set_text_fmt(rowText_[r], "%d  %s", i + 1, rowLabel(i));
            lv_obj_set_style_text_color(rowText_[r], lv_color_hex(on ? C_TEXT : C_DIM), 0);
            lv_obj_set_style_text_font(rowText_[r], &lv_font_montserrat_20, 0);
            lv_obj_set_style_border_opa(rowBox_[r], LV_OPA_TRANSP, 0);
        } else {   // row past the end of the list: fully blank, nothing drawn
            lv_label_set_text(rowText_[r], "");
            lv_obj_set_style_border_opa(rowBox_[r], LV_OPA_TRANSP, 0);
        }
        lv_obj_set_style_bg_opa(rowBox_[r], on ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(rowBar_[r], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_opa(rowText_[r], used ? LV_OPA_COVER : LV_OPA_50, 0);
    }

    if (n > 0) {
        if (level_ == MENU_CATS) {
            lv_label_set_text(nameLabel_, cats_[sel].name);
            lv_label_set_text(tagLabel_, cats_[sel].tagline);
            lv_label_set_text(descLabel_, cats_[sel].desc);
        } else {
            const App &a = apps_[cats_[curCat_].appIndices[sel]];
            lv_label_set_text(nameLabel_, a.name);
            lv_label_set_text(tagLabel_, a.tagline);
            lv_label_set_text(descLabel_, a.desc);
        }
    }

    lv_label_set_text(hintLabel_, level_ == MENU_CATS ? "WHEEL SELECT   PRESS OPEN"
                                                        : "WHEEL SELECT   PRESS OPEN   BACK=CATEGORIES");
}

static void refreshWifiIcon()
{
    int state = WiFi.status() == WL_CONNECTED ? 1 : 0;
    if (state == wifiIconState_) return;
    wifiIconState_ = state;
    uint32_t col = state ? C_GREEN : C_RED;
    for (int i = 0; i < 4; i++) lv_obj_set_style_bg_color(wifiBars_[i], lv_color_hex(col), 0);
    lv_obj_set_style_opa(wifiSlash_, state ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
}

void menuBuild(const App *apps, int /*appCount*/, const MenuCategory *cats, int catCount)
{
    apps_ = apps;
    cats_ = cats;
    catCount_ = catCount;
    scr_ = themeNewScreen();

    themeAddBgLeft(scr_);

    titleLabel_ = lv_label_create(scr_);
    lv_obj_set_style_text_font(titleLabel_, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(titleLabel_, lv_color_hex(C_CYAN), 0);
    lv_label_set_text(titleLabel_, "MAIN MENU");
    lv_obj_align(titleLabel_, LV_ALIGN_TOP_LEFT, 5, 4);

    // Firmware version, small, between the title and the Wi-Fi icon.
    lv_obj_t *verLabel = lv_label_create(scr_);
    lv_obj_set_style_text_font(verLabel, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(verLabel, lv_color_hex(C_DIM), 0);
    lv_label_set_text(verLabel, "v" APP_VERSION);
    lv_obj_align(verLabel, LV_ALIGN_TOP_LEFT, 150, 12);
    themeBar(scr_, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(scr_, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    for (int i = 0; i < 4; i++) {
        wifiBars_[i] = lv_obj_create(scr_);
        lv_obj_remove_style_all(wifiBars_[i]);
        lv_obj_set_size(wifiBars_[i], WIFI_BAR_W, WIFI_BAR_H[i]);
        lv_obj_set_pos(wifiBars_[i], WIFI_ICON_X + i * WIFI_BAR_STEP, WIFI_ICON_Y + (WIFI_ICON_H - WIFI_BAR_H[i]));
        lv_obj_set_style_bg_opa(wifiBars_[i], LV_OPA_COVER, 0);
        lv_obj_set_style_bg_color(wifiBars_[i], lv_color_hex(C_RED), 0);
    }
    wifiSlash_ = lv_line_create(scr_);
    lv_obj_set_pos(wifiSlash_, WIFI_ICON_X - 2, WIFI_ICON_Y - 2);
    lv_obj_set_size(wifiSlash_, 4 * WIFI_BAR_STEP + 2, WIFI_ICON_H + 4);
    static lv_point_precise_t wifiSlashPts[2] = {{0, 0}, {4 * WIFI_BAR_STEP + 2, WIFI_ICON_H + 4}};
    lv_line_set_points(wifiSlash_, wifiSlashPts, 2);
    lv_obj_set_style_line_width(wifiSlash_, 2, 0);
    lv_obj_set_style_line_color(wifiSlash_, lv_color_hex(C_RED), 0);

    for (int r = 0; r < ROWS; r++) {
        int y = ROW_Y0 + r * ROW_H;
        rowBox_[r] = lv_obj_create(scr_);
        lv_obj_remove_style_all(rowBox_[r]);
        lv_obj_set_size(rowBox_[r], COL_W - 8, ROW_H - 6);
        lv_obj_set_pos(rowBox_[r], 5, y);
        lv_obj_set_style_bg_color(rowBox_[r], lv_color_hex(C_MAG), 0);
        lv_obj_set_style_border_color(rowBox_[r], lv_color_hex(C_DIM), 0);
        lv_obj_set_style_border_width(rowBox_[r], 1, 0);

        rowBar_[r] = themeBar(rowBox_[r], 0, 0, 3, ROW_H - 6, C_CYAN, LV_OPA_TRANSP);

        rowText_[r] = lv_label_create(rowBox_[r]);
        lv_label_set_long_mode(rowText_[r], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(rowText_[r], COL_W - 8 - 16);
        lv_obj_align(rowText_[r], LV_ALIGN_LEFT_MID, 10, 0);
    }

    themeDivider(scr_);

    lv_obj_t *panel = lv_obj_create(scr_);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    nameLabel_ = lv_label_create(panel);
    lv_obj_set_style_text_font(nameLabel_, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(nameLabel_, lv_color_hex(C_CYAN), 0);
    lv_label_set_long_mode(nameLabel_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(nameLabel_, MAP_W - 20);
    lv_obj_align(nameLabel_, LV_ALIGN_TOP_LEFT, 10, 10);

    themeBar(panel, 10, 42, 60, 2, C_MAG, LV_OPA_COVER);

    tagLabel_ = lv_label_create(panel);
    lv_obj_set_style_text_font(tagLabel_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(tagLabel_, lv_color_hex(C_MAG), 0);
    lv_label_set_long_mode(tagLabel_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(tagLabel_, MAP_W - 20);
    lv_obj_align(tagLabel_, LV_ALIGN_TOP_LEFT, 10, 52);

    descLabel_ = lv_label_create(panel);
    lv_obj_set_style_text_font(descLabel_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(descLabel_, lv_color_hex(C_TEXT), 0);
    // Fixed height with DOTS: a long description is cut off with "..." above the status line instead of
    // running into it.
    lv_label_set_long_mode(descLabel_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(descLabel_, MAP_W - 20, 96);
    lv_obj_align(descLabel_, LV_ALIGN_TOP_LEFT, 10, 76);

    statusLabel_ = lv_label_create(panel);
    lv_label_set_recolor(statusLabel_, true);
    lv_obj_set_style_text_font(statusLabel_, &lv_font_montserrat_12, 0);   // 12 so GPS, SD and BAT 100%+ fit one line
    lv_obj_align(statusLabel_, LV_ALIGN_BOTTOM_LEFT, 10, -28);

    noteLabel_ = lv_label_create(panel);   // a warning line between the description and the status line
    lv_label_set_recolor(noteLabel_, true);
    lv_obj_set_style_text_font(noteLabel_, &lv_font_montserrat_12, 0);
    lv_label_set_long_mode(noteLabel_, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(noteLabel_, MAP_W - 20);
    lv_obj_align(noteLabel_, LV_ALIGN_BOTTOM_LEFT, 10, -46);
    lv_obj_add_flag(noteLabel_, LV_OBJ_FLAG_HIDDEN);

    hintLabel_ = lv_label_create(panel);
    lv_obj_set_style_text_font(hintLabel_, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(hintLabel_, lv_color_hex(C_DIM), 0);
    lv_obj_align(hintLabel_, LV_ALIGN_BOTTOM_LEFT, 10, -8);

    refresh();
}

void menuSetNote(const char *text)
{
    static char last[140] = "";
    if (!noteLabel_ || strcmp(text, last) == 0) return;
    strncpy(last, text, sizeof(last) - 1);
    last[sizeof(last) - 1] = 0;
    if (text[0]) {
        lv_label_set_text(noteLabel_, text);
        lv_obj_clear_flag(noteLabel_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_height(descLabel_, 66);   // make room: the description loses its last line while a note shows
    } else {
        lv_obj_add_flag(noteLabel_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_height(descLabel_, 96);
    }
}

void menuShow()
{
    // Deliberately doesn't reset level_/selection: leaving an app lands back on the same
    // category list it was opened from, not all the way back at the top - one page at a time,
    // same as Backspace inside an app.
    lv_screen_load(scr_);
    refresh();
    refreshWifiIcon();
}

int menuLoop(char key, int wheel, bool press, const char *gps, bool sdOk, int battPct, bool charging)
{
    int n = curCount();
    int &sel = (level_ == MENU_CATS) ? catSel_ : appSel_;
    int &top = (level_ == MENU_CATS) ? catTop_ : appTop_;

    if (n > 0 && wheel) {
        sel = ((sel + wheel) % n + n) % n;
        if (sel < top) top = sel;
        if (sel >= top + ROWS) top = sel - ROWS + 1;
        refresh();
    }

    refreshWifiIcon();

    static char last[80];
    char now[80];
    char bat[24] = "";
    if (battPct >= 0) {   // red at 15% or less unless it is charging
        bool low = battPct <= 15 && !charging;
        snprintf(bat, sizeof(bat), "  #%s BAT# %d%%%s", low ? HEX_RED : HEX_DIM, battPct, charging ? "+" : "");
    }
    snprintf(now, sizeof(now), "#" HEX_DIM " GPS# %s  #" HEX_DIM " SD# %s%s", gps, sdOk ? "OK" : "NONE", bat);
    if (strcmp(now, last) != 0) {
        strcpy(last, now);
        lv_label_set_text(statusLabel_, now);
    }

    if (key == 0x08) {   // Backspace: one level up, from an app list back to categories
        if (level_ == MENU_APPS) {
            level_ = MENU_CATS;
            refresh();
        }
        return -1;
    }

    if (key >= '1' && key <= '9' && key - '1' < n) sel = key - '1';
    bool activate = press || key == '\n' || key == '\r' || (key >= '1' && key <= '9' && key - '1' < n);
    if (!activate || n == 0) return -1;

    if (level_ == MENU_CATS) {
        if (cats_[sel].appCount <= 0) return -1;
        curCat_ = sel;
        if (cats_[sel].appCount == 1) return cats_[sel].appIndices[0];   // nothing to pick, open it directly
        level_ = MENU_APPS;
        appSel_ = 0;
        appTop_ = 0;
        refresh();
        return -1;
    }
    return cats_[curCat_].appIndices[sel];
}
