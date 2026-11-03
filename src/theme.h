// Cyberpunk look shared by every screen. HEX_* strings feed LVGL's "#rrggbb text#" recolor markup.
#pragma once
#include <Arduino.h>
#include <lvgl.h>

#define HEX_CYAN  "00f0ff"
#define HEX_MAG   "ff2a6d"
#define HEX_YEL   "fcee0a"
#define HEX_GREEN "05ffa1"
#define HEX_DIM   "8f7fc7"
#define HEX_RED   "ff3b3b"
static const uint32_t C_BG    = 0x07050f;
static const uint32_t C_PANEL = 0x120b22;
static const uint32_t C_CYAN  = 0x00f0ff;
static const uint32_t C_MAG   = 0xff2a6d;
static const uint32_t C_GREEN = 0x05ffa1;
static const uint32_t C_TEXT  = 0xd6f6ff;
static const uint32_t C_DIM   = 0x8f7fc7;
static const uint32_t C_RED   = 0xff3b3b;

// Screen geometry: stats/list column on the left, panel on the right, divider between them.
static const int COL_W = 245;
static const int MAP_X = 254;
static const int MAP_W = 226;
static const int MAP_H = 222;

lv_obj_t *themeNewScreen();                          // new screen with the dark background and light text
lv_obj_t *themeAddBgLeft(lv_obj_t *parent);          // synthwave city behind the left column
lv_obj_t *themeBar(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, lv_opa_t opa);
void      themeDivider(lv_obj_t *parent);            // glowing magenta line between the two columns

// `rows` identical list rows (box + left accent bar + recolor-enabled label), stacked from y0, rowH
// apart, boxH tall, boxW wide. Every row is created hidden/unstyled (bg transparent, border 30% dim);
// the caller sets each row's text and toggles selected/used state on refresh, the same way menu.cpp
// and the Fox Hunt list already do it by hand. outBox/outBar/outText must each have room for `rows`.
void themeRowList(lv_obj_t *parent, int x, int y0, int boxW, int rowH, int boxH, int rows,
                   lv_obj_t **outBox, lv_obj_t **outBar, lv_obj_t **outText);
