// Swaps the default palette's accent colours inside LVGL recolour markup ("#00f0ff text#") for another
// palette's. The firmware writes its label text with the default hex codes baked in; a theme change
// rewrites those codes just before the text reaches the label. Pure C++ so it can be unit-tested on a PC.
#pragma once
#include <string>
#include <strings.h>
#include <string.h>

// from[i] and to[i] are 6-digit hex strings, no '#'. Only a marker of the form "#rrggbb " (a '#', six hex
// digits, a space) is rewritten; the closing "#" and any other text are left alone.
static inline std::string themeRemapText(const char *in, const char *const *from, const char *const *to, int n)
{
    std::string out;
    size_t len = strlen(in);
    out.reserve(len);
    for (size_t i = 0; i < len; i++) {
        if (in[i] == '#' && i + 7 < len && in[i + 7] == ' ') {
            bool rewritten = false;
            for (int k = 0; k < n; k++) {
                if (strncasecmp(in + i + 1, from[k], 6) == 0) {
                    out += '#';
                    out.append(to[k], 6);
                    i += 6;                      // skip the six digits; the loop's i++ steps onto the space
                    rewritten = true;
                    break;
                }
            }
            if (rewritten) continue;
        }
        out += in[i];
    }
    return out;
}
