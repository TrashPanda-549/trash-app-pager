#include "theme.h"
#include "theme_remap.h"
#include "bg_left.h"   // 110 KB image; only this file includes it so it is stored once
#include <Preferences.h>
#include <stdarg.h>
#include <string>

// ---- palettes ----
struct Palette {
    const char *name;
    uint32_t bg, panel, cyan, mag, green, yel, text, dim, red;
};
// cyan = main accent, mag = second accent (also used for warnings/stopped states), green = good, yel = caution.
static const Palette PALETTES[] = {
    {"SYNTHWAVE", 0x07050f, 0x120b22, 0x00f0ff, 0xff2a6d, 0x05ffa1, 0xfcee0a, 0xd6f6ff, 0x8f7fc7, 0xff3b3b},
    {"MATRIX",    0x020a04, 0x07160b, 0x00ff66, 0xff9d00, 0x39ff14, 0xe6ff4d, 0xcfffd9, 0x4f9a68, 0xff4d4d},
    {"AMBER",     0x050300, 0x1a1100, 0xffb000, 0xff6a00, 0xa6ff3d, 0xffe14d, 0xfff3d6, 0xb08a40, 0xff4040},
    {"ICE",       0x040a14, 0x0c1a2e, 0x7fd8ff, 0x5b8cff, 0x7dffd1, 0xffe58a, 0xe8f4ff, 0x7f93b8, 0xff5a6e},
    {"CONTRAST",  0x000000, 0x101010, 0xffffff, 0xffd400, 0x00ff6a, 0xffd400, 0xffffff, 0xc0c0c0, 0xff3030},
};
static const int PALETTE_COUNT = sizeof(PALETTES) / sizeof(PALETTES[0]);

// The colour variables start as the default palette so anything initialised before themeSelect() is right.
uint32_t C_BG = 0x07050f, C_PANEL = 0x120b22, C_CYAN = 0x00f0ff, C_MAG = 0xff2a6d, C_GREEN = 0x05ffa1,
         C_YEL = 0xfcee0a, C_TEXT = 0xd6f6ff, C_DIM = 0x8f7fc7, C_RED = 0xff3b3b;
static int curTheme = 0;

int         themeCount() { return PALETTE_COUNT; }
const char *themeName(int i) { return PALETTES[i >= 0 && i < PALETTE_COUNT ? i : 0].name; }
int         themeIndex() { return curTheme; }

void themeSelect(int i)
{
    if (i < 0 || i >= PALETTE_COUNT) i = 0;
    curTheme = i;
    const Palette &p = PALETTES[i];
    C_BG = p.bg; C_PANEL = p.panel; C_CYAN = p.cyan; C_MAG = p.mag; C_GREEN = p.green;
    C_YEL = p.yel; C_TEXT = p.text; C_DIM = p.dim; C_RED = p.red;
}

void themeLoad()
{
    Preferences pr;
    pr.begin("wd", true);
    uint8_t i = pr.getUChar("theme", 0);
    pr.end();
    themeSelect(i);
}

void themeSave(int i)
{
    Preferences pr;
    pr.begin("wd", false);
    pr.putUChar("theme", (uint8_t)i);
    pr.end();
}

// ---- remapping the accent codes inside label text ----
const char *themeFixText(const char *text)
{
    if (curTheme == 0 || !text || !strchr(text, '#')) return text;
    static std::string out;
    static char fromBuf[6][7], toBuf[6][7];
    static const char *from[6], *to[6];
    const Palette &p = PALETTES[curTheme];
    const uint32_t def[6] = {0x00f0ff, 0xff2a6d, 0xfcee0a, 0x05ffa1, 0x8f7fc7, 0xff3b3b};   // HEX_CYAN .. HEX_RED
    const uint32_t now[6] = {p.cyan, p.mag, p.yel, p.green, p.dim, p.red};
    for (int k = 0; k < 6; k++) {
        snprintf(fromBuf[k], 7, "%06x", (unsigned)def[k]);
        snprintf(toBuf[k], 7, "%06x", (unsigned)now[k]);
        from[k] = fromBuf[k];
        to[k] = toBuf[k];
    }
    out = themeRemapText(text, from, to, 6);
    return out.c_str();
}

