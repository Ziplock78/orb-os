#include "location_view.h"
#include "config.h"
#include "app_look.h"
#include "locmap.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>

// Provided by main.cpp (device) and sim_main.cpp (simulator).
extern bool host_location_info(double *lat, double *lon, bool *live, int *sats);
extern bool host_location_name(char *out, size_t n);

namespace {

constexpr int CX = SCREEN_W / 2, CY = SCREEN_H / 2;

lv_obj_t   *s_screen = nullptr;
lv_obj_t   *s_ring[3] = {};
lv_obj_t   *s_pulse = nullptr;
lv_obj_t   *s_lat = nullptr, *s_lon = nullptr, *s_place = nullptr, *s_src = nullptr, *s_hint = nullptr, *s_head = nullptr;
lv_obj_t   *s_cross[2] = {};
lv_obj_t   *s_cardinal[4] = {};
lv_point_t  s_crossPts[2][2];
lv_timer_t *s_timer = nullptr;
bool        s_dms = false;
uint32_t    s_phase = 0;
app_look::Look s_look;
lv_obj_t   *s_plate = nullptr, *s_glass = nullptr, *s_map = nullptr, *s_attr = nullptr;
bool        s_mapShown = false;

lv_color_t okColor()   { return s_look.themed ? s_look.accent : lv_color_hex(0x7CFC9A); }

void formatCoord(char *out, size_t n, double v, bool isLat) {
    const char hemi = isLat ? (v >= 0 ? 'N' : 'S') : (v >= 0 ? 'E' : 'W');
    const double a = fabs(v);
    if (!s_dms) { snprintf(out, n, "%.5f\xC2\xB0 %c", a, hemi); return; }
    int d = (int)a;
    double m = (a - d) * 60.0;
    int mi = (int)m;
    double s = (m - mi) * 60.0;
    snprintf(out, n, "%d\xC2\xB0 %02d' %04.1f\" %c", d, mi, s, hemi);
}

void refresh() {
    double lat = 0, lon = 0; bool live = false; int sats = 0;
    const bool have = host_location_info(&lat, &lon, &live, &sats);
    char b[64];
    if (!have) {
        lv_label_set_text(s_lat, "--");
        lv_label_set_text(s_lon, "--");
        lv_label_set_text(s_src, "NO LOCATION SET");
        lv_obj_set_style_text_color(s_src, lv_color_hex(0xFF6A5A), 0);
        lv_label_set_text(s_place, "Set one in Settings");
        return;
    }
    formatCoord(b, sizeof(b), lat, true);  lv_label_set_text(s_lat, b);
    formatCoord(b, sizeof(b), lon, false); lv_label_set_text(s_lon, b);
    if (live) {
        snprintf(b, sizeof(b), "GPS FIX  -  %d SATS", sats);
        lv_obj_set_style_text_color(s_src, okColor(), 0);
    } else {
        snprintf(b, sizeof(b), "SAVED LOCATION  -  NO GPS FIX");
        lv_obj_set_style_text_color(s_src, s_look.themed ? s_look.soft : lv_color_hex(0xFFB020), 0);
    }
    lv_label_set_text(s_src, b);
    char nm[64] = "";
    if (host_location_name(nm, sizeof(nm)) && nm[0]) lv_label_set_text(s_place, nm);
    else lv_label_set_text(s_place, "Home");
}

void showMap() {
    const bool ready = locmap::state() == locmap::READY;
    if (ready == s_mapShown) return;
    s_mapShown = ready;
    if (ready) {
        lv_img_set_src(s_map, locmap::image());
        lv_obj_clear_flag(s_map, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_attr, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_map, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_attr, LV_OBJ_FLAG_HIDDEN);
    }
    // Streets replace the range rings and crosshair; without a map they stay.
    for (int i = 0; i < 3; ++i) if (ready) lv_obj_add_flag(s_ring[i], LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(s_ring[i], LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < 2; ++i) if (ready) lv_obj_add_flag(s_cross[i], LV_OBJ_FLAG_HIDDEN); else lv_obj_clear_flag(s_cross[i], LV_OBJ_FLAG_HIDDEN);
}

void timerCb(lv_timer_t *) {
    showMap();
    // The pulse: a ring that grows from the pin and fades, once every two seconds.
    s_phase = (s_phase + 1) % 20;
    const int r = 10 + (int)(s_phase * 8);
    lv_obj_set_size(s_pulse, r * 2, r * 2);
    lv_obj_align(s_pulse, LV_ALIGN_TOP_LEFT, CX - r, CY - 28 - r);
    lv_obj_set_style_border_opa(s_pulse, (lv_opa_t)(200 - s_phase * 10), 0);
    if (s_phase == 0) refresh();           // the numbers can change when a fix arrives
    if (s_phase == 10) refresh();
}

lv_obj_t *mkLabel(const lv_font_t *f, lv_color_t c, int y, int w) {
    lv_obj_t *l = lv_label_create(s_screen);
    lv_obj_set_width(l, w);
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, c, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_align(l, LV_ALIGN_TOP_MID, 0, y);
    return l;
}

lv_obj_t *mkRing(int r, lv_color_t c, int w) {
    lv_obj_t *o = lv_obj_create(s_screen);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, r * 2, r * 2);
    lv_obj_set_pos(o, CX - r, CY - 28 - r);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(o, w, 0);
    lv_obj_set_style_border_color(o, c, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    return o;
}

}  // namespace

void locationview::init() {
    s_look = app_look::get(&lv_font_montserrat_32, &lv_font_montserrat_24, &lv_font_montserrat_14,
        lv_color_hex(0x070B0A), lv_color_hex(0x3F5A50), lv_color_hex(0xE8F5EF), lv_color_hex(0x7CFFC4),
        lv_color_hex(0x16322A), lv_color_hex(0x3DFFA0));
    const lv_color_t ringA = s_look.themed ? s_look.dim : lv_color_hex(0x16322A);
    const lv_color_t ringB = s_look.themed ? lv_color_mix(s_look.soft, s_look.bg, 150) : lv_color_hex(0x1B3F34);
    const lv_color_t ringC = s_look.themed ? lv_color_mix(s_look.soft, s_look.bg, 190) : lv_color_hex(0x225042);
    s_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_screen, s_look.bg, 0);
    lv_obj_set_style_bg_opa(s_screen, LV_OPA_COVER, 0);
    lv_obj_clear_flag(s_screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(s_screen, 0, 0);

    // The map-ish backdrop: three range rings and a crosshair, centred a little above middle so
    // the numbers have the lower half. Quiet green on near-black, like a GPS handheld.
    s_ring[0] = mkRing(170, ringA, 2);
    s_ring[1] = mkRing(112, ringB, 2);
    s_ring[2] = mkRing(54,  ringC, 2);
    s_pulse   = mkRing(10,  s_look.accent, 2);

    const int cy = CY - 28;
    s_crossPts[0][0] = { (lv_coord_t)(CX - 176), (lv_coord_t)cy }; s_crossPts[0][1] = { (lv_coord_t)(CX + 176), (lv_coord_t)cy };
    s_crossPts[1][0] = { (lv_coord_t)CX, (lv_coord_t)(cy - 176) }; s_crossPts[1][1] = { (lv_coord_t)CX, (lv_coord_t)(cy + 176) };
    for (int i = 0; i < 2; ++i) {
        s_cross[i] = lv_line_create(s_screen);
        lv_line_set_points(s_cross[i], s_crossPts[i], 2);
        lv_obj_set_style_line_color(s_cross[i], ringA, 0);
        lv_obj_set_style_line_width(s_cross[i], 1, 0);
    }
    const char *dir[4] = { "N", "E", "S", "W" };
    const int dx[4] = { 0, 150, 0, -150 }, dy[4] = { -150, 0, 150, 0 };
    for (int i = 0; i < 4; ++i) {
        if (i == 2) continue;                    // the S would sit under the place name
        s_cardinal[i] = lv_label_create(s_screen);
        lv_label_set_text(s_cardinal[i], dir[i]);
        lv_obj_set_style_text_font(s_cardinal[i], s_look.fSmall == &lv_font_montserrat_14 ? &lv_font_montserrat_16 : s_look.fSmall, 0);
        lv_obj_set_style_text_color(s_cardinal[i], i == 0 ? lv_color_hex(0xFF6A5A) : (s_look.themed ? s_look.soft : lv_color_hex(0x3A6A5A)), 0);
        lv_obj_align(s_cardinal[i], LV_ALIGN_TOP_LEFT, CX + dx[i] - 6, cy + dy[i] - 10);
    }

    // The street map sits under everything else once it has arrived.
    s_map = lv_img_create(s_screen);
    lv_obj_clear_flag(s_map, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_map, LV_OBJ_FLAG_HIDDEN);
    lv_obj_center(s_map);
    lv_obj_move_background(s_map);

    // The pin.
    lv_obj_t *pin = lv_obj_create(s_screen);
    lv_obj_remove_style_all(pin);
    lv_obj_set_size(pin, 16, 16);
    lv_obj_set_pos(pin, CX - 8, cy - 8);
    lv_obj_set_style_radius(pin, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(pin, s_look.accent, 0);
    lv_obj_set_style_bg_opa(pin, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(pin, 3, 0);
    lv_obj_set_style_border_color(pin, s_look.bg, 0);

    s_place = mkLabel(s_look.fMid, s_look.main, 262, 320);
    s_lat   = mkLabel(s_look.fBig, s_look.themed ? s_look.accent : lv_color_hex(0x7CFFC4), 302, 400);
    s_lon   = mkLabel(s_look.fBig, s_look.themed ? s_look.accent : lv_color_hex(0x7CFFC4), 342, 400);
    s_src   = mkLabel(s_look.fSmall, s_look.soft, 392, 340);
    s_hint  = mkLabel(s_look.fSmall, s_look.dim, 416, 200);
    lv_label_set_text(s_hint, "Push for degrees / minutes");
    s_attr = mkLabel(s_look.fSmall == &lv_font_montserrat_14 ? &lv_font_montserrat_12 : s_look.fSmall, s_look.dim, 54, 260);
    lv_label_set_text(s_attr, "\xC2\xA9 OpenStreetMap contributors");
    lv_obj_add_flag(s_attr, LV_OBJ_FLAG_HIDDEN);

    refresh();
    s_timer = lv_timer_create(timerCb, 100, nullptr);
    lv_timer_pause(s_timer);
}

lv_obj_t *locationview::screen() { return s_screen; }

void locationview::onEnter() {
    double la = 0, lo = 0; bool live = false; int sats = 0;
    if (host_location_info(&la, &lo, &live, &sats))
        locmap::request(la, lo, lv_color_to32(s_look.bg) & 0xFFFFFF, lv_color_to32(s_look.themed ? lv_color_mix(s_look.soft, s_look.bg, 200) : lv_color_hex(0x3A8A70)) & 0xFFFFFF);
    app_look::attach_art(s_screen, &s_plate, &s_glass); s_phase = 0; refresh(); if (s_timer) lv_timer_resume(s_timer); }
void locationview::onExit()  { app_look::release_art(); locmap::release(); s_mapShown = true; showMap(); if (s_timer) lv_timer_pause(s_timer); }

void locationview::onPress() {
    s_dms = !s_dms;
    lv_label_set_text(s_hint, s_dms ? "Push for decimal degrees" : "Push for degrees / minutes");
    refresh();
}
