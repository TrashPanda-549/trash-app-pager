#include "theme.h"
#include "bg_left.h"   // 110 KB image; only this file includes it so it is stored once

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
