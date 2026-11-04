// Host-side tests for the pure logic in src/ (no Arduino, no radio). Run with tests/run.sh.
#include <stdio.h>
#include <string>
#include <vector>
#include "../src/wdcore_parse.h"
#include "../src/wigle_auth.h"
#include "../src/hexutil.h"
#include "../src/theme_remap.h"
#include "../src/mc_util.h"

static int failures = 0, checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define PARSE(str, rec) wdParseLine((str), strlen(str), (rec))

static void testParse()
{
    WdRecord r;
    CHECK(PARSE("AA:BB:CC:DD:EE:FF,MyNet,[WPA2_PSK],6,-55,W", r));
    CHECK(r.bssid[0] == 0xAA && r.bssid[5] == 0xFF);
    CHECK(!strcmp(r.ssid, "MyNet") && !strcmp(r.security, "[WPA2_PSK]"));
    CHECK(r.channel == 6 && r.rssi == -55 && !r.ble);

    // an SSID that itself contains commas is kept whole, because fields are counted from the right
    CHECK(PARSE("aa:bb:cc:dd:ee:ff,a,b,c,[OPEN],11,-70,W", r));
    CHECK(!strcmp(r.ssid, "a,b,c") && r.channel == 11 && r.rssi == -70);

    // BLE rows have an empty SSID and type B
    CHECK(PARSE("11:22:33:44:55:66,,[BLE],0,-80,B", r));
    CHECK(r.ble && r.ssid[0] == 0 && r.channel == 0 && r.rssi == -80);

    // hidden Wi-Fi network: empty SSID, but type W
    CHECK(PARSE("11:22:33:44:55:66,,[OPEN],1,-60,W", r));
    CHECK(!r.ble && r.ssid[0] == 0);

    // line endings are stripped
    CHECK(PARSE("AA:BB:CC:DD:EE:FF,Net,[OPEN],36,-90,W\r\n", r));
    CHECK(r.channel == 36 && !r.ble);

    // 5 GHz channel and a missing type letter (still a record, treated as Wi-Fi)
    CHECK(PARSE("AA:BB:CC:DD:EE:FF,Net,[OPEN],149,-50,", r));
    CHECK(r.channel == 149 && !r.ble);

    // things that are not records
    CHECK(!PARSE("", r));
    CHECK(!PARSE("hello", r));
    CHECK(!PARSE("AA:BB:CC:DD:EE:FF,Net,[OPEN],6", r));                 // too few fields
    CHECK(!PARSE("AA:BB:CC:DD:EE:FF,Net,[OPEN],6,-55", r));             // one comma short
    CHECK(!PARSE("ZZ:BB:CC:DD:EE:FF,Net,[OPEN],6,-55,W", r));           // bad MAC
    CHECK(!PARSE("AA:BB:CC:DD:EE,Net,[OPEN],6,-55,W", r));              // short MAC
    CHECK(!PARSE(",,,,,", r));
    CHECK(!PARSE(",", r));

    // far too long: truncated to the packet limit without overflowing anything
    std::string big = "AA:BB:CC:DD:EE:FF,";
    big += std::string(500, 'x');
    big += ",[OPEN],6,-55,W";
    bool ok = PARSE(big.c_str(), r);
    (void)ok;   // either result is fine; the point is no crash or overrun (run under the sanitizers)
    CHECK(strlen(r.ssid) < sizeof(r.ssid));

    // a long SSID is cut to fit the record, not overrun
    std::string longSsid = "AA:BB:CC:DD:EE:FF," + std::string(60, 'y') + ",[OPEN],6,-55,W";
    CHECK(PARSE(longSsid.c_str(), r) && strlen(r.ssid) == sizeof(r.ssid) - 1);
}

static void testSplit()
{
    const int NUM = 38;
    uint8_t s, e;
    wdSplitChannels(0, 1, NUM, s, e);
    CHECK(s == 0 && e == NUM - 1);

    wdSplitChannels(0, 2, NUM, s, e); CHECK(s == 0 && e == 18);
    wdSplitChannels(1, 2, NUM, s, e); CHECK(s == 19 && e == 37);

    // for any node count up to 40: ranges stay in bounds, never run backwards, and together cover every channel
    for (int n = 1; n <= 40; n++) {
        std::vector<bool> covered(NUM, false);
        for (int k = 0; k < n; k++) {
            wdSplitChannels(k, n, NUM, s, e);
            CHECK(s <= e && e < NUM);
            for (int c = s; c <= e && c < NUM; c++) covered[c] = true;
        }
        bool all = true;
        for (bool b : covered) all = all && b;
        CHECK(all);
    }
    wdSplitChannels(0, 0, NUM, s, e);   // zero nodes is treated as one
    CHECK(s == 0 && e == NUM - 1);
}

