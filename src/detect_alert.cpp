// Detection pop-up for COPS+ROBBERS. See detect_alert.h.
//
// Drawn on lv_layer_top(), so it sits above every screen (menu included) and survives screen
// changes. Only one card exists at a time; alerts that arrive while one is up wait in a short
// queue, except that a high-confidence alert replaces a low-confidence card at once.
//
// Look: high = big card sliding in with an overshoot, a two-colour light bar across the top and a
// border that flash in turn (cops: red/cyan, robbers: green/yellow), siren-style sound and a haptic
// buzz. Low = small card, calm slide, yellow border, no flashing, one short blip.
//
// Sound: the ES8311 codec + speaker that LilyGoLib brings up on the T-LoRa-Pager
// (instance.codec, HW_CODEC_ONLINE). Tones are synthesised as 16-bit PCM and written from a small
// FreeRTOS task, so the UI loop never blocks. Muting (M in the app, saved in NVS) silences the
// speaker only; the haptic buzz still runs. Haptics: the DRV2605 driver via instance.vibrator().
//
// Timings, sizes, strings and sounds are grouped at the top for tuning.

#include "detect_alert.h"
#include "app_common.h"
#include "detect_signatures.h"
#include <Preferences.h>

// ---------------------------------------------------------------- tuning -----------------
static const uint32_t AL_HIGH_MS       = 6000;   // auto-dismiss, high confidence
static const uint32_t AL_LOW_MS        = 3000;   // auto-dismiss, low confidence
static const uint32_t AL_FLASH_MS      = 200;    // siren flash period (high only)
static const uint32_t AL_SLIDE_HIGH_MS = 300;
static const uint32_t AL_SLIDE_LOW_MS  = 200;
static const uint32_t AL_GAP_MS        = 150;    // pause before the next queued card
static const int      AL_QUEUE         = 4;

static const int AL_HIGH_W = 420, AL_HIGH_H = 180, AL_HIGH_Y = 21, AL_HIGH_BORDER = 3;
static const int AL_LOW_W  = 300, AL_LOW_H  = 104, AL_LOW_Y  = 8,  AL_LOW_BORDER  = 2;
static const int AL_LBAR_H = 14;      // light bar height (high only)
static const int AL_PAD    = 14;      // text inset from the card's left edge

#define AL_FONT_TITLE_HIGH lv_font_montserrat_28
#define AL_FONT_TITLE_LOW  lv_font_montserrat_20
#define AL_FONT_BODY_HIGH  lv_font_montserrat_16
#define AL_FONT_BODY_LOW   lv_font_montserrat_14
#define AL_FONT_SUB        lv_font_montserrat_14
#define AL_FONT_FOOT       lv_font_montserrat_12

#define AL_STR_FLOCK_HIGH "FLOCK CAMERA"
#define AL_STR_FLOCK_LOW  "FLOCK CAMERA?"
#define AL_STR_SKIMMER    "CARD SKIMMER?"
#define AL_STR_SUB_HIGH   "HIGH CONFIDENCE  SCORE %d"
#define AL_STR_SUB_LOW    "LOW CONFIDENCE  SCORE %d"
#define AL_STR_FOOT       "ANY KEY TO DISMISS"

static const uint8_t  AL_HAPTIC_HIGH = 47;      // DRV2605 library 1 effect 47: "Buzz 1 - 100%"
static const uint8_t  AL_VOLUME      = 70;      // codec output volume (0-100) for alert sounds
static const uint32_t AL_RATE        = 16000;   // PCM sample rate
static const int16_t  AL_AMPLITUDE   = 6000;    // square-wave amplitude (of 32767)

struct AlTone { uint16_t hz; uint16_t ms; };    // hz 0 = silence
static const AlTone SND_COP_HIGH[] = {{960, 140}, {650, 140}, {960, 140}, {650, 140}};          // siren chirp
static const AlTone SND_ROB_HIGH[] = {{1568, 80}, {0, 20}, {1175, 80}, {0, 70}, {1568, 80}, {0, 20}, {1175, 80}};
static const AlTone SND_COP_LOW[]  = {{880, 60}};
static const AlTone SND_ROB_LOW[]  = {{1320, 60}};

// ---------------------------------------------------------------- sound ------------------
enum AlSound : uint8_t { AS_COP_HIGH, AS_ROB_HIGH, AS_COP_LOW, AS_ROB_LOW };
static QueueHandle_t alSndQ = nullptr;
static bool          alSound = true;

static void alPlay(const AlTone *t, size_t n)
{
    static int16_t buf[256];
    uint32_t phase = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t total = AL_RATE * t[i].ms / 1000;
        uint32_t half = t[i].hz ? AL_RATE / (2 * t[i].hz) : 0;
        while (total) {
            size_t chunk = total < 256 ? total : 256;
            for (size_t k = 0; k < chunk; k++) {
                if (!half) { buf[k] = 0; continue; }
                buf[k] = ((phase++ / half) & 1) ? AL_AMPLITUDE : -AL_AMPLITUDE;
            }
            instance.codec.write((uint8_t *)buf, chunk * sizeof(int16_t));
            total -= chunk;
        }
    }
    memset(buf, 0, sizeof(buf));   // a little silence so the tail isn't cut off when the PA switches off
    for (int k = 0; k < 4; k++) instance.codec.write((uint8_t *)buf, sizeof(buf));
}

