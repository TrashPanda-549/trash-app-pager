#include "app_netrecon.h"
#include "app_common.h"
#include "ping/ping_sock.h"
#include <lwip/ip_addr.h>
#include <lwip/ip4_addr.h>
#include <string.h>

char netSsid[33] = "";
char netPass[65] = "";
bool netCredsOk = false;

enum NetPhase { NET_IDLE, NET_CONNECTING, NET_SWEEPING, NET_READY, NET_PORTSCAN };
static const int      NET_MAX_HOSTS = 254;
static const int      NET_ROWS = 4;
static const uint16_t NET_PORTS[] = {
    21, 22, 23, 25, 53, 80, 110, 139, 143, 443, 445, 8080, 8443, 8888, 9000, 31337
};
static const int      NET_PORT_COUNT = sizeof(NET_PORTS) / sizeof(NET_PORTS[0]);
static NetPhase       netPhase = NET_IDLE;
static uint32_t       netPhaseSinceMs = 0;
static uint8_t        netAliveList[NET_MAX_HOSTS];
static int            netAliveCount = 0, netSel = 0, netTop = 0;
static int            netSweepIdx = 1;
static esp_ping_handle_t netPingHdl = nullptr;
static volatile bool  netPingDone = false, netPingAlive = false;
static int            netPortScanHost = -1;
static int            netPortIdx = 0;
static char           netPortResult[256] = "";

static lv_obj_t *netScr, *netHead, *netInfo, *netHint;
static lv_obj_t *netRowBox[NET_ROWS], *netRowBar[NET_ROWS], *netRowText[NET_ROWS];
static lv_obj_t *netDetail;

static void netSanitize(char *s, int n)
{
    for (int i = 0; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20 || c > 0x7E || c == '#') s[i] = '.';
    }
}

void netLoadCreds()
{
    netCredsOk = false;
    netSsid[0] = netPass[0] = 0;
    if (!sdOk) return;
    File f = SD.open("/loot/network.csv", FILE_READ);
    if (!f) return;
    String line = f.readStringUntil('\n');
    f.close();
    line.trim();
    int comma = line.indexOf(',');
    if (comma < 1) return;
    strncpy(netSsid, line.substring(0, comma).c_str(), sizeof(netSsid) - 1);
    strncpy(netPass, line.substring(comma + 1).c_str(), sizeof(netPass) - 1);
    netCredsOk = netSsid[0] != 0;
}

static void netPingSuccessCb(esp_ping_handle_t, void *) { netPingAlive = true; }
static void netPingTimeoutCb(esp_ping_handle_t, void *) {}
static void netPingEndCb(esp_ping_handle_t, void *) { netPingDone = true; }

static void netPingHost(int lastOctet)
{
    IPAddress local = WiFi.localIP();
    ip_addr_t target;
    IP4_ADDR(&target.u_addr.ip4, local[0], local[1], local[2], lastOctet);
    target.type = IPADDR_TYPE_V4;

    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.target_addr = target;
    cfg.count = 1;
    cfg.timeout_ms = 250;
    cfg.interval_ms = 250;
    esp_ping_callbacks_t cbs = {nullptr, netPingSuccessCb, netPingTimeoutCb, netPingEndCb};
    netPingAlive = false;
    netPingDone = false;
    if (esp_ping_new_session(&cfg, &cbs, &netPingHdl) != ESP_OK) netPingDone = true;
    else esp_ping_start(netPingHdl);
}

static void netPortStep()
{
    if (netPortIdx >= NET_PORT_COUNT) { netPhase = NET_READY; return; }
    IPAddress local = WiFi.localIP();
    IPAddress target(local[0], local[1], local[2], netAliveList[netPortScanHost]);
    uint16_t port = NET_PORTS[netPortIdx++];

    WiFiClient c;
    if (c.connect(target, port, 150)) {
        char banner[40] = {0};
        uint32_t t0 = millis();
        int n = 0;
        while (millis() - t0 < 120 && c.connected() && n == 0) {
            if (c.available()) n = c.readBytes(banner, sizeof(banner) - 1);
            else delay(5);
        }
        netSanitize(banner, n);
        char line[64];
        if (n > 0) snprintf(line, sizeof(line), "%u open  %.40s\n", port, banner);
        else snprintf(line, sizeof(line), "%u open\n", port);
        size_t used = strlen(netPortResult);
        if (used + strlen(line) < sizeof(netPortResult)) strcat(netPortResult, line);
        c.stop();
    }
}

