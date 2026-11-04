// Include this AFTER lvgl.h in any file that sets label text with embedded HEX_* colours. It routes the two
// label setters through the theme so a non-default palette recolours the markup.
#pragma once
#include "theme.h"
#undef  lv_label_set_text
#undef  lv_label_set_text_fmt
#define lv_label_set_text     themeLabelSetText
#define lv_label_set_text_fmt themeLabelSetTextFmt
