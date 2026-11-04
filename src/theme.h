// Cyberpunk look shared by every screen, with several palettes. The colour constants are variables set by
// themeSelect() before any screen is built; label text keeps writing the default palette's HEX_* codes,
// and theme_hook.h rewrites them to the active palette as the text is set.
#pragma once
#include <Arduino.h>
#include <lvgl.h>

// Default (SYNTHWAVE) accent colours as they appear inside label markup. Labels carry these literally;
// for any other theme they are remapped on the way into the label.
#define HEX_CYAN  "00f0ff"
#define HEX_MAG   "ff2a6d"
#define HEX_YEL   "fcee0a"
#define HEX_GREEN "05ffa1"
#define HEX_DIM   "8f7fc7"
#define HEX_RED   "ff3b3b"

// The active palette. Change only through themeSelect().
extern uint32_t C_BG, C_PANEL, C_CYAN, C_MAG, C_GREEN, C_YEL, C_TEXT, C_DIM, C_RED;

// Screen geometry: stats/list column on the left, panel on the right, divider between them.
static const int COL_W = 245;
static const int MAP_X = 254;
static const int MAP_W = 226;
static const int MAP_H = 222;

int         themeCount();
const char *themeName(int index);
int         themeIndex();                 // the active palette
void        themeSelect(int index);       // activates a palette (call before building screens)
void        themeLoad();                  // selects the palette saved in flash (default if none)
void        themeSave(int index);         // remembers a palette for the next boot

// Rewrites default-palette accent codes in recolour markup to the active palette's. Returns the text itself
// for the default theme or text with no markup; otherwise a pointer valid until the next call.
const char *themeFixText(const char *text);

// Label setters that apply themeFixText(); theme_hook.h makes lv_label_set_text* call these.
void themeLabelSetText(lv_obj_t *label, const char *text);
void themeLabelSetTextFmt(lv_obj_t *label, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

lv_obj_t *themeNewScreen();                          // new screen with the dark background and light text
lv_obj_t *themeAddBgLeft(lv_obj_t *parent);          // synthwave city behind the left column (tinted per theme)
void      themeTintArt(lv_obj_t *img);               // tints a piece of artwork to the active palette
lv_obj_t *themeBar(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, lv_opa_t opa);
void      themeDivider(lv_obj_t *parent);            // glowing line between the two columns

// `rows` identical list rows (box + left accent bar + recolor-enabled label), stacked from y0, rowH
// apart, boxH tall, boxW wide. Every row is created hidden/unstyled (bg transparent, border 30% dim);
// the caller sets each row's text and toggles selected/used state on refresh, the same way menu.cpp
// and the Fox Hunt list already do it by hand. outBox/outBar/outText must each have room for `rows`.
void themeRowList(lv_obj_t *parent, int x, int y0, int boxW, int rowH, int boxH, int rows,
                   lv_obj_t **outBox, lv_obj_t **outBar, lv_obj_t **outText);
