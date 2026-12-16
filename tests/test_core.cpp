// Host-side tests for the pure logic in src/ (no Arduino, no radio). Run with tests/run.sh.
#include <stdio.h>
#include <ctype.h>
#include <string>
#include <vector>
#include "../src/wdcore_parse.h"
#include "../src/wigle_auth.h"
#include "../src/hexutil.h"
#include "../src/theme_remap.h"
#include "../src/mc_util.h"
#include "../src/pmkid_util.h"
#include "../src/psram_alloc.h"
#include "../src/deauth_parse.h"
#include "../src/probe_parse.h"
#include "../src/frame_build.h"
#include "../src/pcap.h"
#include "../src/wpa_crack.h"
#include "../src/eapol_parse.h"
#include "../src/sta_parse.h"
#include "../src/karma_parse.h"
#include "../src/rsn_parse.h"
#include "../src/detect_signatures.h"   // .cpp is compiled alongside by run.sh
#include "../src/survsig.h"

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

/*
 *                          ▄▄▄      ▄▄▄▀▀█▄                   
 *            ▄▄▄▄    ▄▀▀▄ █▀ ██▄▄█▀▀     █▀                   
 *      ▄▄█▀▀▀    ▀▀▄▄█  ██   ▀▀  ▄▄▄  ▄██▄█▀▀▄                
 *   ▄█▀  ▄▄▄█▀▀▀█▄  ██       ▄▄█▀██  ▄██▀    █                
 *  █▀ ▄▄██▄█▀▀▀▀▀          ▀█▄  ▄█  ██▀ ▄██  ▀▀█▄             
 * █   ▀▀   ▄▄▄▄▄▀▀▀▀▀▀▀▀▀▄▄▄  ▀▄█  ██  ▄█▀     █   ▄▄▀▀▀▀▀▀█▄ 
 *  ▀█▄▄██▀▀▀█               █  ▀  ▄█  ██▀ ▄█  █   █▀▄▄█▀▀█▄ ▀█
 *     ▄▀  ▄█▀              ▄█     █  █▀  ▄▀█  █  █ █▀    ▄▀  █
 *     █  ██            ▄▄▀▀  ▄▄  ██    ▄█  ▀▄ █  ▀▄ ▀█  ▄▀  █ 
 *     ▀█  ▀█▄▄▄▄▄▄▄▄▀▀▀   ▄▄▀▀█  ██    ▀▀▄▄ █▄▀█   ▀▀▀▄█  ▄█▀ 
 *       ▀▄▄         ▄▄▄▀▀▀    █  █▀  ██▄  ▀▀▄█ █  ▄▄█▀  ▄█▀   
 *          ▀▀▀▀▀▀▀▀▀          █  ▀  ▀█ █▄██▄▄▄▄█▀▀▀ ▄▄█▀      
 *                       ▄▄▄▄▄▄██▄▄▄  █▄▄█▀▀▀▀   ▄▄█▀▀         
 *                      █▄▄█▀▀▀▀▀███▄▄▄▄▄▄▄██▀▀▀▀
 */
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

static void testDeauth()
{
    uint8_t dst[6]   = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t src[6]   = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    uint8_t bssid[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    uint8_t f[26]    = {0};
    memcpy(f + 4,  dst,   6);
    memcpy(f + 10, src,   6);
    memcpy(f + 16, bssid, 6);
    f[24] = 0x07; f[25] = 0x00;   // reason 7

    DeauthFrame out;

    // deauth (management subtype 12)
    f[0] = 0xC0;
    CHECK(deauthParse(f, sizeof(f), out));
    CHECK(out.isDeauth);
    CHECK(memcmp(out.dst, dst, 6) == 0);
    CHECK(memcmp(out.src, src, 6) == 0);
    CHECK(memcmp(out.bssid, bssid, 6) == 0);
    CHECK(out.reason == 7);

    // disassoc (management subtype 10)
    f[0] = 0xA0;
    CHECK(deauthParse(f, sizeof(f), out));
    CHECK(!out.isDeauth);
    CHECK(out.reason == 7);

    // reason code is little-endian across both bytes
    f[24] = 0x01; f[25] = 0x02;
    CHECK(deauthParse(f, sizeof(f), out) && out.reason == 0x0201);

    // other frame types are not a deauth/disassoc
    f[0] = 0x80; CHECK(!deauthParse(f, sizeof(f), out));   // beacon (subtype 8)
    f[0] = 0x50; CHECK(!deauthParse(f, sizeof(f), out));   // probe response (subtype 5)
    f[0] = 0xB0; CHECK(!deauthParse(f, sizeof(f), out));   // auth (subtype 11)
    f[0] = 0x08; CHECK(!deauthParse(f, sizeof(f), out));   // data frame (type 2)

    // a frame too short to hold a reason code still parses; reason reads 0
    f[0] = 0xC0;
    CHECK(deauthParse(f, 24, out) && out.isDeauth && out.reason == 0);

    // anything shorter than a management header is rejected
    CHECK(!deauthParse(f, 23, out));
    CHECK(!deauthParse(f, 0, out));
}

static void testProbe()
{
    uint8_t mac[6] = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02};
    uint8_t f[64]  = {0};
    f[0] = 0x40;                    // management (type 0), probe request (subtype 4)
    memcpy(f + 10, mac, 6);         // addr2 = client

    ProbeReq out;

    // directed probe naming "MyNet"
    f[24] = 0x00;                   // SSID element tag
    f[25] = 5;                      // length
    memcpy(f + 26, "MyNet", 5);
    CHECK(probeParse(f, 31, out));
    CHECK(memcmp(out.mac, mac, 6) == 0);
    CHECK(out.hasSsid && strcmp(out.ssid, "MyNet") == 0);

    // broadcast probe: SSID element present but empty
    f[25] = 0;
    CHECK(probeParse(f, 26, out));
    CHECK(!out.hasSsid && out.ssid[0] == 0 && memcmp(out.mac, mac, 6) == 0);

    // a full-length 32-byte SSID fits exactly
    f[25] = 32;
    memset(f + 26, 'A', 32);
    CHECK(probeParse(f, 26 + 32, out));
    CHECK(out.hasSsid && strlen(out.ssid) == 32);

    // an SSID length that overruns the frame is ignored, but the client MAC still reports
    f[25] = 32;
    CHECK(probeParse(f, 40, out));          // claims 32 bytes, only 14 present
    CHECK(!out.hasSsid && memcmp(out.mac, mac, 6) == 0);

    // a length above the 32-byte maximum is treated as no SSID
    f[25] = 50;
    CHECK(probeParse(f, 64, out) && !out.hasSsid);

    // other frame types are not probe requests
    f[0] = 0x80; CHECK(!probeParse(f, 64, out));   // beacon (subtype 8)
    f[0] = 0xC0; CHECK(!probeParse(f, 64, out));   // deauth (subtype 12)
    f[0] = 0x08; CHECK(!probeParse(f, 64, out));   // data frame (type 2)

    // a header with no tagged parameters still parses as a (broadcast) probe
    f[0] = 0x40;
    CHECK(probeParse(f, 24, out) && !out.hasSsid && memcmp(out.mac, mac, 6) == 0);

    // runt shorter than a management header is rejected
    CHECK(!probeParse(f, 23, out));
}