static void testAuth()
{
    CHECK(!strcmp(wigleAuth("[OPEN]"), "[ESS]"));
    CHECK(!strcmp(wigleAuth("[WEP]"), "[WEP][ESS]"));
    CHECK(!strcmp(wigleAuth("[WPA2_PSK]"), "[WPA2-PSK-CCMP][ESS]"));
    CHECK(!strcmp(wigleAuth("[WPA_WPA2_PSK]"), "[WPA-PSK-TKIP][WPA2-PSK-CCMP][ESS]"));
    CHECK(!strcmp(wigleAuth("[WPA3_PSK]"), "[WPA3-SAE-CCMP][ESS]"));
    CHECK(!strcmp(wigleAuth("[WPA2]"), "[WPA2-EAP-CCMP][ESS]"));
    CHECK(!strcmp(wigleAuth("[WPA2_ENTERPRISE]"), "[WPA2-EAP-CCMP][ESS]"));
    CHECK(!strcmp(wigleAuth("[WPA2_WPA3_PSK]"), "[WPA2-PSK-CCMP][WPA3-SAE-CCMP][ESS]"));
    // not in the table: passes through untouched
    CHECK(!strcmp(wigleAuth("[BLE]"), "[BLE]"));
    CHECK(!strcmp(wigleAuth("[WPA2-PSK-CCMP][ESS]"), "[WPA2-PSK-CCMP][ESS]"));
    CHECK(!strcmp(wigleAuth(""), ""));
}

static void testHex()
{
    const uint8_t raw[] = {0x00, 0x01, 0x7f, 0x80, 0xff, 0x41};
    std::string h = hexEncode(raw, sizeof(raw));
    CHECK(h == "00017f80ff41");
    std::vector<uint8_t> back;
    CHECK(hexDecode(h, back) && back.size() == sizeof(raw) && !memcmp(back.data(), raw, sizeof(raw)));
    CHECK(hexDecode("00017F80FF41", back) && back.size() == 6 && back[4] == 0xff);   // upper case is fine
    CHECK(hexDecode("", back) && back.empty());
    CHECK(!hexDecode("abc", back));       // odd length
    CHECK(!hexDecode("zz", back));        // not hex
    CHECK(!hexDecode("0g", back));
    CHECK(hexEncode(nullptr, 0).empty());
}


static void testRemap()
{
    const char *from[3] = {"00f0ff", "ff2a6d", "05ffa1"};
    const char *to[3]   = {"ffb000", "ff6a00", "a6ff3d"};
    auto R = [&](const char *t) { return themeRemapText(t, from, to, 3); };

    CHECK(R("#00f0ff HELLO#") == "#ffb000 HELLO#");
    CHECK(R("#ff2a6d A# and #05ffa1 B#") == "#ff6a00 A# and #a6ff3d B#");
    CHECK(R("#00F0FF Upper#") == "#ffb000 Upper#");                 // hex digits are case-insensitive
    CHECK(R("plain text") == "plain text");
    CHECK(R("") == "");
    CHECK(R("#") == "#");
    CHECK(R("ab#c") == "ab#c");
    CHECK(R("#123456 other colour#") == "#123456 other colour#");   // not in the table: untouched
    CHECK(R("#00f0ff") == "#00f0ff");                               // no trailing space: not a marker
    CHECK(R("#00f0ffX not marker#") == "#00f0ffX not marker#");
    CHECK(R("100# done") == "100# done");
    CHECK(R("#00f0ff #ff2a6d x##") == "#ffb000 #ff6a00 x##");       // adjacent markers
    CHECK(R("A #00f0ff x# B #00f0ff y#") == "A #ffb000 x# B #ffb000 y#");
    // text length is preserved (markers are the same width before and after)
    std::string in = "#00f0ff GPS# #ff2a6d NO FIX# 12345";
    CHECK(R(in.c_str()).size() == in.size());
}

