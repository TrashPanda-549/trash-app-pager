#include "app_subghz.h"
#include "app_common.h"
#include <string.h>

struct SubghzBand { const char *name; float startMHz; float endMHz; };
static const SubghzBand SUBGHZ_BANDS[] = {
    {"US ISM 902-928 MHZ", 902.0f, 928.0f},
    {"ISM 433-435 MHZ",    433.05f, 434.79f},
    {"WIDEBAND 150-960 MHZ", 150.0f, 960.0f},
};
static const int   SUBGHZ_BAND_COUNT = sizeof(SUBGHZ_BANDS) / sizeof(SUBGHZ_BANDS[0]);
static const int   SUBGHZ_BINS = 34;
static const float SUBGHZ_RSSI_FLOOR = -120.0f;
static const float SUBGHZ_RSSI_MAX   = -40.0f;
static const int   SUBGHZ_BAR_TOP = 26, SUBGHZ_BAR_BOTTOM = MAP_H - 46;

static int   subghzBand = 0;
static float subghzBinVal[SUBGHZ_BINS];
static int   subghzBinIdx = 0;
static lv_obj_t *subghzScr, *subghzHead, *subghzInfo, *subghzHint;
static lv_obj_t *subghzPeakLabel, *subghzBandLabel;

static const int   WF_ROWS = 20, WF_ROW_PX = 7, WF_COL_PX = 6;
static lv_obj_t   *subghzGrid;
static uint32_t    subghzCellCol[WF_ROWS][SUBGHZ_BINS];

static void subghzInitRadio()
{
    radio.standby();
    radio.setBandwidth(250.0);
    radio.setSpreadingFactor(7);
    radio.setCodingRate(5);
    radio.setSyncWord(0x12);
    radio.setPreambleLength(8);
    radio.setTCXO(3.0);
    radio.setDio2AsRfSwitch();
}

static float subghzBinFreq(int bin)
{
    const SubghzBand &bd = SUBGHZ_BANDS[subghzBand];
    float step = (bd.endMHz - bd.startMHz) / SUBGHZ_BINS;
    return bd.startMHz + (bin + 0.5f) * step;
}

static uint32_t subghzColor(float v)
{
    static const uint32_t STOPS[5] = {C_BG, C_CYAN, C_GREEN, 0xfcee0a /* HEX_YEL */, C_MAG};
    float pct = (v + 108.0f) / 48.0f;
    pct = pct < 0 ? 0 : (pct > 1 ? 1 : pct);
    float seg = pct * 4.0f;
    int i = (int)seg; if (i > 3) i = 3;
    float t = seg - i;
    uint32_t a = STOPS[i], b = STOPS[i + 1];
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    return ((uint32_t)(ar + (int)((br - ar) * t)) << 16) | ((uint32_t)(ag + (int)((bg - ag) * t)) << 8) |
           (uint32_t)(ab + (int)((bb - ab) * t));
}

static void subghzGridDraw(lv_event_t *e)
{
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t box;
    lv_obj_get_coords(subghzGrid, &box);
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.bg_opa = LV_OPA_COVER;
    for (int r = 0; r < WF_ROWS; r++) {
        for (int c = 0; c < SUBGHZ_BINS; c++) {
            lv_area_t a;
            a.x1 = box.x1 + c * WF_COL_PX;
            a.y1 = box.y1 + r * WF_ROW_PX;
            a.x2 = a.x1 + WF_COL_PX - 1;
            a.y2 = a.y1 + WF_ROW_PX - 1;
            dsc.bg_color = lv_color_hex(subghzCellCol[r][c]);
            lv_draw_rect(layer, &dsc, &a);
        }
    }
}

static void subghzWfClear()
{
    for (int r = 0; r < WF_ROWS; r++)
        for (int c = 0; c < SUBGHZ_BINS; c++) subghzCellCol[r][c] = C_BG;
    if (subghzGrid) lv_obj_invalidate(subghzGrid);
}

static void subghzWfPushRow()
{
    memmove(&subghzCellCol[1][0], &subghzCellCol[0][0], sizeof(uint32_t) * SUBGHZ_BINS * (WF_ROWS - 1));
    for (int c = 0; c < SUBGHZ_BINS; c++) subghzCellCol[0][c] = subghzColor(subghzBinVal[c]);
    lv_obj_invalidate(subghzGrid);
}

static void subghzResetSweep()
{
    for (int i = 0; i < SUBGHZ_BINS; i++) subghzBinVal[i] = SUBGHZ_RSSI_FLOOR;
    subghzBinIdx = 0;
    subghzWfClear();
}

static const int SUBGHZ_BINS_PER_PASS = 6;
static void subghzStep()
{
    for (int n = 0; n < SUBGHZ_BINS_PER_PASS; n++) {
        radio.standby();
        radio.setFrequency(subghzBinFreq(subghzBinIdx), true);
        radio.startReceive();
        delay(2);
        float r = radio.getRSSI(false);
        float &v = subghzBinVal[subghzBinIdx];
        v = (v <= SUBGHZ_RSSI_FLOOR) ? r : (v * 0.5f + r * 0.5f);
        subghzBinIdx = (subghzBinIdx + 1) % SUBGHZ_BINS;
        if (subghzBinIdx == 0) { subghzWfPushRow(); break; }
    }
}

