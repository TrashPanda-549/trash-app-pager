#include "app_nfc.h"
#include "app_common.h"

struct SakEntry { uint8_t sak; const char *name; };
static const SakEntry NFC_SAK_TABLE[] = {
    {0x08, "MIFARE Classic 1K"},
    {0x18, "MIFARE Classic 4K"},
    {0x09, "MIFARE Mini"},
    {0x00, "MIFARE Ultralight / NTAG"},
    {0x20, "ISO14443-4 (Type 4 / DESFire-class)"},
    {0x28, "MIFARE Classic 1K (emulated)"},
    {0x38, "MIFARE Classic 4K (emulated)"},
};

enum NfcPhase { NFC_WAITING, NFC_SHOWING };
static const uint32_t NFC_SHOW_MS = 2500;   // how long a read stays on screen before listening again

static bool     nfcHwOk = false;
static NfcPhase nfcPhase = NFC_WAITING;
static uint32_t nfcShowSinceMs = 0;
static uint32_t nfcReadCount = 0;
static char     nfcUidHex[24];
static char     nfcTypeName[48];
static uint8_t  nfcSak = 0;
static uint16_t nfcAtqa = 0;
static rfalNfcDiscoverParam nfcDiscParam;
static lv_obj_t *nfcScr, *nfcHead, *nfcInfo, *nfcHint;
static lv_obj_t *nfcUidLabel, *nfcTypeLabel, *nfcNote;

static const char *nfcSakName(uint8_t sak)
{
    for (auto &e : NFC_SAK_TABLE) if (e.sak == sak) return e.name;
    return nullptr;
}

static void nfcStartDiscovery()
{
    memset(&nfcDiscParam, 0, sizeof(nfcDiscParam));
    nfcDiscParam.compMode = RFAL_COMPLIANCE_MODE_NFC;
    nfcDiscParam.techs2Find = RFAL_NFC_LISTEN_TECH_A;
    nfcDiscParam.totalDuration = 1000;
    nfcDiscParam.devLimit = 1;
    NFCReader.rfalNfcDiscover(&nfcDiscParam);
}

static void nfcUpdateUi()
{
    lv_label_set_text(nfcHead, nfcHwOk ? "#" HEX_CYAN " READER ON#" : "#" HEX_MAG " NO NFC HW#");
    lv_label_set_text_fmt(nfcInfo, "#" HEX_DIM " READS# %u\n#" HEX_DIM " MODE# ISO14443-A ONLY", (unsigned)nfcReadCount);

    if (!nfcHwOk) {
        lv_label_set_text(nfcUidLabel, "--");
        lv_label_set_text(nfcTypeLabel, "NFC reader did not start");
        lv_label_set_text(nfcNote, "");
        return;
    }
    if (nfcPhase == NFC_WAITING) {
        lv_label_set_text(nfcUidLabel, "--");
        lv_label_set_text(nfcTypeLabel, "#" HEX_DIM " HOLD A TAG TO THE BACK#");
        lv_label_set_text(nfcNote, "");
        return;
    }
    lv_label_set_text_fmt(nfcUidLabel, "#" HEX_GREEN " %s#", nfcUidHex);
    lv_label_set_text_fmt(nfcTypeLabel, "#" HEX_CYAN " %s#", nfcTypeName);
    lv_label_set_text_fmt(nfcNote,
        "ATQA %04X   SAK %02X\n\n"
        "#" HEX_DIM " Type is a guess from the SAK byte,#\n"
        "#" HEX_DIM " not a certainty. UID only - no#\n"
        "#" HEX_DIM " sector data or keys were read.#",
        nfcAtqa, nfcSak);
}