static void testMcUtil()
{
    char b[16];
    mcAgeText(0, b, sizeof(b));       CHECK(!strcmp(b, "now"));
    mcAgeText(4, b, sizeof(b));       CHECK(!strcmp(b, "now"));
    mcAgeText(5, b, sizeof(b));       CHECK(!strcmp(b, "5s"));
    mcAgeText(59, b, sizeof(b));      CHECK(!strcmp(b, "59s"));
    mcAgeText(60, b, sizeof(b));      CHECK(!strcmp(b, "1m"));
    mcAgeText(3599, b, sizeof(b));    CHECK(!strcmp(b, "59m"));
    mcAgeText(3600, b, sizeof(b));    CHECK(!strcmp(b, "1h"));
    mcAgeText(86399, b, sizeof(b));   CHECK(!strcmp(b, "23h"));
    mcAgeText(86400, b, sizeof(b));   CHECK(!strcmp(b, "1d"));
    mcAgeText(4000000000u, b, sizeof(b)); CHECK(strlen(b) < sizeof(b));
    char tiny[3]; mcAgeText(3600, tiny, sizeof(tiny)); CHECK(strlen(tiny) < sizeof(tiny));

    CHECK(!strcmp(mcTypeName(1), "CHT")); CHECK(!strcmp(mcTypeName(2), "RPT"));
    CHECK(!strcmp(mcTypeName(3), "ROM")); CHECK(!strcmp(mcTypeName(4), "SNS"));
    CHECK(!strcmp(mcTypeName(0), "???")); CHECK(!strcmp(mcTypeName(99), "???"));
    CHECK(mcCanDm(1) && !mcCanDm(2) && !mcCanDm(3) && !mcCanDm(4) && !mcCanDm(0));

    char c[8];
    mcClip("short", c, 7);            CHECK(!strcmp(c, "short"));
    mcClip("exactly7", c, 7);         CHECK(!strcmp(c, "exac..."));
    mcClip("1234567", c, 7);          CHECK(!strcmp(c, "1234567"));
    mcClip("", c, 7);                 CHECK(!strcmp(c, ""));

    CHECK(mcDegrees(39590923) > 39.5909 && mcDegrees(39590923) < 39.5910);
    CHECK(mcDegrees(-104864102) < -104.8641 && mcDegrees(-104864102) > -104.8642);
    CHECK(mcDegrees(0) == 0.0);

    CHECK(mcStartTime(1715770351u, 0) == 1715770351u);
    CHECK(mcStartTime(1715770351u, 1790000000u) == 1790000001u);
    CHECK(mcStartTime(1800000000u, 1790000000u) == 1800000000u);
    CHECK(mcStartTime(1790000000u, 1790000000u) == 1790000001u);

    // never below the 2025 floor: earlier builds stamped adverts from a 2024 base, and anything newer must beat them
    CHECK(mcClockBase(1715770351u) == MC_CLOCK_FLOOR);
    CHECK(mcClockBase(0) == MC_CLOCK_FLOOR);
    CHECK(mcClockBase(MC_CLOCK_FLOOR) == MC_CLOCK_FLOOR);
    CHECK(mcClockBase(1800000000u) == 1800000000u);
    CHECK(mcStartTime(mcClockBase(1715770351u), 0) == MC_CLOCK_FLOOR);
    CHECK(mcStartTime(mcClockBase(1715770351u), MC_CLOCK_FLOOR + 500) == MC_CLOCK_FLOOR + 501);
    CHECK(MC_CLOCK_FLOOR > 1715770351u + 200u * 86400u);   // above the old base plus 200 days of uptime
}

static void testMcFilterAndNote()
{
    CHECK(mcMatchesFilter(MCF_ALL, 1, false) && mcMatchesFilter(MCF_ALL, 2, true) && mcMatchesFilter(MCF_ALL, 0, false));
    CHECK(mcMatchesFilter(MCF_FAV, 1, true) && !mcMatchesFilter(MCF_FAV, 1, false));
    CHECK(mcMatchesFilter(MCF_CHAT, 1, false) && !mcMatchesFilter(MCF_CHAT, 2, true));
    CHECK(mcMatchesFilter(MCF_RPT, 2, false) && !mcMatchesFilter(MCF_RPT, 1, true) && !mcMatchesFilter(MCF_RPT, 3, false));
    CHECK(mcNextFilter(MCF_ALL) == MCF_FAV && mcNextFilter(MCF_RPT) == MCF_ALL);
    int f = MCF_ALL;
    for (int i = 0; i < MCF_COUNT; i++) f = mcNextFilter(f);
    CHECK(f == MCF_ALL);                                  // cycling visits every filter and wraps
    CHECK(!strcmp(mcFilterName(MCF_ALL), "ALL") && !strcmp(mcFilterName(MCF_FAV), "FAVORITES"));
    CHECK(!strcmp(mcFilterName(99), "ALL"));

    char b[80];
    CHECK(mcMenuNote(0, 0, 0, b, sizeof(b)) == 0 && b[0] == 0);              // nothing known, nothing to say
    CHECK(mcMenuNote(0, 599, 5, b, sizeof(b)) == 0 && b[0] == 0);            // away under ten minutes
    CHECK(mcMenuNote(0, 600, 5, b, sizeof(b)) == 1 && strstr(b, "10m"));
    CHECK(mcMenuNote(0, 3 * 3600, 2, b, sizeof(b)) == 1 && strstr(b, "3h"));
    CHECK(mcMenuNote(0, 2 * 86400, 2, b, sizeof(b)) == 1 && strstr(b, "2d"));
    CHECK(mcMenuNote(0, 7200, 0, b, sizeof(b)) == 0);                        // no known nodes: no one to miss
    CHECK(mcMenuNote(1, 0, 0, b, sizeof(b)) == 2 && !strcmp(b, "1 UNREAD DM - OPEN MC CHAT"));
    CHECK(mcMenuNote(3, 99999, 4, b, sizeof(b)) == 2 && strstr(b, "3 UNREAD DMS"));   // unread beats the away warning
    char tiny[8];
    CHECK(mcMenuNote(12, 0, 1, tiny, sizeof(tiny)) == 2 && strlen(tiny) < sizeof(tiny));
}

int main()
{
    testParse();
    testSplit();
    testAuth();
    testHex();
    testRemap();
    testMcUtil();
    testMcFilterAndNote();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