static void subghzUpdateUi(bool force)
{
    if (force) {
        lv_label_set_text(subghzHead, "#" HEX_CYAN " SCANNING#");
        lv_label_set_text(subghzInfo,
            "#" HEX_DIM " MODE# ENERGY DETECT\n"
            "#" HEX_DIM " NOT DECODED, NOT A#\n"
            "#" HEX_DIM " TRANSMIT - LISTEN ONLY#");
        lv_label_set_text(subghzHint, "B   SWITCH BAND");
        lv_label_set_text_fmt(subghzBandLabel, "#" HEX_DIM " %s#", SUBGHZ_BANDS[subghzBand].name);
    }

    int peak = 0;
    for (int i = 1; i < SUBGHZ_BINS; i++) if (subghzBinVal[i] > subghzBinVal[peak]) peak = i;
    char text[64];
    snprintf(text, sizeof(text), "#" HEX_GREEN " PEAK# %.2f MHZ   %.0f DBM", subghzBinFreq(peak), subghzBinVal[peak]);
    static char last[64];
    if (force || strcmp(text, last) != 0) {
        strcpy(last, text);
        lv_label_set_text(subghzPeakLabel, text);
    }
}

void subghzBuildUi()
{
    subghzScr = themeNewScreen();
    themeAddBgLeft(subghzScr);

    subghzHead = lv_label_create(subghzScr);
    lv_label_set_recolor(subghzHead, true);
    lv_obj_set_style_text_font(subghzHead, &lv_font_montserrat_20, 0);
    lv_obj_align(subghzHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(subghzScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(subghzScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    subghzInfo = lv_label_create(subghzScr);
    lv_label_set_recolor(subghzInfo, true);
    lv_obj_set_style_text_font(subghzInfo, &lv_font_montserrat_14, 0);
    lv_obj_set_width(subghzInfo, COL_W);
    lv_obj_align(subghzInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    subghzHint = lv_label_create(subghzScr);
    lv_obj_set_style_text_font(subghzHint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(subghzHint, lv_color_hex(C_DIM), 0);
    lv_obj_align(subghzHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(subghzScr);

    lv_obj_t *panel = lv_obj_create(subghzScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);

    subghzBandLabel = lv_label_create(panel);
    lv_label_set_recolor(subghzBandLabel, true);
    lv_obj_set_style_text_font(subghzBandLabel, &lv_font_montserrat_12, 0);
    lv_obj_align(subghzBandLabel, LV_ALIGN_TOP_MID, 0, 6);

    subghzGrid = lv_obj_create(panel);
    lv_obj_remove_style_all(subghzGrid);
    lv_obj_set_size(subghzGrid, SUBGHZ_BINS * WF_COL_PX, WF_ROWS * WF_ROW_PX);
    lv_obj_set_pos(subghzGrid, 10, SUBGHZ_BAR_TOP);
    lv_obj_remove_flag(subghzGrid, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(subghzGrid, subghzGridDraw, LV_EVENT_DRAW_MAIN, nullptr);
    subghzWfClear();

    subghzPeakLabel = lv_label_create(panel);
    lv_label_set_recolor(subghzPeakLabel, true);
    lv_obj_set_style_text_font(subghzPeakLabel, &lv_font_montserrat_14, 0);
    lv_obj_align(subghzPeakLabel, LV_ALIGN_BOTTOM_MID, 0, -22);
}

static void subghzEnter()
{
    RadioArbiter::instance().acquire(RADIO_OWNER_SUBGHZ);
    subghzInitRadio();
    subghzResetSweep();
    lv_screen_load(subghzScr);
    subghzUpdateUi(true);
}

static void subghzLeave()
{
    RadioArbiter::instance().release(RADIO_OWNER_SUBGHZ);
}

static bool subghzBack() { return false; }

static void subghzLoop(char c, int /*wheel*/, bool /*press*/)
{
    if (c == 'b' || c == 'B') {
        subghzBand = (subghzBand + 1) % SUBGHZ_BAND_COUNT;
        subghzResetSweep();
        subghzUpdateUi(true);
    }
    subghzStep();

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 250) {
        lastUi = millis();
        subghzUpdateUi(false);
    }
}

const App appSubghz = {
    "SUBGHZ VIEW", "SIGNAL SPECTRUM",
    "Steps the SX1262 across 902-928 MHz, 433-435 MHz, or a 150-960 MHz wideband sweep (coarser resolution, and outside the board's matched ISM bands the antenna reads quieter than reality - a rough overview, not an accurate wideband measurement). Energy detection only - no demodulation, nothing transmitted. B switches band.",
    subghzEnter, subghzLeave, subghzLoop, subghzBack
};