// theme_hook.h is deliberately not included in this file, so lv_label_set_text below is LVGL's own.
void themeLabelSetText(lv_obj_t *label, const char *text)
{
    lv_label_set_text(label, themeFixText(text));
}

void themeLabelSetTextFmt(lv_obj_t *label, const char *fmt, ...)
{
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n < 0) { va_end(ap2); return; }
    std::string buf((size_t)n + 1, '\0');
    vsnprintf(&buf[0], buf.size(), fmt, ap2);
    va_end(ap2);
    lv_label_set_text(label, themeFixText(buf.c_str()));
}

void themeTintArt(lv_obj_t *img)
{
    if (curTheme == 0) return;                     // the default art is already in the default colours
    lv_obj_set_style_image_recolor(img, lv_color_hex(C_CYAN), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_30, 0);
    lv_obj_set_style_opa(img, LV_OPA_30, 0);       // a faint watermark: the picture's own dark background barely shows
}

lv_obj_t *themeNewScreen()
{
    // The default LVGL theme here is light, so every color is set explicitly.
    lv_obj_t *scr = lv_obj_create(nullptr);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(scr, lv_color_hex(C_TEXT), 0);
    return scr;
}

lv_obj_t *themeAddBgLeft(lv_obj_t *parent)
{
    static lv_image_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    dsc.header.magic  = LV_IMAGE_HEADER_MAGIC;
    dsc.header.cf     = LV_COLOR_FORMAT_RGB565;
    dsc.header.w      = BG_LEFT_W;
    dsc.header.h      = BG_LEFT_H;
    dsc.header.stride = BG_LEFT_W * 2;
    dsc.data_size     = sizeof(bg_left_data);
    dsc.data          = bg_left_data;
    lv_obj_t *bg = lv_image_create(parent);
    lv_image_set_src(bg, &dsc);
    lv_obj_set_pos(bg, 0, 0);
    themeTintArt(bg);
    return bg;
}

lv_obj_t *themeBar(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, lv_opa_t opa)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, h);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    return o;
}

void themeDivider(lv_obj_t *parent)
{
    themeBar(parent, MAP_X - 5, 0, 3, MAP_H, C_MAG, LV_OPA_30);
    themeBar(parent, MAP_X - 4, 0, 1, MAP_H, C_MAG, LV_OPA_COVER);
    themeBar(parent, MAP_X - 4, 0, 1, 24, C_CYAN, LV_OPA_COVER);
}

void themeRowList(lv_obj_t *parent, int x, int y0, int boxW, int rowH, int boxH, int rows,
                   lv_obj_t **outBox, lv_obj_t **outBar, lv_obj_t **outText)
{
    for (int r = 0; r < rows; r++) {
        lv_obj_t *box = lv_obj_create(parent);
        lv_obj_remove_style_all(box);
        lv_obj_set_size(box, boxW, boxH);
        lv_obj_set_pos(box, x, y0 + r * rowH);
        lv_obj_set_style_bg_color(box, lv_color_hex(C_MAG), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(C_DIM), 0);
        lv_obj_set_style_border_width(box, 1, 0);
        lv_obj_set_style_border_opa(box, LV_OPA_30, 0);

        lv_obj_t *bar = themeBar(box, 0, 0, 3, boxH, C_CYAN, LV_OPA_TRANSP);

        lv_obj_t *text = lv_label_create(box);
        lv_label_set_recolor(text, true);
        lv_label_set_long_mode(text, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(text, boxW - 8 - 14);
        lv_obj_align(text, LV_ALIGN_LEFT_MID, 8, 0);

        outBox[r] = box;
        outBar[r] = bar;
        outText[r] = text;
    }
}
