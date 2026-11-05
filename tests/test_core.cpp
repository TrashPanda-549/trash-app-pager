// Host-side tests for the pure logic in src/ (no Arduino, no radio). Run with tests/run.sh.
#include <stdio.h>
#include <string>
#include <vector>
#include "../src/wdcore_parse.h"
#include "../src/wigle_auth.h"
#include "../src/hexutil.h"
#include "../src/theme_remap.h"
#include "../src/mc_util.h"
#include "../src/pmkid_util.h"
#include "../src/psram_alloc.h"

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

static void testPmkid()
{
    // 1. Truncated / invalid frames
    PmkApSecurity sec;
    CHECK(!pmkParseBeacon(nullptr, 0, sec));
    uint8_t shortFrame[30] = {0};
    CHECK(!pmkParseBeacon(shortFrame, sizeof(shortFrame), sec));

    // 2. Synthetic WPA2-PSK Beacon: 24-byte MAC header + 12-byte fixed parameters = 36 bytes
    // Followed by Tag 48 (RSN)
    uint8_t beaconWpa2[36 + 2 + 20] = {0};
    uint8_t *ie = beaconWpa2 + 36;
    ie[0] = 0x30; ie[1] = 20; // Tag 48, len 20
    ie[2] = 0x01; ie[3] = 0x00; // version 1
    ie[4] = 0x00; ie[5] = 0x0F; ie[6] = 0xAC; ie[7] = 0x04; // group CCMP
    ie[8] = 0x01; ie[9] = 0x00; // 1 pairwise cipher
    ie[10] = 0x00; ie[11] = 0x0F; ie[12] = 0xAC; ie[13] = 0x04; // CCMP
    ie[14] = 0x01; ie[15] = 0x00; // 1 AKM
    ie[16] = 0x00; ie[17] = 0x0F; ie[18] = 0xAC; ie[19] = 0x02; // PSK
    ie[20] = 0x00; ie[21] = 0x00; // RSN cap

    PmkApSecurity s1;
    CHECK(pmkParseBeacon(beaconWpa2, sizeof(beaconWpa2), s1));
    CHECK(s1.hasRsn && s1.supportsCcmp && s1.supportsPsk && !s1.supportsTkip && !s1.supportsSae);

    uint8_t out[32];
    int n = pmkBuildSecurityIe(s1, 0, out);
    CHECK(n == 22 && out[0] == 0x30 && out[1] == 20 && out[13] == 0x04 && out[19] == 0x02);

    // 3. WPA3 Transition Mode: CCMP + AKM PSK (2) and SAE (8), MFPC=1
    uint8_t beaconWpa3Trans[36 + 2 + 24] = {0};
    ie = beaconWpa3Trans + 36;
    ie[0] = 0x30; ie[1] = 24; // Tag 48, len 24
    ie[2] = 0x01; ie[3] = 0x00; // version 1
    ie[4] = 0x00; ie[5] = 0x0F; ie[6] = 0xAC; ie[7] = 0x04; // group CCMP
    ie[8] = 0x01; ie[9] = 0x00; // 1 pairwise cipher
    ie[10] = 0x00; ie[11] = 0x0F; ie[12] = 0xAC; ie[13] = 0x04; // CCMP
    ie[14] = 0x02; ie[15] = 0x00; // 2 AKMs
    ie[16] = 0x00; ie[17] = 0x0F; ie[18] = 0xAC; ie[19] = 0x02; // PSK
    ie[20] = 0x00; ie[21] = 0x0F; ie[22] = 0xAC; ie[23] = 0x08; // SAE
    ie[24] = 0x80; ie[25] = 0x00; // MFPC=1, MFPR=0

    PmkApSecurity s2;
    CHECK(pmkParseBeacon(beaconWpa3Trans, sizeof(beaconWpa3Trans), s2));
    CHECK(s2.hasRsn && s2.supportsCcmp && s2.supportsPsk && s2.supportsSae && s2.mfpCapable && !s2.mfpRequired);

    n = pmkBuildSecurityIe(s2, 0, out);
    // Even in WPA3 Transition mode, for PMKID we request WPA2-PSK (AKM 2, CCMP, cap MFPR=0)
    CHECK(n == 22 && out[0] == 0x30 && out[13] == 0x04 && out[19] == 0x02 && out[20] == 0x00);

    // 4. Legacy TKIP-only AP
    uint8_t beaconTkip[36 + 2 + 20] = {0};
    ie = beaconTkip + 36;
    ie[0] = 0x30; ie[1] = 20;
    ie[2] = 0x01; ie[3] = 0x00;
    ie[4] = 0x00; ie[5] = 0x0F; ie[6] = 0xAC; ie[7] = 0x02; // group TKIP
    ie[8] = 0x01; ie[9] = 0x00;
    ie[10] = 0x00; ie[11] = 0x0F; ie[12] = 0xAC; ie[13] = 0x02; // pairwise TKIP
    ie[14] = 0x01; ie[15] = 0x00;
    ie[16] = 0x00; ie[17] = 0x0F; ie[18] = 0xAC; ie[19] = 0x02; // AKM PSK
    ie[20] = 0x00; ie[21] = 0x00;

    PmkApSecurity s3;
    CHECK(pmkParseBeacon(beaconTkip, sizeof(beaconTkip), s3));
    CHECK(s3.hasRsn && !s3.supportsCcmp && s3.supportsTkip);
    n = pmkBuildSecurityIe(s3, 0, out);
    CHECK(n == 22 && out[13] == 0x02); // Must choose TKIP (0x02)

    // 5. WPA1 Vendor IE (Tag 221)
    uint8_t beaconWpa1[36 + 2 + 22] = {0};
    ie = beaconWpa1 + 36;
    ie[0] = 0xDD; ie[1] = 22; // Tag 221, len 22
    ie[2] = 0x00; ie[3] = 0x50; ie[4] = 0xF2; ie[5] = 0x01; // OUI MS WPA
    ie[6] = 0x01; ie[7] = 0x00; // version 1
    ie[8] = 0x00; ie[9] = 0x50; ie[10] = 0xF2; ie[11] = 0x02; // multicast TKIP
    ie[12] = 0x01; ie[13] = 0x00; // 1 unicast
    ie[14] = 0x00; ie[15] = 0x50; ie[16] = 0xF2; ie[17] = 0x02; // unicast TKIP
    ie[18] = 0x01; ie[19] = 0x00; // 1 AKM
    ie[20] = 0x00; ie[21] = 0x50; ie[22] = 0xF2; ie[23] = 0x02; // AKM PSK

    PmkApSecurity s4;
    CHECK(pmkParseBeacon(beaconWpa1, sizeof(beaconWpa1), s4));
    CHECK(!s4.hasRsn && s4.hasWpa1 && s4.supportsTkip && s4.supportsPsk);
    n = pmkBuildSecurityIe(s4, 0, out);
    CHECK(n == 24 && out[0] == 0xDD && out[17] == 0x02);

    // Test SAE frame parsing & commit building
    uint8_t saeBody[120];
    int saeLen = pmkBuildSaeCommitBody(saeBody, 19);
    CHECK(saeLen == 104);
    CHECK(saeBody[0] == 0x03 && saeBody[1] == 0x00); // algo = 3 (SAE)
    CHECK(saeBody[2] == 0x01 && saeBody[3] == 0x00); // seq = 1 (Commit)
    CHECK(saeBody[4] == 0x00 && saeBody[5] == 0x00); // status = 0
    CHECK(saeBody[6] == 19 && saeBody[7] == 0);      // group = 19 (P-256)

    // Assemble mock 802.11 auth frame
    uint8_t mockAuth[24 + 104];
    memset(mockAuth, 0, sizeof(mockAuth));
    mockAuth[0] = 0xB0; mockAuth[1] = 0x00; // type=mgmt(0), subtype=auth(11)
    memcpy(mockAuth + 24, saeBody, saeLen);
    uint16_t tSeq = 0, st = 0;
    CHECK(pmkIsSaeAuth(mockAuth, sizeof(mockAuth), tSeq, st));
    CHECK(tSeq == 1 && st == 0);

    // Open System Auth (algo 0) should return false for SAE
    mockAuth[24] = 0x00;
    CHECK(!pmkIsSaeAuth(mockAuth, sizeof(mockAuth), tSeq, st));
}

static void testPsramAlloc()
{
    psram_unordered_map<uint64_t, int8_t> map;
    for (uint64_t i = 1; i <= 1000; i++) {
        map[i] = (int8_t)(-(i % 90));
    }
    CHECK(map.size() == 1000);
    CHECK(map[42] == (int8_t)(-(42 % 90)));
    map.erase(42);
    CHECK(map.size() == 999);
    CHECK(map.find(42) == map.end());

    psram_vector<uint32_t> vec;
    for (uint32_t i = 0; i < 500; i++) vec.push_back(i * 2);
    CHECK(vec.size() == 500);
    CHECK(vec[250] == 500);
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
    testPmkid();
    testPsramAlloc();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