void nfcBuildUi()
{
    nfcScr = themeNewScreen();
    themeAddBgLeft(nfcScr);

    nfcHead = lv_label_create(nfcScr);
    lv_label_set_recolor(nfcHead, true);
    lv_obj_set_style_text_font(nfcHead, &lv_font_montserrat_20, 0);
    lv_obj_align(nfcHead, LV_ALIGN_TOP_LEFT, 5, 4);
    themeBar(nfcScr, 5, 31, 120, 2, C_CYAN, LV_OPA_COVER);
    themeBar(nfcScr, 125, 31, 120, 1, C_MAG, LV_OPA_50);

    nfcInfo = lv_label_create(nfcScr);
    lv_label_set_recolor(nfcInfo, true);
    lv_obj_set_style_text_font(nfcInfo, &lv_font_montserrat_16, 0);
    lv_obj_set_width(nfcInfo, COL_W);
    lv_obj_align(nfcInfo, LV_ALIGN_TOP_LEFT, 5, 38);

    nfcHint = lv_label_create(nfcScr);
    lv_obj_set_style_text_font(nfcHint, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(nfcHint, lv_color_hex(C_DIM), 0);
    lv_label_set_text(nfcHint, "READ-ONLY   NEVER WRITES");
    lv_obj_align(nfcHint, LV_ALIGN_BOTTOM_LEFT, 5, -5);

    themeDivider(nfcScr);

    lv_obj_t *panel = lv_obj_create(nfcScr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, MAP_W, MAP_H);
    lv_obj_set_pos(panel, MAP_X, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);

    nfcUidLabel = lv_label_create(panel);
    lv_label_set_recolor(nfcUidLabel, true);
    lv_obj_set_style_text_font(nfcUidLabel, &lv_font_montserrat_20, 0);
    lv_label_set_long_mode(nfcUidLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(nfcUidLabel, MAP_W - 20);
    lv_obj_align(nfcUidLabel, LV_ALIGN_TOP_LEFT, 0, 10);

    nfcTypeLabel = lv_label_create(panel);
    lv_label_set_recolor(nfcTypeLabel, true);
    lv_obj_set_style_text_font(nfcTypeLabel, &lv_font_montserrat_16, 0);
    lv_label_set_long_mode(nfcTypeLabel, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(nfcTypeLabel, MAP_W - 20);
    lv_obj_align(nfcTypeLabel, LV_ALIGN_TOP_LEFT, 0, 50);

    nfcNote = lv_label_create(panel);
    lv_label_set_recolor(nfcNote, true);
    lv_obj_set_style_text_font(nfcNote, &lv_font_montserrat_12, 0);
    lv_label_set_long_mode(nfcNote, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(nfcNote, MAP_W - 20);
    lv_obj_align(nfcNote, LV_ALIGN_BOTTOM_LEFT, 0, 0);
}

static void nfcEnter()
{
    nfcPhase = NFC_WAITING;
    nfcReadCount = 0;
    ::instance.powerControl(POWER_NFC, true);
    nfcHwOk = (NFCReader.rfalNfcInitialize() == ST_ERR_NONE);
    if (nfcHwOk) nfcStartDiscovery();
    lv_screen_load(nfcScr);
    nfcUpdateUi();
}

static void nfcLeave()
{
    if (nfcHwOk) NFCReader.rfalNfcDeactivate(false);
    ::instance.powerControl(POWER_NFC, false);
}

static bool nfcBack() { return false; }

static void nfcLoop(char /*c*/, int /*wheel*/, bool /*press*/)
{
    if (nfcHwOk) {
        NFCReader.rfalNfcWorker();

        if (nfcPhase == NFC_WAITING) {
            rfalNfcState st = NFCReader.rfalNfcGetState();
            if (rfalNfcIsDevActivated(st)) {
                rfalNfcDevice *dev = nullptr;
                if (NFCReader.rfalNfcGetActiveDevice(&dev) == ST_ERR_NONE && dev &&
                    dev->type == RFAL_NFC_POLL_TYPE_NFCA) {
                    char *p = nfcUidHex;
                    for (int i = 0; i < dev->nfcidLen && i < 10; i++) {
                        p += sprintf(p, "%02X%s", dev->nfcid[i], i + 1 < dev->nfcidLen ? ":" : "");
                    }
                    nfcSak = dev->dev.nfca.selRes.sak;
                    nfcAtqa = ((uint16_t)dev->dev.nfca.sensRes.platformInfo << 8) | dev->dev.nfca.sensRes.anticollisionInfo;
                    const char *n = nfcSakName(nfcSak);
                    snprintf(nfcTypeName, sizeof(nfcTypeName), "%s", n ? n : "NFC-A (unrecognized SAK)");
                    nfcReadCount++;
                    nfcPhase = NFC_SHOWING;
                    nfcShowSinceMs = millis();
                }
            }
        } else if (millis() - nfcShowSinceMs > NFC_SHOW_MS) {
            NFCReader.rfalNfcDeactivate(false);
            nfcStartDiscovery();
            nfcPhase = NFC_WAITING;
        }
    }

    static uint32_t lastUi = 0;
    if (millis() - lastUi > 300) {
        lastUi = millis();
        nfcUpdateUi();
    }
}

const App appNfc = {
    "NFC INSPECT", "TAG READER",
    "Reads an ISO14443-A tag's UID and guesses its type from the SAK byte (MIFARE Classic/Ultralight/NTAG/Type 4). Read-only - never writes, never reads sector data or keys.",
    nfcEnter, nfcLeave, nfcLoop, nfcBack
};