static void testFrames()
{
    uint8_t ap[6]    = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint8_t bssid[6] = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
    uint8_t f[FB_BEACON_MAX];

    // deauth frame layout
    size_t dn = buildDeauth(f, ap, bcast, 7);
    CHECK(dn == 26 && dn == FB_DEAUTH_LEN);
    CHECK(f[0] == 0xC0 && f[1] == 0x00);
    CHECK(memcmp(f + 4, bcast, 6) == 0);     // addr1 receiver
    CHECK(memcmp(f + 10, ap, 6) == 0);       // addr2 transmitter
    CHECK(memcmp(f + 16, ap, 6) == 0);       // addr3 BSSID
    CHECK(f[24] == 7 && f[25] == 0);
    buildDeauth(f, ap, bcast, 0x0201);
    CHECK(f[24] == 0x01 && f[25] == 0x02);   // reason code little-endian

    // beacon frame layout
    size_t bn = buildBeacon(f, "Test", bssid, 6);
    CHECK(f[0] == 0x80 && f[1] == 0x00);
    CHECK(memcmp(f + 4, bcast, 6) == 0);     // addr1 broadcast
    CHECK(memcmp(f + 10, bssid, 6) == 0);
    CHECK(memcmp(f + 16, bssid, 6) == 0);
    CHECK(f[36] == 0x00 && f[37] == 4);      // SSID element: tag 0, length 4
    CHECK(memcmp(f + 38, "Test", 4) == 0);
    CHECK(f[42] == 0x01 && f[43] == 8);      // supported-rates element: 8 rates
    CHECK(f[52] == 0x03 && f[53] == 0x01 && f[54] == 6);   // DS param: channel 6
    CHECK(bn == 55 && bn <= FB_BEACON_MAX);

    // an empty SSID (broadcast beacon) shrinks the frame
    size_t en = buildBeacon(f, "", bssid, 11);
    CHECK(f[36] == 0x00 && f[37] == 0);
    CHECK(f[38] == 0x01 && f[39] == 8);      // rates follow immediately
    CHECK(f[48] == 0x03 && f[49] == 0x01 && f[50] == 11);
    CHECK(en == 51);

    // an over-long SSID is capped at 32 bytes
    char big[64];
    memset(big, 'A', sizeof(big));
    big[63] = 0;
    size_t gn = buildBeacon(f, big, bssid, 1);
    CHECK(f[37] == 32);
    CHECK(gn == (size_t)(36 + 2 + 32 + 10 + 3));
}

static void testPcap()
{
    uint8_t g[PCAP_GLOBAL_LEN];
    pcapGlobalHeader(g, 2048, PCAP_DLT_IEEE802_11);
    // magic 0xA1B2C3D4 little-endian
    CHECK(g[0] == 0xD4 && g[1] == 0xC3 && g[2] == 0xB2 && g[3] == 0xA1);
    CHECK(g[4] == 2 && g[5] == 0);          // version major 2
    CHECK(g[6] == 4 && g[7] == 0);          // version minor 4
    CHECK(g[16] == 0x00 && g[17] == 0x08);  // snaplen 2048 = 0x0800, little-endian
    CHECK(g[20] == 105 && g[21] == 0);      // link type DLT_IEEE802_11

    uint8_t r[PCAP_RECORD_LEN];
    pcapRecordHeader(r, 0x11223344, 0x00000100, 60, 200);
    CHECK(r[0] == 0x44 && r[1] == 0x33 && r[2] == 0x22 && r[3] == 0x11);   // ts_sec LE
    CHECK(r[4] == 0x00 && r[5] == 0x01 && r[6] == 0x00 && r[7] == 0x00);   // ts_usec LE
    CHECK(r[8] == 60 && r[9] == 0);         // incl_len
    CHECK(r[12] == 200 && r[13] == 0);      // orig_len
}

