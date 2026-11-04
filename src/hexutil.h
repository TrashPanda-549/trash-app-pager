// Hex encoding for the settings backup file. Pure C++ so it can be unit-tested on a PC.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string>
#include <vector>

static inline std::string hexEncode(const uint8_t *d, size_t n)
{
    static const char *H = "0123456789abcdef";
    std::string s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; i++) { s += H[d[i] >> 4]; s += H[d[i] & 15]; }
    return s;
}

static inline int hexVal(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : (c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1));
}

// false for odd length or any non-hex character
static inline bool hexDecode(const std::string &s, std::vector<uint8_t> &out)
{
    out.clear();
    if (s.size() & 1) return false;
    for (size_t i = 0; i < s.size(); i += 2) {
        int a = hexVal(s[i]), b = hexVal(s[i + 1]);
        if (a < 0 || b < 0) return false;
        out.push_back((uint8_t)(a << 4 | b));
    }
    return true;
}