static void alSoundTask(void *)
{
    uint8_t id;
    for (;;) {
        if (xQueueReceive(alSndQ, &id, portMAX_DELAY) != pdTRUE) continue;
        if (!(instance.getDeviceProbe() & HW_CODEC_ONLINE)) continue;
        instance.codec.setVolume(AL_VOLUME);
        if (instance.codec.open(16, 1, AL_RATE) != 0) continue;
        switch (id) {
            case AS_COP_HIGH: alPlay(SND_COP_HIGH, sizeof(SND_COP_HIGH) / sizeof(SND_COP_HIGH[0])); break;
            case AS_ROB_HIGH: alPlay(SND_ROB_HIGH, sizeof(SND_ROB_HIGH) / sizeof(SND_ROB_HIGH[0])); break;
            case AS_COP_LOW:  alPlay(SND_COP_LOW,  sizeof(SND_COP_LOW)  / sizeof(SND_COP_LOW[0]));  break;
            default:          alPlay(SND_ROB_LOW,  sizeof(SND_ROB_LOW)  / sizeof(SND_ROB_LOW[0]));  break;
        }
        instance.codec.close();
    }
}

static void alQueueSound(AlSound s)
{
    if (!alSound) return;
    if (!alSndQ) {
        alSndQ = xQueueCreate(2, sizeof(uint8_t));
        if (!alSndQ) return;
        xTaskCreate(alSoundTask, "alertsnd", 3072, nullptr, 1, nullptr);
    }
    uint8_t id = s;
    xQueueSend(alSndQ, &id, 0);   // full queue: drop the sound rather than wait
}

void alertBegin()
{
    Preferences p;
    p.begin("cops", true);
    alSound = p.getBool("snd", true);
    p.end();
}

bool alertSoundOn() { return alSound; }

void alertSetSound(bool on)
{
    alSound = on;
    Preferences p;
    p.begin("cops", false);
    p.putBool("snd", on);
    p.end();
}

// ---------------------------------------------------------------- card -------------------
static lv_obj_t   *alCard = nullptr, *alBarA = nullptr, *alBarB = nullptr;
static lv_timer_t *alFlash = nullptr;
static bool        alFlashOn = false, alCurHigh = false;
static uint32_t    alColA = 0, alColB = 0, alUntil = 0, alClosedMs = 0;
static DetectAlert alQ[AL_QUEUE];
static int         alQN = 0;

static bool alIsHigh(const DetectAlert &a) { return a.score >= DETECT_SCORE_THRESHOLD; }

static void alFlashCb(lv_timer_t *)
{
    if (!alCard) return;
    alFlashOn = !alFlashOn;
    lv_obj_set_style_bg_color(alBarA, lv_color_hex(alFlashOn ? alColA : alColB), 0);
    lv_obj_set_style_bg_color(alBarB, lv_color_hex(alFlashOn ? alColB : alColA), 0);
    lv_obj_set_style_border_color(alCard, lv_color_hex(alFlashOn ? alColA : alColB), 0);
}

static void alSetY(void *obj, int32_t v) { lv_obj_set_y((lv_obj_t *)obj, v); }

static lv_obj_t *alLabel(lv_obj_t *parent, const lv_font_t *font, uint32_t color, int y)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_recolor(l, true);
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_pos(l, AL_PAD, y);
    return l;
}

static void alClose()
{
    if (alFlash) { lv_timer_delete(alFlash); alFlash = nullptr; }
    if (alCard) {
        lv_anim_delete(alCard, nullptr);
        lv_obj_delete(alCard);
        alCard = alBarA = alBarB = nullptr;
        alClosedMs = millis();
    }
}