static int hexNib(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return 0;
}
static bool hexEq(const uint8_t *d, size_t n, const char *h)
{
    for (size_t i = 0; i < n; i++)
        if ((uint8_t)((hexNib(h[i*2]) << 4) | hexNib(h[i*2+1])) != d[i]) return false;
    return true;
}

static void testWpa()
{
    // primitives against published vectors (FIPS 180-1, RFC 2202, RFC 6070)
    uint8_t d[20];
    wcSha1((const uint8_t *)"abc", 3, d);
    CHECK(hexEq(d, 20, "a9993e364706816aba3e25717850c26c9cd0d89d"));
    wcHmacSha1((const uint8_t *)"Jefe", 4, (const uint8_t *)"what do ya want for nothing?", 28, d);
    CHECK(hexEq(d, 20, "effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"));

    uint8_t dk[20];
    wcPbkdf2Sha1((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 1, dk, 20);
    CHECK(hexEq(dk, 20, "0c60c80f961f0e71f3a9b524af6012062fe037a6"));
    wcPbkdf2Sha1((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 2, dk, 20);
    CHECK(hexEq(dk, 20, "ea6c014dc72d6f8ccd1ed92ace1d41f0d8de8957"));
    wcPbkdf2Sha1((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 4096, dk, 20);
    CHECK(hexEq(dk, 20, "4b007901b765489abead49d926f721d065a429c1"));

    // craft an EAPOL-Key message 2 inside an 802.11 data frame and parse it
    uint8_t aa[6] = {0x00,0x11,0x22,0x33,0x44,0x55}, sa[6] = {0x66,0x77,0x88,0x99,0xAA,0xBB};
    uint8_t snonce[32], anonce[32];
    for (int i = 0; i < 32; i++) { snonce[i] = (uint8_t)(0x02 + i); anonce[i] = (uint8_t)(0xA0 + i); }

    uint8_t f[131];
    memset(f, 0, sizeof(f));
    f[0] = 0x08; f[1] = 0x01;                         // data frame, toDS
    memcpy(f + 4, aa, 6); memcpy(f + 10, sa, 6); memcpy(f + 16, aa, 6);
    const uint8_t llc[8] = {0xAA,0xAA,0x03,0x00,0x00,0x00,0x88,0x8E};
    memcpy(f + 24, llc, 8);
    size_t e = 32;
    f[e+1] = 3; f[e+3] = 95;                          // EAPOL type=key, body length 95
    f[e+4] = 2;                                       // RSN key descriptor
    f[e+5] = 0x01; f[e+6] = 0x0A;                     // Key Info: MIC + pairwise + version 2
    f[e+8] = 0x10;                                    // key length 16
    memcpy(f + e + 17, snonce, 32);                   // SNonce

    EapolKey k = eapolParse(f, sizeof(f));
    CHECK(k.valid && k.version == 2 && k.mic && k.pairwise && !k.ack);
    CHECK(memcmp(k.nonce, snonce, 32) == 0);
    CHECK(k.eapolOffset == 32 && k.eapolLen == 99 && k.micFieldOffset == 113);
    CHECK(memcmp(k.a1, aa, 6) == 0 && memcmp(k.a2, sa, 6) == 0);

    // MIC check with a chosen KCK over the (MIC-zeroed) frame
    uint8_t kck[16]; for (int i = 0; i < 16; i++) kck[i] = (uint8_t)(i + 1);
    uint8_t mic[20]; wcHmacSha1(kck, 16, f + e, 99, mic);
    CHECK(wcWpaMicOk(kck, f + e, 99, mic));
    uint8_t badkck[16]; memset(badkck, 0xEE, 16);
    CHECK(!wcWpaMicOk(badkck, f + e, 99, mic));

    // full chain: derive the real KCK from a passphrase, then the handshake test must accept only it
    const char *ssid = "testnet", *pass = "password123";
    uint8_t pmk[32]; wcWpaPmk(pass, ssid, pmk);
    uint8_t rkck[16]; wcWpaKck(pmk, aa, sa, anonce, snonce, rkck);
    uint8_t m2[99]; memcpy(m2, f + e, 99);
    uint8_t rmic[20]; wcHmacSha1(rkck, 16, m2, 99, rmic);
    CHECK(wcWpaTest(pass, ssid, aa, sa, anonce, snonce, m2, 99, rmic));
    CHECK(!wcWpaTest("wrongpass", ssid, aa, sa, anonce, snonce, m2, 99, rmic));
}

static void testStaKarma()
{
    uint8_t bssid[6]  = {0xAA,0xBB,0xCC,0xDD,0xEE,0xFF};
    uint8_t client[6] = {0x12,0x22,0x33,0x44,0x55,0x66};   // unicast (low bit of first octet clear)
    uint8_t f[64];

    // data frame, client -> AP (toDS): addr1 = BSSID, addr2 = client
    memset(f, 0, sizeof(f));
    f[0] = 0x08; f[1] = 0x01;
    memcpy(f + 4, bssid, 6); memcpy(f + 10, client, 6);
    StaInfo s = staParse(f, 30);
    CHECK(s.valid && memcmp(s.bssid, bssid, 6) == 0 && memcmp(s.client, client, 6) == 0);

    // AP -> client (fromDS): addr1 = client, addr2 = BSSID
    f[1] = 0x02;
    memcpy(f + 4, client, 6); memcpy(f + 10, bssid, 6);
    s = staParse(f, 30);
    CHECK(s.valid && memcmp(s.bssid, bssid, 6) == 0 && memcmp(s.client, client, 6) == 0);

    // ad-hoc (0/0) and WDS (1/1) are skipped
    f[1] = 0x00; CHECK(!staParse(f, 30).valid);
    f[1] = 0x03; CHECK(!staParse(f, 30).valid);

    // a multicast client address is not a station
    f[1] = 0x01; memcpy(f + 4, bssid, 6);
    uint8_t mc[6] = {0x01,0x00,0x5E,0x00,0x00,0x01}; memcpy(f + 10, mc, 6);
    CHECK(!staParse(f, 30).valid);

    // a management frame is not a data frame
    f[0] = 0x80; CHECK(!staParse(f, 30).valid);
    f[0] = 0x08; CHECK(!staParse(f, 20).valid);   // too short

    // probe response carrying an SSID
    memset(f, 0, sizeof(f));
    f[0] = 0x50;                                   // management, subtype 5
    memcpy(f + 16, bssid, 6);
    f[36] = 0x00; f[37] = 4; memcpy(f + 38, "Test", 4);
    ProbeResp r = probeRespParse(f, 42);
    CHECK(r.valid && memcmp(r.bssid, bssid, 6) == 0 && strcmp(r.ssid, "Test") == 0);

    // wildcard (empty) SSID still parses
    f[37] = 0;
    r = probeRespParse(f, 38);
    CHECK(r.valid && r.ssid[0] == 0);

    // a beacon (subtype 8) is not a probe response
    f[0] = 0x80; CHECK(!probeRespParse(f, 42).valid);
}

static void testPmf()
{
    uint8_t bssid[6] = {0xAA,0xBB,0xCC,0xDD,0xEE,0xFF};
    // beacon with SSID "Net" then an RSN IE; RSN Capabilities in the last 2 data bytes
    uint8_t rsn[20] = {0x01,0x00, 0x00,0x0F,0xAC,0x04, 0x01,0x00, 0x00,0x0F,0xAC,0x04,
                       0x01,0x00, 0x00,0x0F,0xAC,0x02, 0x00,0x00};
    uint8_t f[80];

    auto build = [&](uint16_t caps, bool withRsn) {
        memset(f, 0, sizeof(f));
        f[0] = 0x80;                          // beacon
        memcpy(f + 16, bssid, 6);
        f[36] = 0x00; f[37] = 3; memcpy(f + 38, "Net", 3);
        if (withRsn) {
            rsn[18] = (uint8_t)(caps & 0xFF); rsn[19] = (uint8_t)(caps >> 8);
            f[41] = 0x30; f[42] = 20; memcpy(f + 43, rsn, 20);
        }
    };

    build(0x00C0, true);   // MFPR + MFPC
    PmfInfo o = pmfParse(f, 63);
    CHECK(o.valid && o.hasRsn && o.mfpc && o.mfpr);
    CHECK(strcmp(o.ssid, "Net") == 0 && memcmp(o.bssid, bssid, 6) == 0);

    build(0x0080, true);   // capable only
    o = pmfParse(f, 63);
    CHECK(o.hasRsn && o.mfpc && !o.mfpr);

    build(0x0000, true);   // RSN but no PMF
    o = pmfParse(f, 63);
    CHECK(o.hasRsn && !o.mfpc && !o.mfpr);

    build(0, false);       // open: SSID only, no RSN
    o = pmfParse(f, 41);
    CHECK(o.valid && !o.hasRsn && strcmp(o.ssid, "Net") == 0);

    f[0] = 0x08;           // a data frame is not a beacon
    CHECK(!pmfParse(f, 63).valid);
}

// Cops and Robbers signatures (src/detect_signatures.*, copied from the cops-and-robbers repo).
// The k-th SIG_OUIS entry carrying a use bit, as "AA:BB:CC:01:02:03"; nullptr past the end.
static const char *sigOuiMac(unsigned use, size_t k, char *buf, size_t n)
{
    for (size_t i = 0; i < SIG_OUI_COUNT; i++) {
        if (!(SIG_OUIS[i].use & use)) continue;
        if (k-- == 0) {
            snprintf(buf, n, "%02X:%02X:%02X:01:02:03", SIG_OUIS[i].b[0], SIG_OUIS[i].b[1], SIG_OUIS[i].b[2]);
            return buf;
        }
    }
    return nullptr;
}

// The k-th SKIMMER_NAME_SIGS name carrying a use bit; nullptr past the end.
static const char *sigName(unsigned use, size_t k)
{
    for (size_t i = 0; i < SKIMMER_NAME_SIG_COUNT; i++)
        if ((SKIMMER_NAME_SIGS[i].use & use) && k-- == 0) return SKIMMER_NAME_SIGS[i].name;
    return nullptr;
}

static void testFlock()
{
    // OUI table: case-insensitive, needs the full "AA:BB:CC"
    CHECK(sigOuiCount(SIG_FLOCK_COPS) == FLOCK_OUI_COUNT);
    for (size_t i = 0; i < FLOCK_OUI_COUNT; i++) {
        char mac[32] = "";
        CHECK(sigOuiMac(SIG_FLOCK_COPS, i, mac, sizeof(mac)) != nullptr);
        CHECK(flockOuiMatch(mac));
        for (char *p = mac; *p; p++) *p = (char)tolower((unsigned char)*p);
        CHECK(flockOuiMatch(mac));
    }
    CHECK(!flockOuiMatch("AA:BB:CC:00:00:00"));
    CHECK(!flockOuiMatch("B4:1E:5"));
    CHECK(!flockOuiMatch(nullptr));

    // SSID rules
    CHECK(isFlockSSID("Flock") && isFlockSSID("Flock-A1B2C3") && isFlockSSID("FLOCK-A1B2C3") && isFlockSSID("flocknet"));
    CHECK(!isFlockSSID("Flock-A1B2C") && !isFlockSSID("flock") && !isFlockSSID("") && !isFlockSSID(nullptr));

    // BLE names
    CHECK(flockBleNameMatch("Penguin-0042") && flockBleNameMatch("FS Ext Battery") && flockBleNameMatch("FlockCam1"));
    CHECK(!flockBleNameMatch("Penguin") && !flockBleNameMatch("pigvision") && !flockBleNameMatch(nullptr));

    // Scores and confidence: single signals are logged as "low", OUI+SSID is "high"
    CHECK(flockWifiScore("B4:1E:52:00:00:01", "home") == FLOCK_SCORE_OUI);
    CHECK(flockWifiScore("AA:BB:CC:00:00:01", "Flock") == FLOCK_SCORE_SSID);
    CHECK(flockWifiScore("B4:1E:52:00:00:01", "Flock") == FLOCK_SCORE_OUI + FLOCK_SCORE_SSID);
    CHECK(flockWifiScore("AA:BB:CC:00:00:01", "home") == 0);
    CHECK(flockBleScore("Penguin-1") == FLOCK_SCORE_BLE_NAME && flockBleScore("Phone") == 0);
    CHECK(!strcmp(detectConfidence(0), ""));
    CHECK(!strcmp(detectConfidence(FLOCK_SCORE_OUI), "low"));
    CHECK(!strcmp(detectConfidence(FLOCK_SCORE_SSID), "low"));
    CHECK(!strcmp(detectConfidence(FLOCK_SCORE_BLE_NAME), "low"));
    CHECK(!strcmp(detectConfidence(DETECT_SCORE_THRESHOLD), "high"));
    CHECK(!strcmp(detectConfidence(FLOCK_SCORE_OUI + FLOCK_SCORE_SSID), "high"));

    // CSV: header, a row with a fix, a row without one, quoting, and buffer limits
    char b[256];
    CHECK(detectCsvHeader(b, sizeof(b)) == strlen(b));
    CHECK(!strcmp(b, "timestamp,mac,name,rssi,radio,score,confidence,lat,lon,type,source\n"));
    detectCsvRow(b, sizeof(b), "2026-12-16 01:02:03", "B4:1E:52:00:00:01", "Flock-A1B2C3", -67, "wifi", 90,
                 "45.123456", "-122.654321", "FLOCK", "flock");
    CHECK(!strcmp(b, "2026-12-16 01:02:03,B4:1E:52:00:00:01,Flock-A1B2C3,-67,wifi,90,high,45.123456,-122.654321,FLOCK,flock\n"));
    detectCsvRow(b, sizeof(b), "", "11:22:33:44:55:66", "Penguin-7", -80, "ble", 40, "", "", "FLOCK", "flock");
    CHECK(!strcmp(b, ",11:22:33:44:55:66,Penguin-7,-80,ble,40,low,,,FLOCK,flock\n"));
    detectCsvRow(b, sizeof(b), "t", "m", "a,\"b\"", 1, "wifi", 50, nullptr, nullptr, "FLOCK", "flock");
    CHECK(!strcmp(b, "t,m,\"a,\"\"b\"\"\",1,wifi,50,low,,,FLOCK,flock\n"));
    char small[10];
    CHECK(detectCsvRow(small, sizeof(small), "t", "m", "n", 1, "wifi", 90, "", "", "FLOCK", "flock") == 0 && small[0] == 0);
    CHECK(detectCsvHeader(nullptr, 10) == 0);

    // Flock OUI added in the second pass
    CHECK(FLOCK_OUI_COUNT == 18 && flockOuiMatch("E4:AA:EA:10:20:30") && flockOuiMatch("e4:aa:ea:10:20:30"));

    // Skimmers: name substrings (case-sensitive), MAC prefixes (case-insensitive), scores
    CHECK(sigNameCount(SIG_SKIM_COPS) == SKIMMER_NAME_COUNT);
    for (size_t i = 0; i < SKIMMER_NAME_COUNT; i++) {
        char nm[48];
        const char *sn = sigName(SIG_SKIM_COPS, i);
        CHECK(sn != nullptr);
        if (!sn) continue;
        snprintf(nm, sizeof(nm), "x%sy", sn);
        CHECK(skimmerNameMatch(sn) && skimmerNameMatch(nm));
        CHECK(skimmerBleScore("AA:BB:CC:00:00:00", sn) == SKIMMER_SCORE_NAME);
    }
    CHECK(!skimmerNameMatch("hc-05") && !skimmerNameMatch("HC-04") && !skimmerNameMatch("RNBT") &&
          !skimmerNameMatch("HM-1") && !skimmerNameMatch("JDY") && !skimmerNameMatch("") && !skimmerNameMatch(nullptr));
    CHECK(sigOuiCount(SIG_SKIMMER_MAC) == SKIMMER_MAC_PREFIX_COUNT);
    for (size_t i = 0; i < SKIMMER_MAC_PREFIX_COUNT; i++) {
        char mac[32] = "";
        CHECK(sigOuiMac(SIG_SKIMMER_MAC, i, mac, sizeof(mac)) != nullptr);
        CHECK(skimmerMacMatch(mac) && skimmerBleScore(mac, "Phone") == SKIMMER_SCORE_MAC);
        for (char *p = mac; *p; p++) *p = (char)tolower((unsigned char)*p);
        CHECK(skimmerMacMatch(mac));
    }
    CHECK(!skimmerMacMatch("00:06:67:01:02:03") && !skimmerMacMatch("98:D3:3") && !skimmerMacMatch(nullptr));
    CHECK(skimmerBleScore("00:06:66:01:02:03", "HC-05") == 90 && skimmerBleScore("AA:BB:CC:00:00:00", "Phone") == 0);
    CHECK(!strcmp(detectConfidence(skimmerBleScore("AA:BB:CC:00:00:00", "HC-05")), "low"));
    CHECK(!strcmp(detectConfidence(skimmerBleScore("98:D3:31:01:02:03", "")), "low"));
    CHECK(!strcmp(detectConfidence(skimmerBleScore("98:D3:31:01:02:03", "JDY-31")), "high"));
    detectCsvRow(b, sizeof(b), "t", "00:06:66:01:02:03", "HC-05", -70, "ble", 90, "", "", "SKIMMER", "skimmer");
    CHECK(!strcmp(b, "t,00:06:66:01:02:03,HC-05,-70,ble,90,high,,,SKIMMER,skimmer\n"));
}


static void testSurv()
{
    const uint8_t axon[6]   = {0x00,0x25,0xDF,0x12,0x34,0x56};
    const uint8_t cradle[6] = {0x00,0x30,0x44,0x01,0x02,0x03};
    const uint8_t cradle2[6]= {0x00,0xE0,0x1C,0x01,0x02,0x03};
    const uint8_t flock[6]  = {0xB4,0x1E,0x52,0x01,0x02,0x03};
    const uint8_t chip[6]   = {0x3C,0x71,0xBF,0x01,0x02,0x03};   // on the shared field-research list
    const uint8_t other[6]  = {0x12,0x34,0x56,0x78,0x9A,0xBC};
    SurvHit h;

    // --- BLE ---
    h = survClassifyBle(axon, "", 0);
    CHECK(h.cat == SV_AXON && h.conf == SC_HIGH);
    h = survClassifyBle(flock, "", 0);
    CHECK(h.cat == SV_FLOCK && h.conf == SC_HIGH);
    h = survClassifyBle(other, "Penguin-0123456789", 0);
    CHECK(h.cat == SV_FLOCK && h.conf == SC_HIGH);
    h = survClassifyBle(other, "penguin-0123456789", 0);          // case-insensitive
    CHECK(h.cat == SV_FLOCK && h.conf == SC_HIGH);
    h = survClassifyBle(other, "FS Ext Battery", 0);
    CHECK(h.cat == SV_FLOCK && h.conf == SC_HIGH);
    h = survClassifyBle(other, "", SURV_BLE_COMPANY_FLOCK);
    CHECK(h.cat == SV_FLOCK && h.conf == SC_MED);
    h = survClassifyBle(other, "0123456789", 0);                  // bare serial: weak by itself
    CHECK(h.cat == SV_FLOCK && h.conf == SC_LOW);
    CHECK(survClassifyBle(other, "Penguin-012345678", 0).cat == SV_NONE);    // nine digits
    CHECK(survClassifyBle(other, "Penguin-01234567890", 0).cat == SV_NONE);  // eleven digits
    CHECK(survClassifyBle(other, "012345678", 0).cat == SV_NONE);
    CHECK(survClassifyBle(other, "01234567890", 0).cat == SV_NONE);

    // skimmer module names are a low-confidence hint, matched whole
    h = survClassifyBle(other, "HC-08", 0);
    CHECK(h.cat == SV_SKIMMER && h.conf == SC_LOW);
    CHECK(survClassifyBle(other, "hc-05", 0).cat == SV_SKIMMER);
    CHECK(survClassifyBle(other, "HMSoft", 0).cat == SV_SKIMMER);
    CHECK(survClassifyBle(other, "MLT-BT05", 0).cat == SV_SKIMMER);
    CHECK(survClassifyBle(other, "JDY-08", 0).cat == SV_SKIMMER);
    CHECK(survClassifyBle(other, "HC-0", 0).cat == SV_NONE);
    CHECK(survClassifyBle(other, "ARCHC-08", 0).cat == SV_NONE);
    CHECK(survClassifyBle(other, "BT05 Speaker", 0).cat == SV_NONE);

    // ordinary devices do not match; an Apple company ID is not Flock's
    CHECK(survClassifyBle(other, "", 0).cat == SV_NONE);
    CHECK(survClassifyBle(other, "Bose QC45", 0x004C).cat == SV_NONE);
    CHECK(survClassifyBle(other, "Maxon", 0).cat == SV_NONE);
    // the Axon prefix wins over a skimmer-style name on the same device
    CHECK(survClassifyBle(axon, "HC-05", 0).cat == SV_AXON);

    // --- Wi-Fi ---
    h = survClassifyWifi(cradle, "IBR900-a1b", SURV_SUB_BEACON);
    CHECK(h.cat == SV_CRADLE && h.conf == SC_HIGH);
    h = survClassifyWifi(cradle2, "", SURV_SUB_PROBE_RESP);       // hidden SSID still matches by prefix
    CHECK(h.cat == SV_CRADLE && h.conf == SC_HIGH);
    CHECK(survClassifyWifi(cradle, "", SURV_SUB_PROBE_REQ).cat == SV_NONE);   // a client, not the router
    h = survClassifyWifi(other, "IBR900-a1b", SURV_SUB_BEACON);   // default-style SSID on another prefix
    CHECK(h.cat == SV_CRADLE && h.conf == SC_MED);
    CHECK(survClassifyWifi(other, "R1900-3FE", SURV_SUB_BEACON).cat == SV_CRADLE);
    CHECK(survClassifyWifi(other, "IBR600C-0af", SURV_SUB_BEACON).cat == SV_CRADLE);
    CHECK(survClassifyWifi(other, "IBR900-a1bc", SURV_SUB_BEACON).cat == SV_NONE);   // four hex
    CHECK(survClassifyWifi(other, "IBR900-xyz", SURV_SUB_BEACON).cat == SV_NONE);    // not hex
    CHECK(survClassifyWifi(other, "IBR90-a1b", SURV_SUB_BEACON).cat == SV_NONE);     // too few digits
    CHECK(survClassifyWifi(other, "Room2-abc", SURV_SUB_BEACON).cat == SV_NONE);
    CHECK(survClassifyWifi(other, "E-abc", SURV_SUB_BEACON).cat == SV_NONE);

    h = survClassifyWifi(axon, "", SURV_SUB_PROBE_REQ);
    CHECK(h.cat == SV_AXON && h.conf == SC_HIGH);
    h = survClassifyWifi(flock, "", SURV_SUB_PROBE_REQ);
    CHECK(h.cat == SV_FLOCK && h.conf == SC_HIGH);
    h = survClassifyWifi(other, "Flock-A1B2C3", SURV_SUB_BEACON);
    CHECK(h.cat == SV_FLOCK && h.conf == SC_HIGH);
    h = survClassifyWifi(other, "Flockhart Guest", SURV_SUB_BEACON);   // only starts with the word
    CHECK(h.cat == SV_FLOCK && h.conf == SC_MED);
    CHECK(survClassifyWifi(other, "The Flock", SURV_SUB_BEACON).cat == SV_NONE);
    // an SSID a client is asking for says nothing about the client
    CHECK(survClassifyWifi(other, "Flock-A1B2C3", SURV_SUB_PROBE_REQ).cat == SV_NONE);

    // shared chip prefix: only a wildcard probe counts, and only weakly
    h = survClassifyWifi(chip, "", SURV_SUB_PROBE_REQ);
    CHECK(h.cat == SV_FLOCK && h.conf == SC_LOW);
    CHECK(survClassifyWifi(chip, "HomeNet", SURV_SUB_PROBE_REQ).cat == SV_NONE);
    CHECK(survClassifyWifi(chip, "ESP_0A1B2C", SURV_SUB_BEACON).cat == SV_NONE);
    CHECK(survClassifyWifi(chip, "", SURV_SUB_BEACON).cat == SV_NONE);
    CHECK(survClassifyWifi(other, "", SURV_SUB_PROBE_REQ).cat == SV_NONE);
    CHECK(survClassifyWifi(other, "HomeNet", SURV_SUB_BEACON).cat == SV_NONE);

    // steady prober: enough probes, over long enough, close enough together
    CHECK(!survSteadyProber(9, 60000));
    CHECK(!survSteadyProber(10, 19999));
    CHECK(survSteadyProber(10, 20000));
    CHECK(survSteadyProber(10, 50000));
    CHECK(!survSteadyProber(10, 60000));     // one every 6 s is a device that woke up now and then
    CHECK(survSteadyProber(100, 60000));
    CHECK(!survSteadyProber(0, 0));

    // --- frame parser ---
    uint8_t f[80];
    SurvFrame fr;
    memset(f, 0, sizeof(f));
    f[0] = 0x80;                                   // beacon
    memcpy(f + 10, cradle, 6);
    f[36] = 0; f[37] = 10; memcpy(f + 38, "IBR900-a1b", 10);
    CHECK(survMgmtParse(f, 48, fr));
    CHECK(fr.subtype == SURV_SUB_BEACON && memcmp(fr.mac, cradle, 6) == 0 && !strcmp(fr.ssid, "IBR900-a1b"));
    CHECK(survClassifyWifi(fr.mac, fr.ssid, fr.subtype).cat == SV_CRADLE);

    f[0] = 0x50;                                   // probe response, same layout
    CHECK(survMgmtParse(f, 48, fr) && fr.subtype == SURV_SUB_PROBE_RESP && !strcmp(fr.ssid, "IBR900-a1b"));

    CHECK(survMgmtParse(f, 47, fr) && fr.ssid[0] == 0);   // SSID runs past the frame: MAC kept, SSID dropped
    CHECK(survMgmtParse(f, 24, fr) && fr.ssid[0] == 0);   // header only
    CHECK(!survMgmtParse(f, 23, fr));                     // too short

    memset(f, 0, sizeof(f));
    f[0] = 0x40;                                   // probe request: SSID element right after the header
    memcpy(f + 10, chip, 6);
    f[24] = 0; f[25] = 0;
    CHECK(survMgmtParse(f, 26, fr) && fr.subtype == SURV_SUB_PROBE_REQ && fr.ssid[0] == 0);
    CHECK(survClassifyWifi(fr.mac, fr.ssid, fr.subtype).cat == SV_FLOCK);
    f[25] = 4; memcpy(f + 26, "Home", 4);
    CHECK(survMgmtParse(f, 30, fr) && !strcmp(fr.ssid, "Home"));

    f[25] = 33;                                    // over-long SSID element
    CHECK(survMgmtParse(f, 70, fr) && fr.ssid[0] == 0);
    f[25] = 4; f[27] = 0x01;                       // control byte inside the SSID
    CHECK(survMgmtParse(f, 30, fr) && fr.ssid[0] == 0);
    f[25] = 32; memset(f + 26, 'A', 32);           // a full 32-byte SSID fits with its terminator
    CHECK(survMgmtParse(f, 58, fr) && strlen(fr.ssid) == 32);

    f[0] = 0xC0; CHECK(!survMgmtParse(f, 30, fr));   // deauth: a management frame we do not read
    f[0] = 0x08; CHECK(!survMgmtParse(f, 30, fr));   // data frame
}


// The tables COPS+ROBBERS and Surv Scan share (detect_signatures.cpp): every entry from both
// branches is present, each with the right users, and nothing is listed twice.
static void testSharedSignatures()
{
    CHECK(sigOuiCount(SIG_FLOCK_VENDOR) == 1);
    CHECK(sigOuiCount(SIG_FLOCK_COPS) == 18);
    CHECK(sigOuiCount(SIG_FLOCK_FIELD) == 33);
    CHECK(sigOuiCount(SIG_AXON) == 1 && sigOuiCount(SIG_CRADLE) == 2 && sigOuiCount(SIG_SKIMMER_MAC) == 2);
    CHECK(sigOuiCount(SIG_FLOCK_COPS | SIG_FLOCK_FIELD) == 40);   // 18 + 33 - 11 on both lists
    CHECK(SIG_OUI_COUNT == 45);
    for (size_t i = 0; i < SIG_OUI_COUNT; i++) {
        CHECK(SIG_OUIS[i].use != 0);
        for (size_t j = i + 1; j < SIG_OUI_COUNT; j++)
            CHECK(memcmp(SIG_OUIS[i].b, SIG_OUIS[j].b, 3) != 0);
    }
    CHECK(sigNameCount(SIG_SKIM_COPS) == 8);
    CHECK(sigNameCount(SIG_SKIM_SURV_EXACT | SIG_SKIM_SURV_PREFIX) == 15);
    CHECK(SKIMMER_NAME_SIG_COUNT == 18);
    for (size_t i = 0; i < SKIMMER_NAME_SIG_COUNT; i++) {
        CHECK(SKIMMER_NAME_SIGS[i].use != 0);
        for (size_t j = i + 1; j < SKIMMER_NAME_SIG_COUNT; j++)
            CHECK(strcmp(SKIMMER_NAME_SIGS[i].name, SKIMMER_NAME_SIGS[j].name) != 0);
    }

    // a prefix on both Flock lists serves both apps the way each did before
    const uint8_t both[6]  = {0x3C, 0x71, 0xBF, 0x01, 0x02, 0x03};
    const uint8_t cops[6]  = {0x04, 0x0D, 0x84, 0x01, 0x02, 0x03};   // COPS+ROBBERS only
    const uint8_t field[6] = {0xA4, 0xCF, 0x12, 0x01, 0x02, 0x03};   // Surv Scan only
    CHECK(flockOuiMatch("3C:71:BF:01:02:03") && survClassifyWifi(both, "", SURV_SUB_PROBE_REQ).conf == SC_LOW);
    CHECK(flockOuiMatch("04:0D:84:01:02:03") && survClassifyWifi(cops, "", SURV_SUB_PROBE_REQ).cat == SV_NONE);
    CHECK(!flockOuiMatch("A4:CF:12:01:02:03") && survClassifyWifi(field, "", SURV_SUB_PROBE_REQ).cat == SV_FLOCK);
    CHECK(sigOuiMatchStr("b4:1e:52:00:00:00", SIG_FLOCK_VENDOR) && !sigOuiMatchStr("B4-1E-52-00", SIG_FLOCK_VENDOR));
    CHECK(!sigOuiMatchStr("G4:1E:52:00:00:00", SIG_FLOCK_COPS) && !sigOuiMatch(nullptr, SIG_FLOCK_COPS));

    // skimmer names: each app keeps its own matching rule over the one list
    CHECK(skimmerNameMatch("xHM-10y") && !survIsSkimmerModuleName("HM-10"));     // COPS+ROBBERS only
    CHECK(!skimmerNameMatch("HMSoft") && survIsSkimmerModuleName("hmsoft"));     // Surv Scan only
    CHECK(skimmerNameMatch("HC-05") && survIsSkimmerModuleName("hc-05 x"));      // both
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
    testDeauth();
    testProbe();
    testFrames();
    testPcap();
    testWpa();
    testStaKarma();
    testPmf();
    testFlock();
    testSurv();
    testSharedSignatures();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