static void netUpdateUi()
{
    const char *stateName = netPhase == NET_IDLE ? "IDLE" : netPhase == NET_CONNECTING ? "CONNECTING" :
                             netPhase == NET_SWEEPING ? "SWEEPING" : netPhase == NET_PORTSCAN ? "PORT SCAN" : "READY";
    uint32_t stateCol = netPhase == NET_READY || netPhase == NET_PORTSCAN ? C_GREEN : C_CYAN;
    lv_label_set_text_fmt(netHead, "#%06X %s#", stateCol, stateName);

    if (!netCredsOk) {
        lv_label_set_text(netInfo, "#" HEX_MAG " NO CREDENTIALS#");
        lv_label_set_text(netDetail,
            "Create /loot/network.csv\non the SD card:\n\nSSID,PASSWORD\n\n"
            "One line, no header. Only\nuse a network you own or\nare authorized to test.");
        for (int r = 0; r < NET_ROWS; r++) lv_label_set_text(netRowText[r], "");
        return;
    }

    if (netPhase == NET_SWEEPING) {
        lv_label_set_text_fmt(netInfo, "#" HEX_DIM " SSID# %s\n#" HEX_DIM " ALIVE# %d   #" HEX_DIM " PROGRESS# %d/254",
                               netSsid, netAliveCount, netSweepIdx);
    } else {
        lv_label_set_text_fmt(netInfo, "#" HEX_DIM " SSID# %s\n#" HEX_DIM " ALIVE HOSTS# %d", netSsid, netAliveCount);
    }

    for (int r = 0; r < NET_ROWS; r++) {
        int idx = netTop + r;
        bool used = idx < netAliveCount;
        if (used) {
            IPAddress local = WiFi.localIP();
            lv_label_set_text_fmt(netRowText[r], "%d.%d.%d.%d", local[0], local[1], local[2], netAliveList[idx]);
            lv_obj_set_style_border_opa(netRowBox[r], LV_OPA_TRANSP, 0);
        } else {
            lv_label_set_text(netRowText[r], (netAliveCount == 0 && r == 0) ? "NO HOSTS YET" : "");
            lv_obj_set_style_border_opa(netRowBox[r], (netAliveCount == 0 && r == 0) ? LV_OPA_30 : LV_OPA_TRANSP, 0);
        }
        bool sel = used && idx == netSel;
        lv_obj_set_style_bg_opa(netRowBox[r], sel ? LV_OPA_40 : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(netRowBar[r], sel ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }

    if (netAliveCount == 0) {
        lv_label_set_text(netDetail, netPhase == NET_SWEEPING ? "Pinging the local /24..." : "G starts the scan.");
    } else if (netPhase == NET_PORTSCAN && netPortScanHost == netSel) {
        lv_label_set_text_fmt(netDetail, "#" HEX_CYAN " SCANNING...# %d/%d\n%s", netPortIdx, NET_PORT_COUNT,
                               netPortResult[0] ? netPortResult : "(nothing open yet)");
    } else {
        IPAddress local = WiFi.localIP();
        lv_label_set_text_fmt(netDetail, "#" HEX_CYAN " %d.%d.%d.%d#\n\n#" HEX_DIM " PRESS TO PORT SCAN#\n\n%s",
                               local[0], local[1], local[2], netAliveList[netSel],
                               netPortScanHost == netSel ? (netPortResult[0] ? netPortResult : "No open ports found") : "");
    }
}

void netBuildUi()
{
    netScr = themeNewScreen();
    themeAddBgLeft(netScr);

    netHead = lv_label_create(netScr);
    lv_label_set_recolor(netHead, true);
    lv_obj_set_style_text_font(netHead, &lv_font_montserrat_20, 0);
    lv_obj_align(netHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(netScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(netScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    netInfo = lv_label_create(netScr);
    lv_label_set_recolor(netInfo, true);
    lv_obj_set_style_text_font(netInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(netInfo, COL_W);
    lv_obj_align(netInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    themeRowList(netScr, 5, 76, COL_W - 8, 30, 26, NET_ROWS, netRowBox, netRowBar, netRowText);

    netHint = lv_label_create(netScr);
    lv_obj_set_style_text_font(netHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(netHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(netHint, "G START   S STOP   WHEEL/PRESS");
    lv_obj_align(netHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(netScr);

    lv_obj_t *panel = lv_obj_create(netScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    netDetail = lv_label_create(panel);
    lv_label_set_recolor(netDetail, true);
    lv_obj_set_style_text_font(netDetail, &lv_font_montserrat_14, 0);
    lv_label_set_long_mode(netDetail, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(netDetail, MAP_W - 20);
}

static void netEnter()
{
    netLoadCreds();
    netPhase = NET_IDLE;
    netAliveCount = 0;
    netSel = netTop = 0;
    netSweepIdx = 1;
    netPortIdx = 0;
    netPortScanHost = -1;
    netPortResult[0] = 0;
    lv_screen_load(netScr);
    netUpdateUi();
}

static void netLeave()
{
    if (netPingHdl) { esp_ping_delete_session(netPingHdl); netPingHdl = nullptr; }
    WiFi.disconnect(true);
    netPhase = NET_IDLE;
}

static bool netBack() { return false; }

static void netLoop(char c, int wheel, bool press)
{
    if (!netCredsOk) { netUpdateUi(); return; }

    if (c == 'g' || c == 'G') {
        if (netPhase == NET_IDLE) {
            WiFi.disconnect();
            WiFi.begin(netSsid, netPass[0] ? netPass : nullptr);
            netPhase = NET_CONNECTING;
            netPhaseSinceMs = millis();
        }
    } else if (c == 's' || c == 'S') {
        if (netPingHdl) { esp_ping_delete_session(netPingHdl); netPingHdl = nullptr; }
        WiFi.disconnect(true);
        netPhase = NET_IDLE;
        netAliveCount = 0;
        netSweepIdx = 1;
        netPortScanHost = -1;
    }

    if (netPhase == NET_CONNECTING) {
        if (WiFi.status() == WL_CONNECTED) {
            netPhase = NET_SWEEPING;
            netSweepIdx = 1;
            netAliveCount = 0;
        } else if (millis() - netPhaseSinceMs > 15000) {
            netPhase = NET_IDLE;
        }
    } else if (netPhase == NET_SWEEPING) {
        if (!netPingHdl) {
            netPingHost(netSweepIdx);
        } else if (netPingDone) {
            esp_ping_delete_session(netPingHdl);
            netPingHdl = nullptr;
            if (netPingAlive && netAliveCount < NET_MAX_HOSTS) netAliveList[netAliveCount++] = netSweepIdx;
            netSweepIdx++;
            if (netSweepIdx > 254) netPhase = NET_READY;
        }
    } else if (netPhase == NET_READY || netPhase == NET_PORTSCAN) {
        if (wheel && netAliveCount > 0) {
            netSel = ((netSel + wheel) % netAliveCount + netAliveCount) % netAliveCount;
            if (netSel < netTop) netTop = netSel;
            if (netSel >= netTop + NET_ROWS) netTop = netSel - NET_ROWS + 1;
        }
        if ((press || c == '\n' || c == '\r') && netAliveCount > 0 && netPhase == NET_READY) {
            netPortScanHost = netSel;
            netPortIdx = 0;
            netPortResult[0] = 0;
            netPhase = NET_PORTSCAN;
        } else if (netPhase == NET_PORTSCAN) {
            netPortStep();
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 250) {
        lastUi = millis();
        netUpdateUi();
    }
}

const App appNetRecon = {
    "NET RECON", "HOST + PORT SCAN",
    "Joins a network from /loot/network.csv, ICMP-sweeps its /24 for live hosts, then TCP-scans 16 common ports with a banner grab on a selected host. Only for a network you're authorized to test - this app transmits.",
    netEnter, netLeave, netLoop, netBack
};