static void alOpen(const DetectAlert &a)
{
    bool high = alIsHigh(a), rob = a.kind == DK_SKIMMER;
    alCurHigh = high;
    alColA = rob ? C_GREEN : C_RED;
    alColB = rob ? C_YEL : C_CYAN;
    int w = high ? AL_HIGH_W : AL_LOW_W, h = high ? AL_HIGH_H : AL_LOW_H, y = high ? AL_HIGH_Y : AL_LOW_Y;

    alCard = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(alCard);
    lv_obj_set_size(alCard, w, h);
    lv_obj_set_pos(alCard, (480 - w) / 2, -h);
    lv_obj_set_style_bg_color(alCard, lv_color_hex(C_PANEL), 0);
    lv_obj_set_style_bg_opa(alCard, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(alCard, high ? AL_HIGH_BORDER : AL_LOW_BORDER, 0);
    lv_obj_set_style_border_color(alCard, lv_color_hex(high ? alColA : C_YEL), 0);
    lv_obj_set_style_border_opa(alCard, LV_OPA_COVER, 0);
    lv_obj_set_style_clip_corner(alCard, true, 0);
    lv_obj_remove_flag(alCard, LV_OBJ_FLAG_SCROLLABLE);

    char name[48], macs[18];
    snprintf(macs, sizeof(macs), "%02X:%02X:%02X:%02X:%02X:%02X",
             a.mac[0], a.mac[1], a.mac[2], a.mac[3], a.mac[4], a.mac[5]);
    snprintf(name, sizeof(name), "%s", a.name[0] ? uiSafe(String(a.name)).c_str() : macs);
    const char *title = rob ? AL_STR_SKIMMER : high ? AL_STR_FLOCK_HIGH : AL_STR_FLOCK_LOW;

    if (high) {
        alBarA = themeBar(alCard, 0, 0, w / 2, AL_LBAR_H, alColA, LV_OPA_COVER);
        alBarB = themeBar(alCard, w / 2, 0, w - w / 2, AL_LBAR_H, alColB, LV_OPA_COVER);
        lv_obj_t *t = alLabel(alCard, &AL_FONT_TITLE_HIGH, alColA, 20);
        lv_label_set_text(t, title);
        lv_obj_t *s = alLabel(alCard, &AL_FONT_SUB, C_DIM, 56);
        lv_label_set_text_fmt(s, AL_STR_SUB_HIGH, a.score);
        lv_obj_t *b = alLabel(alCard, &AL_FONT_BODY_HIGH, C_TEXT, 80);
        lv_obj_set_width(b, w - 2 * AL_PAD);
        lv_label_set_text_fmt(b, "%s\n%s  %d dB  #" HEX_DIM " MATCH# %s\n#" HEX_DIM " %s#",
                              name, a.ble ? "BLE" : "WIFI", a.rssi, a.why, macs);
        lv_obj_t *f = alLabel(alCard, &AL_FONT_FOOT, C_DIM, h - 2 * AL_HIGH_BORDER - 20);
        lv_label_set_text(f, AL_STR_FOOT);
        alFlashOn = true;
        alFlash = lv_timer_create(alFlashCb, AL_FLASH_MS, nullptr);
    } else {
        lv_obj_t *t = alLabel(alCard, &AL_FONT_TITLE_LOW, C_YEL, 6);
        lv_label_set_text(t, title);
        lv_obj_t *s = alLabel(alCard, &AL_FONT_SUB, C_DIM, 32);
        lv_label_set_text_fmt(s, AL_STR_SUB_LOW, a.score);
        lv_obj_t *b = alLabel(alCard, &AL_FONT_BODY_LOW, C_TEXT, 50);
        lv_obj_set_width(b, w - 2 * AL_PAD);
        lv_label_set_text_fmt(b, "%s\n%s  %d dB  #" HEX_DIM " MATCH# %s",
                              name, a.ble ? "BLE" : "WIFI", a.rssi, a.why);
    }

    lv_anim_t an;
    lv_anim_init(&an);
    lv_anim_set_var(&an, alCard);
    lv_anim_set_values(&an, -h, y);
    lv_anim_set_duration(&an, high ? AL_SLIDE_HIGH_MS : AL_SLIDE_LOW_MS);
    lv_anim_set_exec_cb(&an, alSetY);
    lv_anim_set_path_cb(&an, high ? lv_anim_path_overshoot : lv_anim_path_ease_out);
    lv_anim_start(&an);

    alUntil = millis() + (high ? AL_HIGH_MS : AL_LOW_MS);
    alQueueSound(rob ? (high ? AS_ROB_HIGH : AS_ROB_LOW) : (high ? AS_COP_HIGH : AS_COP_LOW));
    if (high) {   // haptic buzz with our effect, then put back whatever effect was set before
        uint8_t prev = instance.getHapticEffects();
        instance.setHapticEffects(AL_HAPTIC_HIGH);
        instance.vibrator();
        instance.setHapticEffects(prev);
    }
}

bool alertActive() { return alCard != nullptr; }

void alertShow(const DetectAlert &a)
{
    if (alCard) {
        if (alIsHigh(a) && !alCurHigh) {
            alClose();   // a high alert replaces a calm low one straight away
        } else {
            if (alQN == AL_QUEUE) { memmove(&alQ[0], &alQ[1], sizeof(alQ[0]) * (AL_QUEUE - 1)); alQN--; }
            alQ[alQN++] = a;
            return;
        }
    }
    alOpen(a);
}

void alertDismiss() { alClose(); }

void alertTick()
{
    if (alCard) {
        if ((int32_t)(millis() - alUntil) >= 0) alClose();
        return;
    }
    if (alQN && millis() - alClosedMs >= AL_GAP_MS) {
        DetectAlert next = alQ[0];
        memmove(&alQ[0], &alQ[1], sizeof(alQ[0]) * (AL_QUEUE - 1));
        alQN--;
        alOpen(next);
    }
}
