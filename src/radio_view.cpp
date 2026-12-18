#include "radio_view.h"
#include "radio.h"
#include "config.h"
#include "app_look.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#ifdef ARDUINO
#include <Arduino.h>
#endif

namespace {

constexpr int   CX = SCREEN_W / 2, CY = SCREEN_H / 2;
constexpr float SWEEP_DEG = 270.0f;
constexpr int   MAX_TICKS = 24;
constexpr uint32_t SETTLE_MS = 700;        // the dial must rest this long before it tunes

lv_obj_t   *s_screen = nullptr;
lv_obj_t   *s_name = nullptr, *s_genre = nullptr, *s_status = nullptr, *s_hint = nullptr, *s_head = nullptr;
lv_obj_t   *s_tick[MAX_TICKS] = {};
lv_obj_t   *s_needle = nullptr;
lv_obj_t   *s_bar[9] = {};
lv_timer_t *s_timer = nullptr;
lv_point_t  s_tickPts[MAX_TICKS][2];
lv_point_t  s_needlePts[2];
int         s_sel = 0;
int         s_n = 0;
bool        s_playing = false;       // the listener wants sound (as opposed to stopped by a push)
uint32_t    s_turnedAt = 0;          // when the dial last moved; 0 = nothing pending
bool        s_pending = false;
int         s_volume = 70;           // radio's own level, 0..100, kept across power cycles
uint32_t    s_volShownAt = 0;        // status line shows the level for a moment after a turn
app_look::Look s_look;
lv_obj_t   *s_plate = nullptr, *s_glass = nullptr;

lv_color_t okColor()   { return s_look.themed ? s_look.accent : lv_color_hex(0x7CFC9A); }
lv_color_t offColor()  { return s_look.themed ? s_look.soft   : lv_color_hex(0x8A93A3); }

uint32_t nowMs() { return lv_tick_get(); }

float angleFor(int i) {
    if (s_n <= 1) return 0.0f;
    return (-SWEEP_DEG / 2.0f + SWEEP_DEG * i / (float)(s_n - 1)) * (float)M_PI / 180.0f;
}

void placeTicks() {
    for (int i = 0; i < MAX_TICKS; ++i) {
        if (!s_tick[i]) continue;
        if (i >= s_n) { lv_obj_add_flag(s_tick[i], LV_OBJ_FLAG_HIDDEN); continue; }
        const float a = angleFor(i);
        const bool on = (i == s_sel);
        const float r0 = on ? 176.0f : 190.0f, r1 = 208.0f;
        s_tickPts[i][0] = { (lv_coord_t)(CX + r0 * sinf(a)), (lv_coord_t)(CY - r0 * cosf(a)) };
        s_tickPts[i][1] = { (lv_coord_t)(CX + r1 * sinf(a)), (lv_coord_t)(CY - r1 * cosf(a)) };
        lv_line_set_points(s_tick[i], s_tickPts[i], 2);
        lv_obj_set_style_line_color(s_tick[i], on ? s_look.accent : s_look.dim, 0);
        lv_obj_set_style_line_width(s_tick[i], on ? 6 : 3, 0);
        lv_obj_clear_flag(s_tick[i], LV_OBJ_FLAG_HIDDEN);
    }
    const float a = angleFor(s_sel);
    s_needlePts[0] = { (lv_coord_t)(CX + 150.0f * sinf(a)), (lv_coord_t)(CY - 150.0f * cosf(a)) };
    s_needlePts[1] = { (lv_coord_t)(CX + 168.0f * sinf(a)), (lv_coord_t)(CY - 168.0f * cosf(a)) };
    lv_line_set_points(s_needle, s_needlePts, 2);
}

void refresh() {
    if (!s_screen) return;
    lv_label_set_text(s_name, radio::name(s_sel));
    lv_label_set_text(s_genre, radio::genre(s_sel));
    placeTicks();
}

void timerCb(lv_timer_t *) {
    // The dial has rested on a station: tune to it.
    if (s_pending && nowMs() - s_turnedAt >= SETTLE_MS) {
        s_pending = false;
        if (s_playing) radio::tune(s_sel);
    }
    // Status line: say what is actually happening, not what was asked for.
    char buf[64];
    const radio::State st = radio::state();
    if (s_volShownAt && nowMs() - s_volShownAt < 1500) snprintf(buf, sizeof(buf), "Volume %d%%", s_volume);
    else if (s_pending && s_playing)    snprintf(buf, sizeof(buf), "Tuning...");
    else if (!s_playing)                snprintf(buf, sizeof(buf), "Stopped");
    else if (radio::current() != s_sel) snprintf(buf, sizeof(buf), "Tuning...");
    else                                snprintf(buf, sizeof(buf), "%s", radio::status());
    lv_label_set_text(s_status, buf);
    lv_obj_set_style_text_color(s_status,
        (s_volShownAt && nowMs() - s_volShownAt < 1500) ? s_look.main :
        st == radio::FAILED ? lv_color_hex(0xFF6A5A) : (st == radio::PLAYING && s_playing ? okColor() : offColor()), 0);

    // Level meter: nine bars, the middle one tallest, driven by the stream's loudness.
    const int lvl = (s_playing && radio::current() == s_sel) ? radio::level() : 0;
    for (int i = 0; i < 9; ++i) {
        const float shape = 1.0f - fabsf(i - 4) * 0.14f;
        int h = 4 + (int)(lvl * 0.46f * shape * (0.75f + 0.25f * ((i * 7 + (int)(nowMs() / 90)) % 5) / 4.0f));
        if (h > 52) h = 52;
        lv_obj_set_height(s_bar[i], h);
        lv_obj_set_y(s_bar[i], 392 - h);
        lv_obj_set_style_bg_color(s_bar[i], lvl > 0 ? s_look.accent : (s_look.themed ? s_look.dim : lv_color_hex(0x2A303B)), 0);
    }
    lv_label_set_text(s_hint, "Turn: volume   Push: next station");
}

lv_obj_t *mkLabel(const lv_font_t *f, lv_color_t c, int y, int w) {
    lv_obj_t *l = lv_label_create(s_screen);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

}  // namespace

namespace {
void loadLook() {
    s_look = app_look::get(&lv_font_montserrat_32, &lv_font_montserrat_18, &lv_font_montserrat_14,
        lv_color_hex(0x0B0D12), lv_color_hex(0x6A7384), lv_color_hex(0xF2F4F8), lv_color_hex(0x9AA3B5),
        lv_color_hex(0x4A5260), lv_color_hex(0xFFB020));
}
}  // namespace

void radioview::init() {
    radio::begin();
    s_volume = radio::savedVolume();
    radio::setVolume(s_volume, false);
    s_n = radio::count();
    s_sel = radio::savedIndex();

    loadLook();
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, s_look.bg, 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(s_screen, 0, 0);

    for (int i = 0; i < MAX_TICKS; ++i) {
        s_tick[i] = lv_line_create(s_screen);
        lv_obj_set_style_line_rounded(s_tick[i], true, 0);
    }
    s_needle = lv_line_create(s_screen);
    lv_obj_set_style_line_color(s_needle, s_look.accent, 0);
    lv_obj_set_style_line_width(s_needle, 4, 0);
    lv_obj_set_style_line_rounded(s_needle, true, 0);

    s_head   = mkLabel(s_look.fSmall, s_look.head, 96, 200);
    lv_label_set_text(s_head, "RADIO");
    s_name   = mkLabel(s_look.fBig, s_look.main, 140, 300);
    s_genre  = mkLabel(s_look.fMid, s_look.soft, 232, 300);
    s_status = mkLabel(s_look.fMid, offColor(), 276, 300);

    for (int i = 0; i < 9; ++i) {
        s_bar[i] = lv_obj_create(s_screen);
        lv_obj_remove_style_all(s_bar[i]);
        lv_obj_set_size(s_bar[i], 10, 4);
        lv_obj_set_pos(s_bar[i], CX - 9 * 14 / 2 + i * 14 + 2, 388);
        lv_obj_set_style_bg_opa(s_bar[i], LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_bar[i], 3, 0);
    }
    s_hint = mkLabel(s_look.fSmall, s_look.dim, 404, 200);

    refresh();
    s_timer = lv_timer_create(timerCb, 100, nullptr);
}

lv_obj_t *radioview::screen() { return s_screen; }

void radioview::onEnter() {
    app_look::attach_art(s_screen, &s_plate, &s_glass);
    s_n = radio::count();
    if (s_sel >= s_n) s_sel = 0;
    s_playing = true;                 // opening the radio means "play it"
    s_pending = false;
    refresh();
    radio::tune(s_sel);
}

void radioview::onExit() {
    app_look::release_art();
    s_playing = false;
    s_pending = false;
    radio::stop();
}

// Push: on to the next station, wrapping at the end. Always plays, so it also restarts a
// radio that had failed or been stopped.
void radioview::onPress() {
    if (s_n <= 0) return;
    s_sel = (s_sel + 1) % s_n;
    s_playing = true;
    s_pending = false;
    refresh();
    radio::tune(s_sel);
}

// Turn: volume, five points a click.
void radioview::onTurn(int delta) {
    if (delta == 0) return;
    s_volume += delta > 0 ? 5 : -5;
    if (s_volume < 0) s_volume = 0;
    if (s_volume > 100) s_volume = 100;
    radio::setVolume(s_volume, true);
    s_volShownAt = nowMs() ? nowMs() : 1;
}
