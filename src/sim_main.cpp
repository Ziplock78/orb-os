// Native (Mac/Linux) LVGL simulator for The Orb OS.
// Runs the SAME LVGL UI (include/lv_conf.h + ui_boot) in an SDL2 window — no
// hardware, no Arduino_GFX. Only compiled for the `native` PlatformIO env.
//
//   pio run -e native            # build
//   pio run -e native -t exec    # build + run (or run .pio/build/native/program)
//
// Note: the real panel is a 466x466 *round* AMOLED; this square window shows the
// full buffer, so the corners (hidden on the device) are visible here.
#include <SDL.h>
#include <math.h>
#include <lvgl.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "config.h"
#include "burnin_orbit.h"   // the pixel orbit, shown in the window as on the glass
#include "radar_view.h"
#include "radar_sprite.h"   // radar_sprite_release() — Flight Tracker's onExit
#include "roads_sd.h"       // roads_sd::set_root() — this desktop build's stand-in for the SD card
#include "ui.h"
#include "route.h"
#include "weather.h"
#include "wx_radar.h"
#include "wx_radar_client.h"
#include "cloud_image.h"
#include "aircraft.h"
#include "clock_view.h"
#include "theme_audio.h"
#include "intel_view.h"
#include "ticker_view.h"
#include "ticker.h"
#include "app_shell.h"
#include "app_theme.h"
#include "theme_select.h"
#include "update_ui.h"   // --updateshot, below
#include "knob_help.h"  // --knobshot, below
#include "clock_wind.h"  // --windshot, below
#include "wind_notice.h"
#include "theme_style.h"   // per-theme app roster (apps()) + the scope's operational values (radar())
#include "settings_view.h"
#include "custom_boot_target.h"  // CUSTOM_BOOT_TARGET — set by whichever Launch Kit push (clock/splash/radar) ran last
#include "custom_apps.h"         // CUSTOM_APP_* — which apps a theme flash includes in the menu
#include "custom_radar.h"        // CUSTOM_HAS_RADAR — a Launch Kit push changes the Flight Tracker knob's behavior
#include "knob.h"           // consumed-input API (implemented by sim_knob.cpp on native)
#include "sim_knob.h"       // inject SDL events into the knob:: backend
#include "input_router.h"   // shared knob->app_shell routing (same as the device)
#include "native_http.h"
#include <ArduinoJson.h>
#include <string>

// ---- host_* stubs (sim only): Settings reads these at render time; the real
// definitions live in main.cpp, which isn't part of the native build. Fake,
// reasonable values so the Settings screen renders with real copy and layout.
//
// Location is the exception: host_set_location[_named]/host_locate_current/host_geocode
// hit the SAME real endpoints main.cpp does (ip-api.com for IP-locate, Open-Meteo's
// geocoding API for search), just without the reboot-to-apply the device uses — the sim
// applies immediately via sim_apply_home_location (re-centers the mock radar, re-fetches
// live weather + Intel). Recents are simple in-memory storage here (no NVS on desktop);
// Settings seeds it with a handful of cities (incl. Phoenix) on first run.
static void sim_apply_home_location(const char *name, double lat, double lon);   // defined below

int  host_get_brightness() { return 80; }
void host_set_brightness(int, bool) {}
void host_update_bright(bool) {}       // the device forces full brightness under an update notice
uint32_t host_get_idle_ms() { return 0; }
void host_set_idle_ms(uint32_t) {}
// The real orbit, minus NVS: Settings > Display > Pixel shift works the same as on the Orb.
bool host_get_orbit() { return burnin::enabled(); }
void host_set_orbit(bool on) { burnin::setEnabled(on); }
void host_set_location(double lat, double lon) { sim_apply_home_location("", lat, lon); }

namespace {
    struct SimRecent { char name[40]; double lat, lon; };
    constexpr int SIM_RECENTS_MAX = 8;
    SimRecent g_recents[SIM_RECENTS_MAX];
    int       g_recentCount = 0;
}

// Where the simulator pretends to be, for the Flight Tracker's location banner
// (THEME_CAPS 54). SIM_CITY overrides it, and SIM_CITY="" is how you check what a design
// does on an Orb that has never been told what its coordinates are called: the banner
// draws nothing at all rather than an empty plate.
bool host_location_name(char *out, size_t n) {
    if (!n) return false;
    const char *env = getenv("SIM_CITY");
    snprintf(out, n, "%s", env ? env : "Phoenix, Arizona");
    return out[0] != 0;
}

int host_recents_get(char names[][40], double *lats, double *lons, int maxN) {
    const int n = (g_recentCount < maxN) ? g_recentCount : maxN;
    for (int i = 0; i < n; ++i) {
        snprintf(names[i], 40, "%s", g_recents[i].name);
        lats[i] = g_recents[i].lat;
        lons[i] = g_recents[i].lon;
    }
    return n;
}

void host_recents_add(const char *name, double lat, double lon) {
    if (!name || !name[0]) return;
    const int n = (g_recentCount < SIM_RECENTS_MAX) ? g_recentCount + 1 : SIM_RECENTS_MAX;
    for (int i = n - 1; i > 0; --i) g_recents[i] = g_recents[i - 1];   // shift down, insert at front
    snprintf(g_recents[0].name, sizeof(g_recents[0].name), "%s", name);
    g_recents[0].lat = lat; g_recents[0].lon = lon;
    g_recentCount = n;
}

// Mirrors host_set_location_named() on the device: record in recents, then apply.
void host_set_location_named(const char *name, double lat, double lon) {
    host_recents_add(name, lat, lon);
    sim_apply_home_location(name, lat, lon);
}

// Approximate current location from the public IP (city-level) — same ip-api.com call
// and fields main.cpp's host_locate_current() uses. On-device this reboots to apply; the
// sim just applies directly and returns (no timezone-offset handling — the sim's clock
// is already a standalone mock, see the 1Hz loop below, so there's no TZ state to sync).
bool host_locate_current() {
    std::string body;
    if (!native_https_get("http://ip-api.com/json/?fields=status,message,city,region,lat,lon,offset",
                          ORB_USER_AGENT, body, 6000)) return false;
    JsonDocument doc;
    if (deserializeJson(doc, body)) return false;
    if (strcmp(doc["status"] | "", "success") != 0) return false;
    const double lat = doc["lat"] | 1000.0;
    const double lon = doc["lon"] | 1000.0;
    if (lat < -90 || lat > 90 || lon < -180 || lon > 180) return false;
    const char *city = doc["city"] | "";
    const char *region = doc["region"] | "";
    char nm[40] = "";
    if (city[0]) snprintf(nm, sizeof(nm), "%s%s%s", city, region[0] ? ", " : "", region);
    if (nm[0]) host_recents_add(nm, lat, lon);   // matches the device: recorded directly, not via _named
    sim_apply_home_location(nm[0] ? nm : "current location", lat, lon);
    return true;
}

// Free city search (Open-Meteo geocoding, no key) — same endpoint main.cpp's
// host_geocode() uses. Settings already debounces this to one blocking call per pause
// in typing (see settings_view.cpp's search_tick), so a synchronous curl fetch is fine.
int host_geocode(const char *query, char names[][40], double *lats, double *lons, int maxN) {
    if (!query || strlen(query) < 2) return 0;
    std::string q;
    for (const char *p = query; *p; ++p) q += (*p == ' ') ? std::string("%20") : std::string(1, *p);
    char url[256];
    snprintf(url, sizeof(url),
             "https://geocoding-api.open-meteo.com/v1/search?name=%s&count=%d&language=en&format=json",
             q.c_str(), maxN);
    std::string body;
    if (!native_https_get(url, ORB_USER_AGENT, body, 6000)) return 0;
    JsonDocument doc;
    if (deserializeJson(doc, body)) return 0;
    JsonArrayConst results = doc["results"].as<JsonArrayConst>();
    int n = 0;
    for (JsonObjectConst r : results) {
        if (n >= maxN) break;
        const char *name   = r["name"]   | "";
        const char *admin1 = r["admin1"] | "";
        const char *cc     = r["country_code"] | "";
        const char *sub    = admin1[0] ? admin1 : cc;
        snprintf(names[n], 40, "%s%s%s", name, sub[0] ? ", " : "", sub);
        lats[n] = r["latitude"]  | 1000.0;
        lons[n] = r["longitude"] | 1000.0;
        if (lats[n] <= 90 && lats[n] >= -90) n++;
    }
    return n;
}

int  host_get_volume() { return 70; }
void host_set_volume(int, bool) {}
static int s_simTickVol = 20, s_simChimeVol = 30;
int  host_tick_volume() { return s_simTickVol; }
void host_set_tick_volume(int v, bool) { s_simTickVol = v < 0 ? 0 : (v > 100 ? 100 : v); }
int  host_chime_volume() { return s_simChimeVol; }
void host_set_chime_volume(int v, bool) { s_simChimeVol = v < 0 ? 0 : (v > 100 ? 100 : v); }
bool host_sound_radar() { return true; }
void host_sound_set_radar(bool) {}
bool host_sound_chime() { return true; }
void host_sound_set_chime(bool) {}
void host_sound_preview_chime() {}
void host_sound_preview_beep() {}
int  host_chime_count() { return 1; }
const char *host_chime_name(int) { return "Westminster"; }
int  host_chime_index() { return 0; }
void host_chime_set(int) {}
void host_chime_preview(int) {}
void host_wifi_scan_start() {}
// A plausible scan, so --wifishot can photograph the network list with something in it.
// Deliberately includes a name too long for the dial: truncation is a layout decision and a
// decision nobody can see is one nobody has checked.
int host_wifi_scan_result(char names[][33], int8_t *rssi, bool *isOpen, int maxN) {
    static const char *FAKE[] = {
        "Brock Home", "BT-HUB-9F2A", "Pixel_4821",
        "VM-Superhub-Guest-Network-5G", "eduroam",
    };
    static const int8_t RSSI[] = { -42, -58, -67, -71, -80 };
    const int n = (int)(sizeof(FAKE) / sizeof(FAKE[0]));
    const int use = n < maxN ? n : maxN;
    for (int i = 0; i < use; ++i) {
        snprintf(names[i], 33, "%s", FAKE[i]);
        rssi[i] = RSSI[i];
        isOpen[i] = (i == 4);
    }
    return use;
}
void host_wifi_connect(const char *, const char *) {}
// No NVS and no radio here, so there is nothing to protect and nothing to commit. The
// device version is where the work is: see host_wifi_connect() in main.cpp.
void host_wifi_commit_credentials(const char *, const char *) {}
void host_wifi_restore_saved() {}
void host_wifi_forget_backup() {}
void host_wifi_saved_ssid(char *out, size_t n) { snprintf(out, n, "%s", ""); }
int  host_wifi_connect_status() { return 0; }
void host_wifi_connected_reboot() {}
void host_factory_reset() {}
bool host_wx_is_imperial() { return false; }
int  host_wx_units_mode() { return 0; }
void host_wx_units_set(int) {}
// Settings > Range. The real host persists to NVS and re-queries the feed; the sim just
// holds the value and re-renders, which is enough to exercise the menu and the scope.
static float s_simRangeKm = RANGE_KM_DEFAULT;
float host_get_range_km() { return s_simRangeKm; }
void  host_set_range_km(float km);   // defined below, once g_set/g_mockAcs are in scope
#include <vector>
#include <cmath>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SIM_W SCREEN_W   // 466
#define SIM_H SCREEN_H   // 466

static SDL_Window   *s_win = NULL;
static SDL_Renderer *s_ren = NULL;
static SDL_Texture  *s_tex = NULL;   // the 466x466 LVGL framebuffer

// Copy what is on screen into a file. Written once because there were three copies of it
// already and --newsshot would have made a fourth, which is three too many places for a
// pixel format to be wrong in only one of them.
static void sim_save_frame(const char *path) {
    if (!path || !s_ren) return;
    SDL_RenderClear(s_ren);
    SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
    int ow = 0, oh = 0;
    SDL_GetRendererOutputSize(s_ren, &ow, &oh);
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
    if (!surf) return;
    SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
    SDL_SaveBMP(surf, path);
    SDL_FreeSurface(surf);
    printf("[sim] saved %s\n", path);
}

// ---- Orb chrome (interactive only) --------------------------------------------
// The window shows the physical Orb render (sim/orb-frame.bmp) with the live UI
// composited into its round lens, plus a control strip with three buttons that
// drive the encoder. In headless --shot/--gif mode none of this runs: the window
// stays the bare 466x466 buffer so screenshot output is unchanged.
static const int   FRAME_W = 1478, FRAME_H = 1260;    // orb-frame.bmp native size
// Lens center/radius, as fractions of the FULL (uncropped) frame — calibrated once
// visually with SIM_CALIB and left alone; the crop below only changes what part of
// the photo is shown, not where the lens is within it.
static float F_CX = 0.496f, F_CY = 0.3455f, F_R = 0.158f;
// The photo itself isn't centered on the Orb (lots of dead space top/right), so crop
// to the object's actual bounding box (measured directly from the pixels: object
// spans x[369,1182] y[123,1209] of the 1478x1260 source) before displaying it. This
// re-centers the object — and with it the lens — in the window.
static const int CROP_X = 79, CROP_Y = 72, CROP_W = 1394, CROP_H = 1188;

static bool          g_composite = false;
static SDL_Texture  *s_frameTex  = NULL;
static int   g_winW = SIM_W, g_winH = SIM_H, g_frameH = SIM_H, g_barH = 0;
static float g_scx = 0, g_scy = 0, g_sr = 0;   // lens center/radius in logical coords
static int   g_mouseX = 0, g_mouseY = 0;
static bool  g_selectHeld = false;

struct SimButton { SDL_Rect rect; int action; const char *label; Uint32 flashUntil; };  // action: -1 left, +1 right, 0 select, 2 restart
static SimButton g_btns[4];
static int g_btnCount = 0;
static constexpr Uint32 BTN_FLASH_MS = 180;   // click feedback on any button, not just SELECT's hold-glow

// ---- tiny 5x7 bitmap font (uppercase letters used by the button labels) --------
// Each glyph is 7 rows of 5 bits (bit 4 = leftmost). Avoids any font-lib dependency.
struct Glyph { char c; uint8_t rows[7]; };
static const Glyph FONT5x7[] = {
    { ' ', { 0,0,0,0,0,0,0 } },
    { 'A', { 0x0E,0x11,0x11,0x1F,0x11,0x11,0x11 } },
    { 'C', { 0x0E,0x11,0x10,0x10,0x10,0x11,0x0E } },
    { 'E', { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F } },
    { 'F', { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x10 } },
    { 'G', { 0x0E,0x11,0x10,0x17,0x11,0x11,0x0E } },
    { 'H', { 0x11,0x11,0x11,0x1F,0x11,0x11,0x11 } },
    { 'I', { 0x1F,0x04,0x04,0x04,0x04,0x04,0x1F } },
    { 'L', { 0x10,0x10,0x10,0x10,0x10,0x10,0x1F } },
    { 'O', { 0x0E,0x11,0x11,0x11,0x11,0x11,0x0E } },
    { 'R', { 0x1E,0x11,0x11,0x1E,0x14,0x12,0x11 } },
    { 'S', { 0x0E,0x11,0x10,0x0E,0x01,0x11,0x0E } },
    { 'T', { 0x1F,0x04,0x04,0x04,0x04,0x04,0x04 } },
};
static const Glyph *glyph_for(char c) {
    for (const Glyph &g : FONT5x7) if (g.c == c) return &g;
    return &FONT5x7[0];   // space fallback for anything unmapped
}
static int text_width(const char *s, int sc) {
    int n = 0; for (const char *p = s; *p; ++p) n++;
    return n > 0 ? n * 6 * sc - sc : 0;   // 5px glyph + 1px gap, no trailing gap
}
// Largest integer scale (min 1) that keeps the label inside maxW — button labels used to
// be drawn at a fixed scale that only happened to fit when there were 3 of them; adding a
// 4th narrowed every button and the text started overflowing into its neighbor.
static int fit_scale(const char *s, int maxW) {
    for (int sc = 3; sc > 1; --sc) if (text_width(s, sc) <= maxW) return sc;
    return 1;
}
static void draw_text(int x, int y, const char *s, int sc, SDL_Color col) {
    SDL_SetRenderDrawColor(s_ren, col.r, col.g, col.b, col.a);
    int cx = x;
    for (const char *p = s; *p; ++p) {
        const Glyph *g = glyph_for(*p);
        for (int r = 0; r < 7; ++r)
            for (int b = 0; b < 5; ++b)
                if (g->rows[r] & (1 << (4 - b))) {
                    SDL_Rect px = { cx + b * sc, y + r * sc, sc, sc };
                    SDL_RenderFillRect(s_ren, &px);
                }
        cx += 6 * sc;
    }
}

// ---- burn-in orbit, as the glass shows it (interactive only) ----------------------------
// The Orb moves the picture where pixels reach the panel (display.cpp write_block). The
// simulator's equivalent is to show s_tex moved by the same offset, with black in the strip
// the move uncovered and the far edge cut off, which is exactly what the panel shows. The
// moved copy is rebuilt at the end of each frame (sdl_flush), never while a present is half
// drawn, so presenting it is only a texture swap. Headless capture modes never start the
// orbit, so their output is untouched.
static int          s_orbitX = 0, s_orbitY = 0;
static SDL_Texture *s_glassTex = NULL;   // s_tex as moved by the orbit

static void sim_rebuild_glass() {
    if (!s_orbitX && !s_orbitY) return;
    if (!s_glassTex) {
        s_glassTex = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET,
                                       SIM_W, SIM_H);
        if (!s_glassTex) { printf("[orbit] no render-target texture: %s\n", SDL_GetError()); return; }
    }
    Uint8 r, g, b, a;
    SDL_GetRenderDrawColor(s_ren, &r, &g, &b, &a);
    SDL_Texture *prev = SDL_GetRenderTarget(s_ren);
    SDL_SetRenderTarget(s_ren, s_glassTex);
    SDL_SetRenderDrawColor(s_ren, 0, 0, 0, 255);
    SDL_RenderClear(s_ren);
    SDL_Rect dst = { s_orbitX, s_orbitY, SIM_W, SIM_H };
    SDL_RenderCopy(s_ren, s_tex, NULL, &dst);
    SDL_SetRenderTarget(s_ren, prev);
    SDL_SetRenderDrawColor(s_ren, r, g, b, a);
}

// What the glass shows: the frame itself, or its moved copy while the orbit is off centre.
static SDL_Texture *sim_glass() { return ((s_orbitX || s_orbitY) && s_glassTex) ? s_glassTex : s_tex; }

// SIM_ORBITSHOT=<prefix>: one lap of the orbit, saved at the panel's own 466x466 pixels (not
// the window's, which is scaled and letterboxed). For each position NN it writes
//   <prefix>-NN.bmp        what the glass shows: the frame moved by the orbit
//   <prefix>-NN-frame.bmp  the same frame, unmoved
// so the two can be compared pixel for pixel, then quits. With SIM_ORBIT_MS=300, ten seconds.
static bool s_orbitShotDue  = false;
static int  s_orbitShots    = 0;
static bool s_orbitShotDone = false;   // the main loop stops when this goes true

static void sim_save_texture(SDL_Texture *tex, const char *path) {
    SDL_Texture *t = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET,
                                       SIM_W, SIM_H);
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, SIM_W, SIM_H, 32, SDL_PIXELFORMAT_ARGB8888);
    if (t && surf) {
        SDL_Texture *prev = SDL_GetRenderTarget(s_ren);
        SDL_SetRenderTarget(s_ren, t);
        SDL_RenderCopy(s_ren, tex, NULL, NULL);   // 1:1, no offset: exactly what tex holds
        SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
        SDL_SetRenderTarget(s_ren, prev);
        SDL_SaveBMP(surf, path);
        printf("[sim] saved %s\n", path);
    }
    if (surf) SDL_FreeSurface(surf);
    if (t) SDL_DestroyTexture(t);
}

static void sim_orbit_shot() {
    const char *prefix = getenv("SIM_ORBITSHOT");
    if (!prefix || !s_orbitShotDue || s_orbitShotDone) return;
    s_orbitShotDue = false;
    char path[300];
    snprintf(path, sizeof(path), "%s-%02d.bmp", prefix, burnin::position() + 1);
    sim_save_texture(sim_glass(), path);
    snprintf(path, sizeof(path), "%s-%02d-frame.bmp", prefix, burnin::position() + 1);
    sim_save_texture(s_tex, path);
    if (++s_orbitShots >= burnin::kSteps) s_orbitShotDone = true;
}

static void sim_set_orbit(int ox, int oy) {
    s_orbitShotDue = true;
    s_orbitX = ox & ~1;   // even, as on the Orb
    s_orbitY = oy & ~1;
    printf("[orbit] (%+d,%+d) position %d/%d\n", s_orbitX, s_orbitY,
           burnin::position() + 1, burnin::kSteps);
    lv_obj_t *scr = lv_scr_act();
    if (scr) lv_obj_invalidate(scr);   // the next flush rebuilds the moved copy and presents it
}

// LVGL -> SDL texture. Accumulate dirty areas; present here only in the bare
// (non-composite) path — the composite path presents once per loop instead.
static void sdl_flush(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *px) {
    const int w = area->x2 - area->x1 + 1;
    const int h = area->y2 - area->y1 + 1;
    SDL_Rect r = { area->x1, area->y1, w, h };
    SDL_UpdateTexture(s_tex, &r, px, w * (int)sizeof(lv_color_t));
    if (lv_disp_flush_is_last(drv)) { sim_rebuild_glass(); sim_orbit_shot(); }
    if (!g_composite && lv_disp_flush_is_last(drv)) {
        SDL_RenderClear(s_ren);
        SDL_RenderCopy(s_ren, sim_glass(), NULL, NULL);
        SDL_RenderPresent(s_ren);
    }
    lv_disp_flush_ready(drv);
}

// Mouse acts as the touch input device. In composite mode the screen is the round
// lens, so map window coords into the round display (only inside the circle).
static void sdl_mouse_read(lv_indev_drv_t *drv, lv_indev_data_t *data) {
    (void)drv;
    int x, y;
    Uint32 btn = SDL_GetMouseState(&x, &y);
    const bool down = (btn & SDL_BUTTON(SDL_BUTTON_LEFT)) != 0;
    if (g_composite) {
        const float dx = x - g_scx, dy = y - g_scy;
        if (sqrtf(dx * dx + dy * dy) <= g_sr && g_sr > 0) {
            data->point.x = (lv_coord_t)lroundf(233.0f + (dx / g_sr) * 233.0f);
            data->point.y = (lv_coord_t)lroundf(233.0f + (dy / g_sr) * 233.0f);
            data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
        } else {
            data->state = LV_INDEV_STATE_RELEASED;
        }
        return;
    }
    data->point.x = x;
    data->point.y = y;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

// Draw the live 466 framebuffer into the round lens, cropped to a circle. Maps
// the inscribed circle of the square buffer (what the device actually shows) onto
// the lens circle, so the hidden corners never appear.
static void render_screen_circle() {
    const int N = 128;
    SDL_Vertex verts[N + 1];
    int idx[N * 3];
    const SDL_Color white = { 255, 255, 255, 255 };
    verts[0].position = { g_scx, g_scy };
    verts[0].color = white;
    verts[0].tex_coord = { 0.5f, 0.5f };
    for (int i = 0; i < N; ++i) {
        const float a = (float)i / N * 2.0f * (float)M_PI;
        const float ca = cosf(a), sa = sinf(a);
        verts[1 + i].position  = { g_scx + g_sr * ca, g_scy + g_sr * sa };
        verts[1 + i].color     = white;
        verts[1 + i].tex_coord = { 0.5f + 0.5f * ca, 0.5f + 0.5f * sa };
    }
    for (int i = 0; i < N; ++i) { idx[i*3] = 0; idx[i*3+1] = 1 + i; idx[i*3+2] = 1 + ((i + 1) % N); }
    SDL_RenderGeometry(s_ren, sim_glass(), verts, N + 1, idx, N * 3);
}

static void render_buttons(Uint32 now) {
    for (int i = 0; i < g_btnCount; ++i) {
        SimButton &b = g_btns[i];
        const bool hover  = g_mouseX >= b.rect.x && g_mouseX < b.rect.x + b.rect.w &&
                            g_mouseY >= b.rect.y && g_mouseY < b.rect.y + b.rect.h;
        // SELECT glows for as long as it's actually held (mirrors the real knob); the
        // other three are momentary actions, so they get a brief flash on click instead —
        // same highlight color, just timed rather than tied to a held/released state.
        const bool active = (b.action == 0 && g_selectHeld) || (int32_t)(now - b.flashUntil) < 0;
        if (active)     SDL_SetRenderDrawColor(s_ren, 0xC2, 0x41, 0x0C, 255);
        else if (hover) SDL_SetRenderDrawColor(s_ren, 0x3a, 0x34, 0x30, 255);
        else            SDL_SetRenderDrawColor(s_ren, 0x22, 0x1f, 0x1c, 255);
        SDL_RenderFillRect(s_ren, &b.rect);
        if (active) SDL_SetRenderDrawColor(s_ren, 0xFF, 0xB3, 0x66, 255);   // warm border to match the fill
        else        SDL_SetRenderDrawColor(s_ren, 0x50, 0x4a, 0x44, 255);
        SDL_RenderDrawRect(s_ren, &b.rect);

        const int innerPad = 10;
        const int sc = fit_scale(b.label, b.rect.w - innerPad * 2);
        const int tw = text_width(b.label, sc), th = 7 * sc;
        SDL_Color lc = { 0xEE, 0xE6, 0xD3, 255 };
        if (active) { lc.r = 0xFF; lc.g = 0xF3; lc.b = 0xE6; }
        // Clip to the button's own rect: a safety net so a label can never bleed into its
        // neighbor even under future relayouts, not just a one-time fit at today's sizes.
        SDL_RenderSetClipRect(s_ren, &b.rect);
        draw_text(b.rect.x + (b.rect.w - tw) / 2, b.rect.y + (b.rect.h - th) / 2, b.label, sc, lc);
        SDL_RenderSetClipRect(s_ren, nullptr);
    }
}

static void present_composite(Uint32 now) {
    SDL_SetRenderDrawColor(s_ren, 0x15, 0x15, 0x17, 255);
    SDL_RenderClear(s_ren);
    SDL_Rect src = { CROP_X, CROP_Y, CROP_W, CROP_H };
    SDL_Rect fr  = { 0, 0, g_winW, g_frameH };
    SDL_RenderCopy(s_ren, s_frameTex, &src, &fr);
    render_screen_circle();
    if (getenv("SIM_CALIB")) {   // trace the live-screen edge in green to check it lands on the lens bezel
        SDL_SetRenderDrawColor(s_ren, 0, 255, 0, 255);
        SDL_Point ring[181];
        for (int i = 0; i <= 180; ++i) { float a = i / 180.0f * 2.0f * (float)M_PI; ring[i] = { (int)lroundf(g_scx + g_sr * cosf(a)), (int)lroundf(g_scy + g_sr * sinf(a)) }; }
        SDL_RenderDrawLines(s_ren, ring, 181);
    }
    SDL_SetRenderDrawColor(s_ren, 0x2a, 0x27, 0x24, 255);
    SDL_Rect divider = { 0, g_frameH, g_winW, 1 };
    SDL_RenderFillRect(s_ren, &divider);
    render_buttons(now);
    SDL_RenderPresent(s_ren);
}

// Load the frame image and lay out the three control buttons. Sets g_composite
// true on success; on failure the sim falls back to the bare screen.
static void setup_chrome() {
    const char *envF = getenv("SIM_FRAME");
    SDL_Surface *fs = SDL_LoadBMP(envF && *envF ? envF : "sim/orb-frame.bmp");
    if (fs) { s_frameTex = SDL_CreateTextureFromSurface(s_ren, fs); SDL_FreeSurface(fs); }
    if (!s_frameTex) { printf("[sim] frame image sim/orb-frame.bmp not found; using bare screen.\n"); g_composite = false; return; }
    // Short labels on purpose: at 4-across, "SCROLL LEFT"/"SCROLL RIGHT" no longer fit
    // their button without shrinking the font past legibility (see fit_scale()).
    const struct { const char *label; int action; } defs[4] =
        { { "LEFT", -1 }, { "SELECT", 0 }, { "RIGHT", +1 }, { "RESTART", 2 } };
    const int pad = 18, gap = 14, bh = 54;
    const int by = g_frameH + (g_barH - bh) / 2;
    const int bw = (g_winW - pad * 2 - gap * 3) / 4;
    for (int i = 0; i < 4; ++i) {
        g_btns[i].rect = { pad + i * (bw + gap), by, bw, bh };
        g_btns[i].action = defs[i].action;
        g_btns[i].label = defs[i].label;
    }
    g_btnCount = 4;
    g_composite = true;
}

// ---- mock ADS-B data (sim only): 6 aircraft near Dénia that drift along track --
static std::vector<Aircraft> g_mockAcs;
static std::vector<Aircraft> g_mockInit;
static RadarSettings g_set;

// Home location for the whole simulator. The mock aircraft, the scope centre, and the live
// weather/intel/cloud fetches all key off this.
//
// The simulator's own, and no longer config.h's HOME_LAT_DEFAULT, which is now a 0,0
// placeholder the device never draws: on hardware a real location always arrives from the
// network or from Settings, and there is neither an NVS nor an IP worth looking up on a
// desktop. So the desktop picks somewhere and says which. Phoenix, because that is where
// the hardware being compared against sits; ORBLAT/ORBLON below move it for one run, which
// is how the weather map gets tested from a city that actually has weather.
//
// This used to read CUSTOM_RADAR_HOME_LAT/LON when a push had pinned them, mirroring the
// same override in main.cpp's loadSettings(); both are gone, because where an Orb is
// standing belongs to whoever owns it rather than to whoever drew its face.
static constexpr double SIM_HOME_LAT =   33.4484;
static constexpr double SIM_HOME_LON = -112.0740;

static Aircraft mk(const char *call, const char *hex, double distKm, double brgDeg,
                   float altFt, float track, float gsKt, int sq) {
    Aircraft a;
    a.flight = call;
    a.hex = hex;
    const double br = brgDeg * M_PI / 180.0;
    const double latR = SIM_HOME_LAT * M_PI / 180.0;
    a.lat = SIM_HOME_LAT + (distKm * cos(br)) / 111.0;
    a.lon = SIM_HOME_LON + (distKm * sin(br)) / (111.0 * cos(latR));
    a.altBaro = altFt;
    a.onGround = false;
    a.track = track;
    a.gs = gsKt;
    a.squawk = sq;
    return a;
}

static void sim_range_cb(float km) { g_set.rangeKm = km; radar::update(g_mockAcs, g_set); }

// Settings > Range, sim side. Mirrors the device's onRangeChange() minus the NVS write
// and the feed re-query, neither of which the simulator has.
void host_set_range_km(float km) { s_simRangeKm = km; sim_range_cb(km); }

static void mock_init() {
    // This desktop build's stand-in for the microSD card — a plain folder next
    // to the repo, same "/roads/r{lat}_{lon}.bin" tile layout tools/gen_road_tiles.py
    // writes for the real card, so the simulator and the Orb behave identically.
    roads_sd::set_root("sim/sdcard");
    // ORBLAT / ORBLON put the simulator somewhere else for one run:
    //
    //   ORBLAT=27.95 ORBLON=-82.46 .pio/build/native/program --wxshot out
    //
    // Added because the weather radar cannot be checked from a place with no weather. The
    // owner's Orb sits in Phoenix, which in August is reliably clear, so "does the
    // precipitation draw, animate and tell heavy from light" was untestable on the only
    // hardware there is. RainViewer is global and the simulator fetches the same tiles the
    // device does, so pointing it at a storm answers the question honestly.
    g_set.homeLat = SIM_HOME_LAT;
    g_set.homeLon = SIM_HOME_LON;
    if (const char *e = getenv("ORBLAT")) g_set.homeLat = atof(e);
    if (const char *e = getenv("ORBLON")) g_set.homeLon = atof(e);
    if (getenv("ORBLAT") || getenv("ORBLON"))
        printf("[sim] home overridden to %.4f, %.4f\n", g_set.homeLat, g_set.homeLon);
    // Range and aircraft cap from the ACTIVE THEME, the same two fields and the same
    // sentinels main.cpp's applyThemeSettings() reads, rather than from the macros a push
    // used to weld in. theme_select::init() has already run in main() by the time mock_init
    // is called, so radar() here is the card's, not the seed defaults'. Without this the
    // simulator would answer a question about the design in front of it using values from
    // whichever design was compiled last, which is the whole fault being removed.
    const theme_style::Radar &trs = theme_style::radar();
    g_set.rangeKm = (trs.rangeKm > 0.0f) ? trs.rangeKm : (float)RANGE_KM_DEFAULT;
    if (trs.maxAircraft > 0)
        radar::setMaxOnScreen(trs.maxAircraft > ADSB_MAX_AIRCRAFT ? ADSB_MAX_AIRCRAFT
                                                                 : trs.maxAircraft);
    g_set.rotationDeg = 0.0;
    g_mockAcs.clear();
    // in-range (< 50 km)
    g_mockAcs.push_back(mk("RESCUE51", "306006",  3.0, 170.0,  1200,  20,  42, 7700));
    g_mockAcs.push_back(mk("IBE3174",  "301001",  5.0,  60.0,  6200, 250, 286, 4655));
    g_mockAcs.push_back(mk("EC-ABC",   "305005",  7.0, 200.0,  2800,  70,  96, 7000));
    g_mockAcs.push_back(mk("VLG28PK",  "303003",  8.0,   0.0, 34000, 180, 448, 1000));
    g_mockAcs.push_back(mk("RYR4521",  "302002", 11.0, 135.0, 11025, 225, 412, 3421));
    // out of range (> 50 km) -> shown as rim arrows pointing their way
    g_mockAcs.push_back(mk("AFR1234",  "401001", 55.0,  30.0, 37000, 210, 470, 1000));
    g_mockAcs.push_back(mk("DLH88X",   "402002", 62.0, 300.0, 39000, 120, 455, 2000));
    g_mockAcs.push_back(mk("BAW777",   "403003", 75.0, 200.0, 41000,  20, 480, 3000));
    g_mockAcs.push_back(mk("UAE9",     "404004", 90.0, 110.0, 38000, 290, 490, 4000));
    // The active theme's centre dead zone, matching main.cpp: a pixel radius on the glass
    // becomes a km radius against the live range, so it clears the same centre artwork
    // whatever the range is. Applied to the mock set itself rather than per frame, so
    // mock_step()'s respawn can't put traffic back inside it. Same flat dLat/dLon distance
    // mock_step already uses. Was CUSTOM_RADAR_DEADZONE_PX; now deadZonePx off the card.
    if (trs.deadZonePx > 0) {
        const int    dzPx = trs.deadZonePx > RADAR_R_OUTER_PX ? RADAR_R_OUTER_PX : trs.deadZonePx;
        const double dzKm = ((double)dzPx / (double)RADAR_R_OUTER_PX) * g_set.rangeKm;
        const double latR = SIM_HOME_LAT * M_PI / 180.0;
        std::vector<Aircraft> kept;
        for (const Aircraft &a : g_mockAcs) {
            const double dLat = (a.lat - SIM_HOME_LAT) * 111.0;
            const double dLon = (a.lon - SIM_HOME_LON) * 111.0 * cos(latR);
            if (sqrt(dLat * dLat + dLon * dLon) >= dzKm) kept.push_back(a);
        }
        g_mockAcs.swap(kept);
    }
    g_mockInit = g_mockAcs;
}

static void mock_step(double dt) {
    const double latR = SIM_HOME_LAT * M_PI / 180.0;
    for (size_t i = 0; i < g_mockAcs.size(); ++i) {
        Aircraft &a = g_mockAcs[i];
        const double stepKm = (double)a.gs * 1.852 * (dt / 3600.0);   // kt -> km in dt s
        const double br = a.track * M_PI / 180.0;
        a.lat += (stepKm * cos(br)) / 111.0;
        a.lon += (stepKm * sin(br)) / (111.0 * cos(a.lat * M_PI / 180.0));
        const double dLat = (a.lat - SIM_HOME_LAT) * 111.0;
        const double dLon = (a.lon - SIM_HOME_LON) * 111.0 * cos(latR);
        if (sqrt(dLat * dLat + dLon * dLon) > RANGE_KM_DEFAULT * 1.04) {
            a.lat = g_mockInit[i].lat;     // respawn so the scene stays populated
            a.lon = g_mockInit[i].lon;
        }
    }
}

// Real RainViewer fetch (same pipeline the device uses, see wx_radar_client.cpp) for
// (lat,lon) into the wx_radar frame buffers. zoomTier 0 = 50mi, matching the app's
// default on-enter tier. The device spreads this over several adsb_task cycles to
// dodge its own heap pressure; the desktop build just does it all up front.
static uint32_t g_wxGen = 0;
static void sim_refresh_weather(double lat, double lon) {
    // Per wx_radar_fetch_frame()'s contract: -1 means retry the WHOLE cycle (a fresh
    // generation), not just skip that slot — a single flaky tile shouldn't blank the rest.
    for (int attempt = 0; attempt < 3; ++attempt) {
        ++g_wxGen;
        printf("[sim] fetching live weather radar for %.4f, %.4f (gen %u, attempt %d)...\n",
               lat, lon, g_wxGen, attempt + 1);
        int ok = 0;
        bool retry = false;
        for (int slot = 0; slot < WX_RADAR_FRAMES; ++slot) {
            const int r = wx_radar_fetch_frame(lat, lon, 0, g_wxGen, slot);
            if (r == 1) ++ok;
            else if (r == 0) break;              // fewer frames available than expected — done
            else { retry = true; break; }         // -1: fetch/decode error
        }
        printf("[sim] weather radar: %d/%d frames fetched\n", ok, WX_RADAR_FRAMES);
        if (!retry) break;
    }
}

// Fired when Settings' recents/search list is tapped (host_set_location_named) — moves
// the mock radar's home, and re-fetches live weather for the new spot.
static void sim_apply_home_location(const char *name, double lat, double lon) {
    g_set.homeLat = lat; g_set.homeLon = lon;
    radar::update(g_mockAcs, g_set);
    printf("[sim] location set: %s (%.4f, %.4f)\n", (name && name[0]) ? name : "(unnamed)", lat, lon);
    sim_refresh_weather(lat, lon);
}

// Register the real app lineup for interactive use, in the SAME order as the device
// (main.cpp setup()) so app indices line up: Clock(0), Flight Tracker(1), Weather
// Radar(2), Intel(3), Surveillance(4), Settings(5). Surveillance needs SD card
// hardware this desktop build doesn't have, so it gets a plain placeholder screen
// for now (Phase 3 will bring it in via the host_* stub pattern).
static void sim_register_apps(lv_obj_t *radarScreen) {
    clockview::init();
    settingsview::init();
    lv_obj_t *survScreen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(survScreen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(survScreen, LV_OPA_COVER, 0);

    // Same lineup + same hidden-app subset as the device (custom_apps.h): every app
    // is registered so indices line up, but the ones a theme flash turns off are
    // skipped when the knob cycles the menu.
    app_shell::add(clockview::screen(), theme_style::names().clock, nullptr, nullptr, false, clockview::onEnter, clockview::onExit, !theme_style::apps().clock);   // the clock answers neither a turn nor a press; it does take and give back its canvas
    // Exact same knob state machine as the device (main.cpp) — both wire the
    // shared radar::knob* handlers, so the simulator and Orb behave identically:
    // default view (knob released, a turn opens the switcher), push to enter
    // selection mode (turn cycles aircraft), push again or wait 5s to drop back.
    app_shell::add(radarScreen, theme_style::names().flight,
                   radar::knobPress,                              // onPress
                   radar::knobTurn,                               // onTurn (only while captured)
                   false,                                         // start uncaptured (default view)
                   []() { ui_show_view(0); radar::knobEnter(); }, // onEnter: show scope, then land in default view
                   radar::knobExit,                               // onExit: free style + reset selection
                   !theme_style::apps().flight);
#if !APPS_LAUNCH_ONE
    app_shell::add(radarScreen, theme_style::names().weather,
                   []() { static bool fc = false; fc = !fc; ui_set_weather_forecast(fc); },  // push toggles WX/forecast
                   nullptr, false, []() { wx_map_prepare(g_set.homeLat, g_set.homeLon, 0); ui_weather_art_attach(); ui_show_view(1); }, nullptr, !theme_style::apps().weather);
    app_shell::add(survScreen,  theme_style::names().surveillance, nullptr, nullptr, false, nullptr, nullptr, !theme_style::apps().surveillance);
#else
    (void)survScreen;   // built above; not on launch one's roster (CUT-01)
#endif
    // init() FIRST, and this is not a style preference.
    //
    // screen() returns null until init() has built it, and add() quietly rejects a null
    // screen. So this call did nothing at all: the simulator's menu had five apps, News was
    // not among them, and every app after it moved up one — which broke the exact invariant
    // the comment below claims to protect, since selectApp(APP_INTEL) landed on Settings.
    // Nothing failed, nothing logged, and the screen simply could not be reached in the
    // simulator. Found by driving the knob to it and photographing Settings instead.
    intelview::init();
    // Fetch once, synchronously, the way the location app's own sim path does: the device
    // does this from its network task, which the simulator has no equivalent of, and a
    // headless screenshot of an empty screen would tell nobody anything.
    if (intelview::fetchStep()) intelview::onHeadlinesReady();
    app_shell::add(intelview::screen(), theme_style::names().headlines,
                   intelview::onPress, intelview::onTurn, false, intelview::onEnter, intelview::onExit, !theme_style::apps().headlines);
    // The Stock Ticker, between News and Settings, matching main.cpp. Fetched once here for
    // the same reason News is: the device does this from a network task the simulator has
    // no equivalent of, and a headless screenshot of an empty screen tells nobody anything.
#if !APPS_LAUNCH_ONE
    tickerview::init();
    if (ticker_fetch_step()) tickerview::onQuotesReady();
    app_shell::add(tickerview::screen(), theme_style::names().ticker,
                   tickerview::onPress, tickerview::onTurn, false,
                   tickerview::onEnter, tickerview::onExit, !theme_style::apps().ticker);
#endif
    // After the Ticker, matching main.cpp. The selftests below address apps by index, so the
    // two lineups have to stay in the same order or the simulator stops standing in for the
    // device at exactly the moment someone is using it to check one.
    app_shell::add(settingsview::screen(), theme_style::names().settings,
                   settingsview::onPress, settingsview::onTurn, true, settingsview::onEnter, settingsview::onExit, false);
    app_shell::verifySlots(settingsview::screen());   // same check the device runs, same reason
    app_shell::begin();   // start on Clock (index 0), matching the device
}

// ---- restart: emulate a hardware reboot (holding the encoder's Select for 8s) -----
// Native has no ESP.restart(); the truest equivalent is a full process re-exec — every
// static resets and the boot splash replays, exactly like power-cycling the real device.
// This is also what a genuine 8s hold fires in the main loop below (knob::takeLongPress()
// was already being polled and discarded there) — the RESTART button just skips the wait.
static int    s_argc = 0;
static char **s_argv = nullptr;

static void sim_restart() {
    printf("[sim] restarting...\n");
    fflush(stdout);
    // lv_refr_now() (called by whoever triggered this, e.g. the theme-restart notice)
    // only updates LVGL's own texture — in composite mode that never reaches the screen
    // until the next present_composite(), which was never going to happen once we exec.
    // Present once more here so whatever notice is on screen right now is actually seen,
    // then hold it briefly — same idea as the device's delay(700) before ESP.restart().
    if (g_composite) { present_composite(SDL_GetTicks()); SDL_Delay(700); }
    SDL_Quit();
    execvp(s_argv[0], s_argv);
    perror("[sim] execvp failed, exiting instead");
    exit(1);
}

// ---- "updating" overlay -------------------------------------------------------------
// Shown while scripts/sim_dev.sh is rebuilding in the background, so the window stays up
// and visibly paused through a rebuild instead of disappearing for the whole compile.
// Polled via a plain stat() on a sentinel file rather than any IPC — sim_dev.sh touches/
// removes /tmp/orb_sim_updating around each `pio run -e native` it runs.
static const char *UPDATING_FLAG = "/tmp/orb_sim_updating";
static lv_obj_t   *s_updatingOverlay = nullptr;

static void build_updating_overlay() {
    s_updatingOverlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(s_updatingOverlay);
    lv_obj_set_size(s_updatingOverlay, SIM_W, SIM_H);
    lv_obj_center(s_updatingOverlay);
    lv_obj_set_style_bg_color(s_updatingOverlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s_updatingOverlay, LV_OPA_70, 0);
    lv_obj_clear_flag(s_updatingOverlay, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *lbl = lv_label_create(s_updatingOverlay);
    lv_label_set_text(lbl, "Updating...");
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_28, 0);
    lv_obj_center(lbl);
    lv_obj_add_flag(s_updatingOverlay, LV_OBJ_FLAG_HIDDEN);
}

static void poll_updating_overlay(uint32_t now) {
    static uint32_t lastCheck = 0;
    if (now - lastCheck < 250) return;   // 4x/sec is plenty responsive without stat()-ing every frame
    lastCheck = now;
    if (!s_updatingOverlay) return;
    struct stat st;
    if (stat(UPDATING_FLAG, &st) == 0) lv_obj_clear_flag(s_updatingOverlay, LV_OBJ_FLAG_HIDDEN);
    else                               lv_obj_add_flag(s_updatingOverlay, LV_OBJ_FLAG_HIDDEN);
}

int main(int argc, char **argv) {
    s_argc = argc; s_argv = argv;   // kept for sim_restart()'s execvp()
    app_theme::setRestartHook(sim_restart);   // app_theme::set() calls this on native instead of ESP.restart()
    app_theme::init();                        // load the theme saved by a previous sim_restart() (see app_theme.cpp)
    printf("[sim] app theme: %s\n", app_theme::name(app_theme::get()));
    theme_select::setRestartHook(sim_restart);   // theme_select::set() calls this on native instead of ESP.restart()
    theme_select::init();                        // load the slug saved by a previous sim_restart() (see theme_select.cpp)
    printf("[sim] theme slug: %s\n", theme_select::activeSlug()[0] ? theme_select::activeSlug() : "(none)");

    setvbuf(stdout, NULL, _IOLBF, 0);  // line-buffered: logs appear even when piped to a file
    if (getenv("BIGTEXT")) {           // BIGTEXT=1 ./program — preview the large-text mode
        ui_set_large_text(true);
        radar::setLargeText(true);
    }
    const char *shotPath = (argc >= 3 && strcmp(argv[1], "--shot") == 0) ? argv[2] : NULL;
    const char *gifPath  = (argc >= 3 && strcmp(argv[1], "--gif")  == 0) ? argv[2] : NULL;
    // --themeshot captures what the DEVICE actually renders: the real app lineup, the
    // active SD theme, no stock-skin override. The older --shot path deliberately forces
    // THEME_AVIATOR/ORB/MILITARY to document the stock looks, which makes it useless for
    // checking a custom design — it renders roads and an "AVIATOR" label no matter what
    // is on the card. Without this, verifying a theme meant photographing the hardware.
    const char *themeShot = (argc >= 3 && strcmp(argv[1], "--themeshot") == 0) ? argv[2] : NULL;
    // --updateshot captures the system update overlay, which has no other way to be looked
    // at: on hardware it appears only in the seconds before esptool takes the processor, and
    // the whole point of it is to be readable at a glance by someone who is worried. Three
    // labels at fixed offsets is exactly the layout that quietly overlaps when one of them
    // gains a line, and this screen has no second chance to be wrong.
    const char *updateShot = (argc >= 3 && strcmp(argv[1], "--updateshot") == 0) ? argv[2] : NULL;
    // The "Ready" notice, for the same reason: it exists for a few seconds on real
    // hardware after an update and there is no other way to look at it.
    const char *readyShot  = (argc >= 3 && strcmp(argv[1], "--readyshot")  == 0) ? argv[2] : NULL;
    // --knobshot <prefix>: the "one knob, three moves" panel, driven the way a person
    // reaches it rather than painted directly. Two frames, because the thing under test is
    // not the layout on its own: <prefix>-shown.bmp after a press on the clock, which is
    // the dead input that raises it, and <prefix>-gone.bmp after a second press, which is
    // the way out. Painting the panel by hand would photograph a layout while proving
    // nothing about the wiring, and the wiring is the whole feature.
    const char *knobShot   = (argc >= 3 && strcmp(argv[1], "--knobshot")   == 0) ? argv[2] : NULL;
    const char *rockShot   = (argc >= 3 && strcmp(argv[1], "--rockshot")   == 0) ? argv[2] : NULL;
    // --windshot <prefix>: the wound-down clock and its wind gauge. On hardware this state
    // is reached by waiting out a theme's whole mainspring, which is a day or two, so there
    // is no other way to look at the screen at all. Three frames: the panel as it appears,
    // the gauge part way round, and what is left after the fifth turn lands.
    const char *windShot   = (argc >= 3 && strcmp(argv[1], "--windshot")   == 0) ? argv[2] : NULL;
    // --wifishot <prefix>: the first-boot WiFi choice and the phone screen behind it.
    //
    // Same reason as the three above — on hardware these exist only on a device with no
    // saved network, and the only way to reach that state is to wipe a working Orb's WiFi,
    // which is not something to do to somebody's device to look at a layout. This screen in
    // particular has to be checkable without that: it is the first thing a stranger ever
    // sees, five lines in a circle, and the whole of CUT-03 was a screen nobody had reached.
    const char *wifiShot   = (argc >= 3 && strcmp(argv[1], "--wifishot")   == 0) ? argv[2] : NULL;
    // The bake screen, for the same reason as the two above: on hardware it exists only for
    // the fifteen seconds after picking a theme, and it is three labels at fixed offsets,
    // which is exactly the layout that quietly overlaps when one of them gains a line.
    const char *bakeShot   = (argc >= 3 && strcmp(argv[1], "--bakeshot")   == 0) ? argv[2] : NULL;
    // --wxshot <prefix> opens the weather map and captures it, twice, a moment apart. Two
    // frames because the thing being checked is that the sweep is THERE and MOVING: one
    // picture cannot tell a turning sweep from a stuck one.
    const char *wxShot     = (argc >= 3 && strcmp(argv[1], "--wxshot")     == 0) ? argv[2] : NULL;
    // --newsshot <prefix> drives the News screen the way a person does and captures both
    // halves of it: <prefix>-list.bmp with the knob turned twice (so the selection is on the
    // third headline and the two above it are dimmed) and <prefix>-brief.bmp after a press.
    // Neither state can be photographed any other way — the selection marks fade after six
    // seconds of stillness, and the briefing needs a real answer from the gateway to have
    // anything in it. This makes the same two round trips the Orb makes.
    const char *newsShot   = (argc >= 3 && strcmp(argv[1], "--newsshot")   == 0) ? argv[2] : NULL;
    // --settingsshot <prefix> walks the Settings wheel to the bottom of the list and
    // captures it. The bug this exists for only appears at the far end of a long list, and
    // it appears there because rows more than a quarter turn away were CLAMPED onto the top
    // of the dial instead of being dropped, so five of them drew on the same pixel.
    const char *setShot    = (argc >= 3 && strcmp(argv[1], "--settingsshot") == 0) ? argv[2] : NULL;
    // --newsshot is headless but drives the KNOB, so it needs the full app lineup that only
    // interactive mode registers. It is the one capture that walks the shell rather than
    // putting a single screen up directly.
    const bool  interactive = !shotPath && !gifPath && !updateShot && !readyShot && !bakeShot && !wifiShot && !knobShot && !windShot && !rockShot;
    (void)wxShot;   // live knob/app-shell only outside headless capture
    (void)setShot;

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");   // smooth up/downscale (both the
                                                              // frame photo and the live LVGL
                                                              // circle) instead of blocky nearest
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        printf("[sim] SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    int reqW = SIM_W, reqH = SIM_H;
    if (interactive) {   // size the window to the (cropped, centered) Orb render + control strip.
        // Cap at 620px tall: the live screen is a fixed 466x466 buffer, and blowing the window
        // up much bigger than that just magnifies it for no gain (and, pre-linear-filter, is what
        // made the clock face look pixelated).
        const float scale = fminf(1.0f, 620.0f / (float)CROP_H);
        g_winW   = (int)lroundf(CROP_W * scale);
        g_frameH = (int)lroundf(CROP_H * scale);
        g_barH   = 92;
        g_winH   = g_frameH + g_barH;
        // Lens position is calibrated against the FULL frame (F_CX/F_CY/F_R); translate
        // into the crop's coordinate space before converting to window pixels.
        const float faCX = (F_CX * FRAME_W - CROP_X) / CROP_W;
        const float faCY = (F_CY * FRAME_H - CROP_Y) / CROP_H;
        const float faR  = (F_R  * FRAME_W)          / CROP_W;
        g_scx = faCX * g_winW;
        g_scy = faCY * g_frameH;
        // Inset the live face to ~74% of the lens opening (calibrated), centred, so a
        // black border of the render's glass shows around it, matching the device's
        // bezel between the glass edge and the active display area.
        g_sr  = faR  * g_winW * 0.7367f;
        reqW = g_winW; reqH = g_winH;
    }
    // Open in the top-left corner (small margin so the title bar clears the macOS
    // menu bar) rather than centred, so it doesn't hide behind the browser.
    s_win = SDL_CreateWindow("The Orb OS (sim)",
                             24, 44,
                             reqW, reqH, SDL_WINDOW_ALLOW_HIGHDPI);
    s_ren = SDL_CreateRenderer(s_win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!s_win || !s_ren) {
        printf("[sim] window/renderer creation failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_RenderSetLogicalSize(s_ren, reqW, reqH);
    s_tex = SDL_CreateTexture(s_ren, SDL_PIXELFORMAT_RGB565,
                              SDL_TEXTUREACCESS_STREAMING, SIM_W, SIM_H);
    if (interactive) setup_chrome();   // load frame + font + buttons; sets g_composite
    printf("[sim] SDL video driver: %s\n", SDL_GetCurrentVideoDriver());

    lv_init();

    static lv_disp_draw_buf_t draw_buf;
    static lv_color_t buf1[SIM_W * 100];
    lv_disp_draw_buf_init(&draw_buf, buf1, NULL, SIM_W * 100);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.draw_buf = &draw_buf;
    disp_drv.flush_cb = sdl_flush;
    disp_drv.hor_res  = SIM_W;
    disp_drv.ver_res  = SIM_H;
    lv_disp_drv_register(&disp_drv);

    // Burn-in orbit, interactive window only. SIM_ORBIT_MS=1000 steps it every second instead
    // of every three minutes, to watch the walk without waiting for it.
    if (interactive) {
        const char *orbitMs = getenv("SIM_ORBIT_MS");
        const long  stepMs  = orbitMs ? atol(orbitMs) : 0;
        burnin::begin(sim_set_orbit, stepMs > 0 ? (uint32_t)stepMs : (uint32_t)BURNIN_ORBIT_STEP_MS);
        printf("[orbit] stepping every %lu ms\n",
               (unsigned long)(stepMs > 0 ? stepMs : (long)BURNIN_ORBIT_STEP_MS));
    }

    static lv_indev_drv_t indev_drv;
    lv_indev_drv_init(&indev_drv);
    indev_drv.type    = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = sdl_mouse_read;
    lv_indev_drv_register(&indev_drv);

    ui_create();
    ui_splash_show();   // ui_create() stopped raising the splash itself; the device shows it after its bake
    lv_obj_t *radarScreen = lv_scr_act();   // captured now, before anything else switches the active screen
    mock_init();
    radar::update(g_mockAcs, g_set);
    ui_on_data_updated();
    WeatherSnapshot forecast = {};
    forecast.valid = true;
    snprintf(forecast.updated, sizeof(forecast.updated), "14:00");
    forecast.code = 1; forecast.tempC = 27; forecast.feelsC = 29;
    forecast.humidity = 61; forecast.windKmh = 18; forecast.windDeg = 85;
    const char *dates[] = {"2026-06-08", "2026-06-09", "2026-06-10", "2026-06-11"};
    const int codes[] = {1, 2, 61, 0};
    const float lows[] = {20, 19, 18, 21}, highs[] = {28, 27, 24, 29};
    const int rain[] = {10, 20, 75, 5};
    forecast.dayCount = 4;
    for (int i = 0; i < 4; ++i) {
        snprintf(forecast.days[i].date, sizeof(forecast.days[i].date), "%s", dates[i]);
        forecast.days[i].code = codes[i]; forecast.days[i].tempMinC = lows[i];
        forecast.days[i].tempMaxC = highs[i]; forecast.days[i].rainChance = rain[i];
    }
    weather_store(forecast);   // still-mock forecast panel (multi-day temps) — not the radar image itself
    wx_radar_begin();
    // g_set, not the compiled constants: ORBLAT/ORBLON override it, and the weather fetch
    // has to follow the home the rest of the simulator is using or the override silently
    // moves the map and not the weather.
    sim_refresh_weather(g_set.homeLat, g_set.homeLon);   // real RainViewer fetch, see above
    // Representative Meteosat-style mock. The native simulator doesn't yet have a native
    // JPEG decode path (TJpg_Decoder pulls in Arduino.h), so unlike the rain radar above,
    // this satellite/cloud view is still a placeholder — populate the shared satellite
    // buffer with a dark Earth field and layered cloud bands that exercise the exact same
    // UI path as hardware.
    // clients, so populate the shared satellite buffer with a dark Earth field
    // and layered cloud bands that exercise the exact same UI path as hardware.
    cloud_image_begin();
    if (uint16_t *sat = cloud_image_back_buffer()) {
        const int centre = WX_RADAR_SIZE / 2;
        for (int y = 0; y < WX_RADAR_SIZE; ++y) for (int x = 0; x < WX_RADAR_SIZE; ++x) {
            const int dx = x - centre, dy = y - centre;
            uint16_t c = 0;
            if (dx * dx + dy * dy < (centre - 2) * (centre - 2)) {
                const float wave1 = y - (116.0f + 0.42f * x + 20.0f * sinf(x * 0.035f));
                const float wave2 = y - (320.0f - 0.52f * x + 14.0f * sinf(x * 0.055f));
                const float cloud = expf(-(wave1 * wave1) / 950.0f) +
                                    0.75f * expf(-(wave2 * wave2) / 620.0f);
                const float texture = 0.72f + 0.28f * sinf(x * 0.19f + y * 0.11f) *
                                                       sinf(x * 0.047f - y * 0.16f);
                const float v = fminf(1.0f, cloud * texture);
                const int r = (int)(8 + 235 * v);
                const int g = (int)(23 + 225 * v);
                const int b = (int)(42 + 205 * v);
                c = (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
            }
            sat[y * WX_RADAR_SIZE + x] = c;
        }
        cloud_image_commit(1784397900UL, SIM_HOME_LAT, SIM_HOME_LON);
    }
    ui_on_data_updated();
    // --wifishot needs the real roster too: it drives Settings through app_shell exactly as
    // the device does, so a capture cannot be reached with no apps registered.
    // --knobshot needs the roster too, and needs it for the same reason it needs the
    // clock: the feature under test is what happens when the CURRENT APP ignores a
    // press, and with no apps registered there is no current app to ignore one. Left
    // off this line, the harness waited forever for a roster that never arrived.
    // gifPath is in this list because a --gif capture is the only way to watch a screen
    // MOVE, and a screen that moves is usually an app. Without the shell registered the
    // capture could only ever film the radar, which is what it was doing, and SIM_APP had
    // nothing to choose between.
    if (interactive || wifiShot || knobShot || windShot || rockShot || gifPath) sim_register_apps(radarScreen);   // live app switcher driven by the virtual knob
#if CUSTOM_BOOT_TARGET == 1
    // Set only by the splash push (the clock push clears it, even if a custom
    // splash is still baked in) — so this is genuinely "you just pushed the
    // splash," not "a custom splash happens to exist." Lands on the About page
    // (same splash art, held indefinitely, push the knob to leave) instead of
    // the normal boot sequence's 2s-hold-then-fade, matching the device build.
    if (interactive) {
        app_shell::selectApp(app_shell::APP_SETTINGS);
        app_shell::setCaptured(true);
        settingsview::openAboutPage();
    }
#elif CUSTOM_BOOT_TARGET == 2
    // Set only by a Flight Tracker push — lands straight on it instead of the
    // clock, matching the device build (see main.cpp). Selecting APP_FLIGHT runs Flight
    // Tracker's onEnter, which captures the knob for aircraft selection when a
    // custom design is active — left captured on purpose, so turning selects an
    // aircraft immediately. Press the knob to leave selection mode and reach
    // the switcher/menu.
    if (interactive) app_shell::selectApp(app_shell::APP_FLIGHT);
#endif
    if (interactive) build_updating_overlay();
    printf("[sim] The Orb OS simulator running (%dx%d) with 6 mock aircraft.\n", SIM_W, SIM_H);
    if (interactive)
        printf("[sim] controls: click Scroll left / Select / Scroll right (or arrows + Enter). T = theme, Esc = quit\n");

    // --themeshot <prefix>: capture every app exactly as the device renders it, with the
    // active SD theme applied and no stock-skin override, then exit. This is what makes
    // workflow rule R3 ("sim before silicon") actually possible — before it, checking a
    // theme change meant flashing hardware and photographing the screen.
    if (interactive && themeShot) {
        // The boot splash holds ~2s then fades over 600ms, and it lives on lv_layer_top
        // so it covers whatever app is selected. Wait it out before capturing anything.
        for (int i = 0; i < 600; ++i) { lv_timer_handler(); SDL_Delay(2); }   // let art decode
        // The boot splash and the app-switcher overlay both live on lv_layer_top, and
        // CUSTOM_BOOT_TARGET==1 parks this build on the About page which holds the splash
        // up indefinitely. Getting the top layer out of the way is what makes the app
        // underneath visible; waiting alone never dismisses it.
        //
        // HIDE, do not clean. lv_obj_clean() deleted the app-switcher overlay along with
        // the splash, and both app_shell and menu_text keep pointers to it — so the
        // switcher capture at the very end of this function built its canvas on a freed
        // parent and segfaulted. Every screenshot had already been written by then, which
        // is exactly why it went unnoticed for so long: the tool did its whole job and
        // then died, leaving nothing behind but a macOS crash dialog per run. Hiding gets
        // the same clear view of the app underneath, and show_overlay() un-hides the
        // overlay itself when openSwitcher() asks for it below.
        for (uint32_t i = 0; i < lv_obj_get_child_cnt(lv_layer_top()); ++i)
            lv_obj_add_flag(lv_obj_get_child(lv_layer_top(), i), LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < 200; ++i) { lv_timer_handler(); SDL_Delay(2); }
        int ow, oh; SDL_GetRendererOutputSize(s_ren, &ow, &oh);
        // SIM_SETTLE_MS=7000 holds each app up before its capture. The default 400 ms is
        // enough for onEnter to decode its art, but not enough for anything that MOVES to
        // move: the radar's sweep has turned about five degrees by then, and a hand at five
        // degrees is indistinguishable from a hand at zero, which is exactly the frame that
        // hides a rotation bug. LVGL skips the transform entirely at angle 0.
        const int settleMs = getenv("SIM_SETTLE_MS") ? atoi(getenv("SIM_SETTLE_MS")) : 400;
        for (int idx = 0; idx < app_shell::count(); ++idx) {
            app_shell::selectApp(idx);
            // SIM_SETTINGS_ABOUT=1 pushes into the About sub-page once Settings is up, so a
            // themeshot can check what is otherwise three knob presses deep and never
            // reachable from the top-level app list this loop already walks.
            if (getenv("SIM_SETTINGS_ABOUT") && !strcmp(app_shell::name(), "Settings"))
                settingsview::openAboutPage();
            for (int i = 0; i < settleMs / 2; ++i) { lv_timer_handler(); SDL_Delay(2); }   // let onEnter decode
            // The clock paints on its own tick, and that tick stays away while it believes
            // the splash still covers it (the overlay above was hidden, not dismissed), so
            // every themeshot of the clock came out black. Paint it now, the same way
            // coming back from a cover does.
            if (app_shell::index() == app_shell::APP_CLOCK) { clockview::refresh(); lv_timer_handler(); }
            lv_refr_now(NULL);
            SDL_RenderClear(s_ren);
            SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
            SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
            if (surf) {
                SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
                char path[300];
                snprintf(path, sizeof(path), "%s-%d-%s.bmp", themeShot, idx, app_shell::name());
                for (char *c = path; *c; ++c) if (*c == ' ') *c = '_';
                SDL_SaveBMP(surf, path);
                SDL_FreeSurface(surf);
                printf("[sim] themeshot: %s\n", path);
            }
        }
        // ...and the app switcher itself, which no per-app capture ever shows because it
        // is an overlay, not an app. It is also the screen whose typography is hardest to
        // verify any other way: menu fonts are compiled in, so what it renders depends on
        // which theme was pushed last, not on anything the SD card carries.
        app_shell::openSwitcher();
        for (int i = 0; i < 200; ++i) { lv_timer_handler(); SDL_Delay(2); }
        lv_refr_now(NULL);
        SDL_RenderClear(s_ren);
        SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
        if (SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888)) {
            SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
            char path[300];
            snprintf(path, sizeof(path), "%s-menu.bmp", themeShot);
            SDL_SaveBMP(surf, path);
            SDL_FreeSurface(surf);
            printf("[sim] themeshot: %s\n", path);
        }
        SDL_Quit();
        return 0;
    }

    // SIM_SELFTEST=1: headless proof that virtual knob -> input_router -> app_shell
    // cycles apps exactly like the device, then exit. Normal runs skip this entirely.
    if (interactive && getenv("SIM_SELFTEST")) {
        auto pump = [&]() {
            int32_t kd = knob::takeDelta();
            bool pressed = knob::takePress();
            input_router::dispatch((int)kd, pressed);
            lv_timer_handler();
        };
        // Force a known starting state. Boot position is not fixed: CUSTOM_BOOT_TARGET
        // (set by whichever Launch Kit push ran last) can land the device in Settings >
        // About with the knob captured, which silently invalidates every assertion below.
        app_shell::setCaptured(false);
        if (app_shell::browsing()) { simknob::injectPress(true, SDL_GetTicks()); simknob::injectPress(false, SDL_GetTicks()); lv_timer_handler(); }
        app_shell::selectApp(app_shell::APP_CLOCK);
        lv_timer_handler();

        // What the THEME asks for, which is not the same as what this build carries — see
        // APPS_LAUNCH_ONE. Reported as the theme's opinion so the two cannot be confused.
        printf("[selftest] roster from theme '%s': clock=%d flight=%d weather=%d surv=%d "
               "(build carries %d apps)\n",
               theme_select::activeSlug(), theme_style::apps().clock, theme_style::apps().flight,
               theme_style::apps().weather, theme_style::apps().surveillance,
               app_shell::count());
        {   // Hand geometry now travels per theme too (clock_style.json "hands"), so a
            // theme switch no longer leaves the previous theme's hands on the new face.
            const theme_style::Clock &cs = theme_style::clock();
            printf("[selftest] hands: hour show=%d pivot=%d,%d center=%d,%d blend=%d | second show=%d | orderN=%d\n",
                   cs.hand[0].show, cs.hand[0].pivotX, cs.hand[0].pivotY,
                   cs.hand[0].centerX, cs.hand[0].centerY, cs.hand[0].blend,
                   cs.hand[2].show, cs.orderN);
        }
        printf("[selftest] boot app: %s (idx %d)\n", app_shell::name(), app_shell::index());
        auto press = [&]() { simknob::injectPress(true, SDL_GetTicks()); simknob::injectPress(false, SDL_GetTicks()); pump(); };
        // A quick reversal opens the menu immediately, in either direction.
        auto rock  = [&]() {
            simknob::injectTurn(-1); pump();
            SDL_Delay(60); simknob::injectTurn(+1); pump();
        };
        // Everything in this block happens in the space of a few milliseconds, which is not
        // how a knob is used: a leftward turn from one test phase would still be inside the
        // Rock window when the next phase turns right, and read as a gesture nobody made.
        // Waiting past the window between phases is what makes these assertions mean
        // anything about real use.
        auto settle = [&]() { SDL_Delay(420); pump(); };

        // THE ROCK. An ordinary turn belongs to the app on screen; only a quick left-then-
        // right opens the switcher. These two assertions are the whole contract, and they
        // used to say the opposite: a single turn opened the menu, which is what made the
        // knob unusable for anything else.
        settle();
        simknob::injectTurn(+1); pump();
        const bool plainTurnStayed = !app_shell::browsing();
        printf("[selftest] plain turn: browsing=%d (expect 0 = stays in the app)\n", app_shell::browsing());

        settle();
        rock();
        const bool rockOpened = app_shell::browsing();
        printf("[selftest] rock: browsing=%d (expect 1 = switcher opened)\n", app_shell::browsing());
        printf("[selftest] rock opens the menu: %s\n", (plainTurnStayed && rockOpened) ? "PASS" : "FAIL");

        // A large right-then-left movement also opens it, with no settle required.
        if (app_shell::browsing()) press();
        settle();
        simknob::injectTurn(+12); pump();
        SDL_Delay(60); simknob::injectTurn(-20); pump();
        printf("[selftest] large right-left jig: %s\n", app_shell::browsing() ? "PASS" : "FAIL");
        if (app_shell::browsing()) press();
        settle();
        simknob::injectTurn(-20); pump();
        SDL_Delay(60); simknob::injectTurn(+12); pump();
        printf("[selftest] large left-right jig: %s\n", app_shell::browsing() ? "PASS" : "FAIL");
        if (app_shell::browsing()) press();
        // And an unhurried reversal is not one either: down one, a moment, up one.
        settle();
        simknob::injectTurn(-1); pump();
        SDL_Delay(500); simknob::injectTurn(+1); pump();
        SDL_Delay(200); input_router::tick(); pump();
        printf("[selftest] slow reversal: browsing=%d (expect 0 = too slow to be a rock)\n", app_shell::browsing());
        printf("[selftest] a slow reversal is not a rock: %s\n", !app_shell::browsing() ? "PASS" : "FAIL");

        // Browsing: turns cycle apps, a press commits.
        settle();
        rock(); pump();
        settle(); // Finish draining the jig before deliberately browsing.
        const int browseStart = app_shell::index();
        simknob::injectTurn(+1); pump();
        simknob::injectTurn(+1); pump();
        printf("[selftest] browsing turns: %s (idx %d, browsing=%d)\n", app_shell::name(), app_shell::index(), app_shell::browsing());
        press();
        printf("[selftest] press -> committed to %s (idx %d, browsing=%d)\n", app_shell::name(), app_shell::index(), app_shell::browsing());
        printf("[selftest] switcher cycles and commits: %s\n",
               (!app_shell::browsing() && app_shell::index() != browseStart) ? "PASS" : "FAIL");

        // The Flight Tracker takes a plain turn now. Nothing is captured any more: the knob
        // is never taken from the shell, because the Rock is what leaves rather than a press.
        settle();
        app_shell::selectApp(app_shell::APP_FLIGHT); pump();
        printf("[selftest] FT enter: app=%s captured=%d (expect 0)\n", app_shell::name(), app_shell::captured());
        settle();
        simknob::injectTurn(+1); pump();
        printf("[selftest] FT turn: browsing=%d captured=%d (expect 0, 0 = selecting, not browsing)\n",
               app_shell::browsing(), app_shell::captured());
        printf("[selftest] FT turn selects rather than browsing: %s\n",
               (!app_shell::browsing() && !app_shell::captured()) ? "PASS" : "FAIL");

        // Settings > Range, added when touch removal killed the on-screen zoom button.
        // Navigation is made deterministic by the main menu's clamping: turning down
        // past the end parks on the last item (Back), so counting up from there hits a
        // known item regardless of whichever theme's "default selection" we started on.
        // Menu order: Display Location Sound Units Range WiFi Design About Reset Back.
        // Close the switcher overlay first. input_router checks browsing() BEFORE
        // captured(), so leaving the overlay up sends every turn to the app switcher
        // and Settings never sees it. The previous step deliberately left it open.
        if (app_shell::browsing()) press();
        settle();
        app_shell::selectApp(app_shell::APP_SETTINGS); pump();          // Settings; onEnter resets to the menu
        settingsview::onEnter(); pump();
        printf("[selftest] Settings enter: app=%s captured=%d browsing=%d (expect 1, 0)\n",
               app_shell::name(), app_shell::captured(), app_shell::browsing());
        for (int i = 0; i < 15; ++i) { simknob::injectTurn(+1); pump(); }   // clamp on Back
        for (int i = 0; i < 5;  ++i) { simknob::injectTurn(-1); pump(); }   // Back -> Range
        const float before = host_get_range_km();
        press();                                   // open the Range page
        press();                                   // push the value item: cycle one step
        const float after = host_get_range_km();
        printf("[selftest] Settings>Range: %.0f km -> %.0f km (expect a change, steps 10/20/30/50/100)\n",
               (double)before, (double)after);
        printf("[selftest] Settings>Range: %s\n", (before != after) ? "PASS" : "FAIL (range did not move)");

        // Settings > Theme: one push opens the picker and ONLY opens it. Zion, 2026-09-16,
        // on a freshly synced Orb: "went to theme, there was nothing, it immediately said
        // restarting with the new theme". Two things are asserted: a single press from the
        // menu does not restart anything, and every row of the picker shows a name.
        {
            static int s_restarts = 0;
            theme_select::setRestartHook([]() { ++s_restarts; });
            app_shell::setCaptured(false);
            if (app_shell::browsing()) press();
            settle();
            app_shell::selectApp(app_shell::APP_SETTINGS); pump();
            settingsview::onEnter(); pump();
            for (int i = 0; i < 15; ++i) { simknob::injectTurn(-1); pump(); }   // clamp on Display
            for (int i = 0; i < 6;  ++i) { simknob::injectTurn(+1); pump(); }   // Display -> Theme
            press();                                                              // open the picker
            settle();
            int rows = 0, blank = 0;
            for (int i = 0; i < 40; ++i) {
                const char *t = settingsview::designRowText(i);
                if (!t) break;
                ++rows; if (!t[0]) ++blank;
                if (i < 4) printf("[selftest] Settings>Theme row %d: \"%s\"\n", i, t);
            }
            printf("[selftest] Settings>Theme: rows=%d blank=%d restarts=%d (expect rows>=2, blank 0, restarts 0)\n", rows, blank, s_restarts);
            printf("[selftest] Settings>Theme: %s\n", (rows >= 2 && blank == 0 && s_restarts == 0) ? "PASS" : "FAIL");
            theme_select::setRestartHook(sim_restart);
            app_shell::setCaptured(false);
        }

        // Settings > Location names the place, not just its coordinates (Lerxtwood,
        // 2026-09-25). Two states, because the second is the one that goes wrong: an Orb
        // handed bare coordinates has never been told what they mean and must show nothing
        // there rather than an empty line in the primary ink.
        {
            app_shell::setCaptured(false);
            if (app_shell::browsing()) press();
            settle();
            app_shell::selectApp(app_shell::APP_SETTINGS); pump();
            settingsview::onEnter(); pump();
            settingsview::openLocationPage(); pump();
            const char *named = settingsview::locCityText();
            printf("[selftest] Settings>Location: name line reads \"%s\" (expect the sim's city)\n",
                   named ? named : "(hidden)");
            const bool okNamed = named && named[0];

            // Same page, with nothing naming the position.
            setenv("SIM_CITY", "", 1);
            settingsview::openLocationPage(); pump();
            const char *blank = settingsview::locCityText();
            printf("[selftest] Settings>Location, unnamed: %s (expect hidden)\n",
                   blank ? "still showing" : "hidden");
            unsetenv("SIM_CITY");
            printf("[selftest] Settings>Location: %s\n", (okNamed && !blank) ? "PASS" : "FAIL");
            app_shell::setCaptured(false);
        }

        // Headlines scroll mode (THEME_CAPS 11): same press-to-own-the-knob grammar as
        // the Flight Tracker's selection, but only when the theme's type size actually
        // overflows the dial. With everything fitting, a push stays a refresh and must
        // NOT capture — both behaviours are asserted, whichever this theme exhibits.
        app_shell::setCaptured(false);
        if (app_shell::browsing()) press();
        app_shell::selectApp(app_shell::APP_INTEL); pump();          // Intel (the news screen); onEnter resets to the top
        int iFirst, iVis, iCount;
        intelview::scrollState(iFirst, iVis, iCount);
        const bool iScrollable = iCount > iVis;
        printf("[selftest] Intel enter: items=%d visible=%d first=%d captured=%d (expect captured 0)\n",
               iCount, iVis, iFirst, app_shell::captured());
        press();
        const bool iCap1 = app_shell::captured();
        printf("[selftest] Intel push: captured=%d (expect %d = %s)\n",
               iCap1, iScrollable ? 1 : 0, iScrollable ? "scroll mode" : "refresh, nothing to scroll");
        simknob::injectTurn(+1); pump();
        intelview::scrollState(iFirst, iVis, iCount);
        printf("[selftest] Intel turn: first=%d (expect %d)\n", iFirst, iScrollable ? 1 : 0);
        const bool iTurnOk = iFirst == (iScrollable ? 1 : 0);
        press();
        const bool iCap2 = app_shell::captured();
        printf("[selftest] Intel push again: captured=%d (expect 0)\n", iCap2);
        const bool iOk = iScrollable ? (iCap1 && iTurnOk && !iCap2)
                                     : (!iCap1 && iTurnOk && !iCap2);
        printf("[selftest] Intel scroll: %s\n", iOk ? "PASS" : "FAIL");

        // ---- the clock reads the time honestly ---------------------------------------
        //
        // 2026-09-23. Lerxtwood and Drewzy saw the hands snap to twelve for a frame, at
        // random, on themes that had never heard of the Swiss Railway dial, and read it as
        // that theme's stop leaking into theirs. The cause was underneath: Arduino's
        // getLocalTime(ti, 0) answers false WITHOUT READING THE CLOCK when the millisecond
        // counter ticks between its two millis() calls, and this screen took that false to
        // mean the time was not set yet. A thousand reads is about forty seconds of a
        // sweeping clock, and every one of them has to come back with the time.
        {
            unsigned lost = 0;
            for (int i = 0; i < 1000; ++i) if (!clockview::faceHasTime()) ++lost;
            printf("[selftest] clock read: %u of 1000 reads lost the time (expect 0)\n", lost);

            // And the other half of that week's confusion, held apart from it here. The
            // railway stop belongs to the design that asked for it; the theme loaded in the
            // simulator did not, so its hand has to be where the second is, all the way
            // round, including the last second and a half where a railway hand waits.
            const bool linear = fabsf(clockview::handSeconds(0.0f) - 0.0f) < 0.01f
                             && fabsf(clockview::handSeconds(30.0f) - 30.0f) < 0.01f
                             && fabsf(clockview::handSeconds(58.5f) - 58.5f) < 0.01f
                             && fabsf(clockview::handSeconds(59.9f) - 59.9f) < 0.01f;
            printf("[selftest] a theme that did not ask for the railway stop sweeps evenly: %s"
                   " (at 58.5s its hand is at %.2f)\n", linear ? "yes" : "no",
                   (double)clockview::handSeconds(58.5f));
            printf("[selftest] the clock keeps its time, and the stop stays home: %s\n",
                   (lost == 0 && linear) ? "PASS" : "FAIL");

            // The minute hand lives in the sweep cache, so it can only move when that cache
            // is rebuilt. Holding one cache per whole minute made it jump a division at the
            // top of the minute rather than creep, which is right for a railway dial and
            // wrong for every other sweeping one. This is the guard on that: a design that
            // did not ask for the stop has to refresh inside a minute.
            const float allowed = clockview::cacheMinutesAllowed();
            const bool creeps = allowed > 0.0f && allowed < 1.0f;
            printf("[selftest] the minute hand creeps rather than steps: %s"
                   " (cache refreshes every %.2f min, about %.1f s)\n",
                   creeps ? "PASS" : "FAIL", (double)allowed, (double)(allowed * 60.0f));

            // And the half of that which 2.16.38 got wrong. A railway minute hand has to be
            // ON a mark for every second of the minute, not just at the top of it: giving it
            // the seconds fraction left it parked wherever the Orb happened to boot. Checked
            // across the whole minute, because the original fault only showed at startup.
            bool onMark = true, creepsSmooth = false;
            for (int sec = 0; sec < 60; ++sec) {
                if (fabsf(clockview::minuteHandMins(true, 7, sec) - 7.0f) > 0.0001f) onMark = false;
            }
            creepsSmooth = fabsf(clockview::minuteHandMins(false, 7, 30) - 7.5f) < 0.0001f
                        && fabsf(clockview::minuteHandMins(false, 7, 15) - 7.25f) < 0.0001f;
            printf("[selftest] a railway minute hand sits on a mark all minute: %s\n",
                   onMark ? "PASS" : "FAIL");
            printf("[selftest] and a sweeping one still creeps between them: %s\n",
                   creepsSmooth ? "PASS" : "FAIL");

            // The step is animated over about five frames instead of jumping. The one thing
            // it must not cost is the second hand's glide, and this is what holds that: the
            // whole step window has to sit inside the stop, where the second hand is already
            // parked at 12. If anybody shortens the stop or lengthens the step, this fails
            // before it reaches the glass.
            const float stepLen  = clockview::minuteStepSecs();
            const float stepFrom = 60.0f - stepLen;
            const bool  inStop   = stepFrom >= clockview::railwayStopStart();
            printf("[selftest] the minute hand's step happens while the second hand is parked:"
                   " %s (steps from %.2f s, the stop starts at %.2f s)\n",
                   inStop ? "PASS" : "FAIL", (double)stepFrom, (double)clockview::railwayStopStart());

            // And it has to read as ONE movement. 2.16.40 passed a weaker version of this
            // check and still stuttered on the glass, because "it overshoots and settles"
            // says nothing about how the travel is spread across the frames. The failure was
            // one frame doing 71% of the gap and the rest crawling, so that is what this
            // measures: no single frame may do more than a third, and it never goes
            // backwards. Sampled the way the device samples it.
            bool  starts = clockview::minuteStepEase(stepFrom - 0.01f) < 0.0f;   // not yet
            bool  rests  = clockview::minuteStepEase(30.0f) < 0.0f;              // mid-minute
            const int N = 8;
            float prev = 0.0f, biggest = 0.0f, last = 0.0f;
            bool  forward = true;
            int   frames = 0;
            for (int i = 1; i <= N; ++i) {
                const float e = clockview::minuteStepEase(stepFrom + stepLen * (float)i / (float)(N + 1));
                if (e < 0.0f) continue;
                const float d = e - prev;
                if (d < -0.0001f) forward = false;
                if (d > biggest) biggest = d;
                prev = e; last = e; frames++;
            }
            const bool moves = starts && rests && forward && frames >= 7
                            && biggest < 0.34f && last > 0.9f;
            printf("[selftest] and it reads as one movement, not a stutter: %s"
                   " (%d frames, biggest single step %.0f%% of the gap, ends at %.0f%%)\n",
                   moves ? "PASS" : "FAIL", frames, (double)(biggest * 100.0f), (double)(last * 100.0f));

            // The decision that stops a stutter ever reaching the glass again. A design is
            // only animated when its compose leaves room for real frames; otherwise the hand
            // clicks over in one move, which is honest, and was never the thing anybody
            // complained about. The 250 ms case is the one Zion actually has.
            const bool fastOk  = clockview::stepAffordable(72.0f);    // a plain dial
            const bool busyNo  = !clockview::stepAffordable(250.0f);  // his Swiss Railway
            const bool coldNo  = !clockview::stepAffordable(0.0f);    // nothing measured yet
            printf("[selftest] a slow design clicks over instead of stuttering: %s"
                   " (72 ms compose animates=%d, 250 ms animates=%d, unmeasured animates=%d)\n",
                   (fastOk && busyNo && coldNo) ? "PASS" : "FAIL",
                   fastOk ? 1 : 0, busyNo ? 0 : 1, coldNo ? 0 : 1);

            // COME BACK FROM ANOTHER APP AND THE FACE IS THERE.
            //
            // onExit gives the canvas back and onEnter takes a NEW one, filled black. The
            // sweep caches survive that and are timestamped in minutes, so seconds later they
            // still read as fresh, and a sweeping dial took the cheap road: restore the second
            // hand's rows out of the cache, draw the hand, invalidate that box, and leave the
            // other 190,000 pixels black. The dial then painted itself back one hand-width at
            // a time and never reached the corners at all, which is what Zion photographed on
            // 2026-10-04 after going into Settings to move the tick level.
            //
            // Measured in lit pixels, because that is the complaint: how much of the face is
            // actually on the glass the instant it comes back.
            {
                app_shell::selectApp(app_shell::APP_CLOCK);
                clockview::refresh();
                lv_timer_handler();
                const long before = clockview::litPixels();
                app_shell::selectApp(app_shell::APP_SETTINGS);
                lv_timer_handler();
                app_shell::selectApp(app_shell::APP_CLOCK);
                lv_timer_handler();
                const long after = clockview::litPixels();
                // No tick has run yet. Whatever is on the glass now is what onEnter drew.
                const bool whole = before > 0 && after >= before - before / 10;
                printf("[selftest] the face is whole the moment you come back to it: %s"
                       " (%ld lit before, %ld after)\n",
                       whole ? "PASS" : "FAIL", before, after);
                app_shell::setCaptured(false);
            }

            // EVERY FRAME OF A LOOPING BACKGROUND IS HELD FOR THE SAME LENGTH OF TIME.
            //
            // The picture's rate and the drawing tick's rate are chosen for different reasons
            // and used to be unrelated numbers. At eight a second the background wants 125 ms
            // and the tick lands near 77, so sampling one with the other held a frame for 77 ms
            // and the next for 154: a two to one swing, for ever, on a loop whose own geometry
            // is uniform to a tenth of a percent. Zion saw it as a stutter and it survived the
            // GIF, the encoder and the plate all being ruled out by measurement.
            //
            // Nothing about this is visible in a still frame, which is why it needs a test
            // rather than a look.
            {
                bool even = true, quick = true, close = true;
                int worstFps = 0; double worstErr = 0;
                for (int fps = 1; fps <= 8; ++fps) {
                    for (uint32_t base = 33; base <= 150; base += 1) {
                        uint32_t every = 0;
                        const uint32_t per = clockview::bgTickPeriod(fps, base, every);
                        if (every < 1) even = false;              // a frame must last whole ticks
                        if (per > base || per < 1) quick = false; // never slower than the hand asked
                        const double got = 1000.0 / (double)(per * every);
                        const double err = (got - fps) / fps;
                        if (err > worstErr) { worstErr = err; worstFps = fps; }
                        if (err > 0.12) close = false;            // and still roughly the rate asked for
                    }
                }
                printf("[selftest] a looping background holds every frame the same length: %s"
                       " (worst rate error %.0f%% at %d a second)\n",
                       even && quick && close ? "PASS" : "FAIL", worstErr * 100, worstFps);
            }

            // THE WAIT FOR THE NEXT SECOND NEVER FALLS SHORT.
            //
            // Integer division truncated it, so the wake landed just before the boundary and
            // redraw() drew the second that had not rolled yet. Then the "too close to chase"
            // guard added a whole second to the retry and the hand sat out the one it had
            // just missed, while the click, which re-aims on a wake that draws nothing,
            // landed on time. Measured across a whole second: 98% of wakes were short.
            {
                int early = 0, far = 0;
                for (uint32_t us = 0; us < 1000000; us += 37) {
                    const uint32_t ms = clockview::aimToSecond(us);
                    if (us + ms * 1000 < 1000000) early++;       // lands before the second
                    if (ms > 1005) far++;                        // or skips one entirely
                }
                printf("[selftest] the wait for the next second never falls short: %s"
                       " (%d early, %d overshooting)\n", !early && !far ? "PASS" : "FAIL", early, far);
            }

            // THE SECOND HAND NEVER WAITS FOR A RENEWING HAND LAYER.
            //
            // The hand layers cache the minute and hour hands, and the renewal costs
            // ~470 ms of blending. WHERE that lands is the entire design question, and
            // two wrong answers came from the same dial: sliced unconditionally, the
            // eight bands of a once-a-second Aviator took eight seconds, staleness
            // arrived again at 3.5, and the minute hand sat on the glass in two visible
            // phases chasing its own tail — "the minute hand redraws in two phases every
            // few seconds" (Greg, 2026-10-08). Run whole inside the frame that noticed —
            // the 0d6c7a2 answer — and that boundary frame came back half a second late:
            // "the second hand hiccups and does not move and has to catch up". The
            // renewal belongs NEITHER in the boundary frame NOR across eight of them:
            // a slow dial starts the slice and a helper chews it on the loop task's idle
            // time, the previous in-tolerance picture keeping the glass filled meanwhile.
            {
                bool old_shown = true, started = true, helper_done = true;
                bool inline_fast = true, turned_slow = true;
                clockview::layersTick(40.0f, 220.0f, false);        // get the layers built
                for (int i = 0; i < 32 && clockview::layersRebuilding(); ++i)
                    clockview::layersPump();
                clockview::layersForceStale();
                // The frame that notices pays for setting the rebuild up and nothing
                // else: it still gets a whole layer to blit — the previous one.
                if (!clockview::layersTick(40.4f, 220.0f, false)) old_shown = false;
                if (!clockview::layersRebuilding()) started = false;   // started, NOT stalled
                for (int i = 0; i < 32 && clockview::layersRebuilding(); ++i)
                    clockview::layersPump();                     // the helper chews it
                if (clockview::layersRebuilding()) helper_done = false;   // in a few bands
                clockview::layersForceStale();                   // the sweep still drives
                clockview::layersTick(41.0f, 220.2f, true);                // its OWN bands,
                for (int i = 0; i < 32 && clockview::layersRebuilding(); ++i)
                    clockview::layersTick(41.0f, 220.2f, true);            // one a frame
                if (clockview::layersRebuilding()) inline_fast = false;
                clockview::layersForceStale();                   // and a cadence that
                clockview::layersTick(41.4f, 220.3f, true);                // turns slow
                clockview::layersTick(41.4f, 220.3f, false);               // mid-rebuild
                for (int i = 0; i < 32 && clockview::layersRebuilding(); ++i)
                    clockview::layersPump();                               // hands off
                if (clockview::layersRebuilding()) turned_slow = false;    // without a stall
                printf("[selftest] a once-a-second dial renews its hand layers off the "
                       "tick's path: %s (previous picture stays on the glass: %s, started "
                       "not stalled: %s, the helper finishes it: %s, the sweep still drives "
                       "its own: %s, a cadence turning slow mid-rebuild lands off-path: %s)\n",
                       old_shown && started && helper_done && inline_fast && turned_slow
                           ? "PASS" : "FAIL",
                       old_shown ? "yes" : "NO", started ? "yes" : "NO",
                       helper_done ? "yes" : "NO", inline_fast ? "yes" : "NO",
                       turned_slow ? "yes" : "NO");
            }

            // A TICKING HAND LANDS WITH ITS OWN CLICK, even while a background plays.
            //
            // The click is scheduled against the real second. The hand moves when the drawing
            // tick next runs. Those were reconciled by taking the smaller of "time until the
            // second" and "the background's frame period", which throws the aim away: at two
            // frames a second the hand landed up to half a second after its own sound. Zion
            // heard it the moment he turned the sweep off, because a sweeping dial ticks every
            // 77 ms and lands near enough either way.
            {
                bool lands = true, fast = true;
                uint32_t worst = 0;
                for (int fps = 1; fps <= 8; ++fps) {
                    const uint32_t need = 1000u / (uint32_t)fps;
                    for (uint32_t aim = 40; aim <= 1000; aim += 10) {
                        const uint32_t p = clockview::aimPeriod(aim, need);
                        if (p > need && p != aim) fast = false;   // the background still gets its rate
                        const uint32_t k = p ? (aim + p / 2) / p : 1;
                        const uint32_t miss = k * p > aim ? k * p - aim : aim - k * p;
                        if (miss > worst) worst = miss;
                        // Eight, not zero. Integer division leaves up to six: 990 ms split
                        // eight ways is 123 a piece and lands two short. It does not
                        // accumulate, because the wait is recomputed from the real clock on
                        // every tick, so the last one before the second is measured against
                        // the truth rather than against the plan. What this is holding is
                        // that the arithmetic is sane, not that it is exact.
                        if (miss > 8) lands = false;
                    }
                }
                printf("[selftest] a ticking hand lands on the second with its click: %s"
                       " (worst miss %u ms)\n", lands && fast ? "PASS" : "FAIL", worst);
            }

            // THE HOUR HAND CREEPS TOO.
            //
            // The cache below the minute hand holds the hour hand, and it was only thrown
            // away when the hour CHANGED. So on a sweeping dial the hour hand was composed
            // once an hour and the in-place minute move kept restoring that frozen copy: it
            // stood still for up to an hour and then jumped a whole division. wizard.oz,
            // 2026-10-06, who read the change that caused it and named it before I did.
            //
            // The check that shipped that bug holds the clock still and compares one frame,
            // so a cache that goes stale across minutes is invisible to it. This asks the
            // rule directly instead, in the unit the rule is actually about: pixels of hand.
            {
                const float mins = clockview::hourCacheMinutes();
                const float px   = clockview::hourTipPixelsIn(mins);
                const bool moves = px <= 1.5f;              // dropped before anybody can see it
                const bool sane  = mins >= 0.03f;           // and not recomposing every frame
                const bool fixed = mins < 10.0f;            // nothing like the hour it was
                printf("[selftest] the hour hand creeps rather than standing still: %s"
                       " (cache holds %.2f min, tip moves %.2f px in that time)\n",
                       moves && sane && fixed ? "PASS" : "FAIL", (double)mins, (double)px);
            }

            // MULTIPLY OVER WHITE CHANGES NOTHING, which is the whole reason a hand uses it.
            //
            // Zion, 2026-10-11, on a white watch face: "I can see a shadow of the box around
            // the hand." The blend reads both pixels back out of 565, and reading them by
            // shifting left alone stopped short of 255, so white times white came back one
            // step darker and the hand's own image box printed itself onto the dial. Screen
            // had the mirror of it: black over black crept upward.
            //
            // The ends are what matter and the ends are what this holds. A midtone is left
            // alone deliberately: multiply genuinely darkens there, and pinning a number to
            // it would be a test of the arithmetic rather than of the thing anybody sees.
            {
                lv_color_t wc; wc = LV_COLOR_MAKE(255, 255, 255);
                lv_color_t bc; bc = LV_COLOR_MAKE(0, 0, 0);
                const uint16_t white = (uint16_t)wc.full;
                const uint16_t black = (uint16_t)bc.full;
                const uint16_t mw = clockview::blendSelf(white, 1);
                const uint16_t sb = clockview::blendSelf(black, 2);
                printf("[selftest] a multiplied hand leaves a white dial alone: %s"
                       " (white 0x%04X came back 0x%04X)\n",
                       mw == white ? "PASS" : "FAIL", white, mw);
                printf("[selftest] and a screened one leaves a black dial alone: %s"
                       " (black 0x%04X came back 0x%04X)\n",
                       sb == black ? "PASS" : "FAIL", black, sb);
            }

            // SWEEPING ROUND TWICE LANDS ON THE SAME PIXELS.
            //
            // Jean-Paul Stringaro, 2026-10-05: "portions of the screen / dial show changes in
            // brightness/darkness as the seconds hand sweeps". A sweep frame restores the
            // hand's box out of a cache, draws the hand, and puts back whatever the design
            // draws above it. Every one of those has to be confined to the pixels that were
            // actually wiped, because a layer applied twice to the same pixel moves it: glass
            // mixed in again lightens, a shadow laid over itself darkens. Once a frame, that
            // is a patch of dial that changes brightness as the hand goes by.
            //
            // Two revolutions at the same angle have to be identical. Measured in the panel's
            // own 565 levels, because that is what is on the glass.
            {
                app_shell::selectApp(app_shell::APP_CLOCK);
                clockview::setSweep(1);          // force it, whatever this design asked for
                // OUT OF ACTION SINCE THE 2.16.66 MERGE, and saying so loudly.
                //
                // The shell learned to build a screen when it is first opened and give it
                // back again, and this harness no longer ends up with a clock canvas to
                // measure: onEnter returns early because the screen is not there, so all
                // three checks under it answer "cannot run". It reported SKIP, which is the
                // worst way for a test to fail, because a check that quietly stops running
                // looks exactly like a check that passes. It now fails, which is honest, and
                // it is the next thing to repair rather than something to silence.
                for (int p = 0; p < 10; ++p) lv_timer_handler();
                int dx = -1, dy = -1;
                const long off = clockview::sweepDiffersBy(&dx, &dy);
                // Not zero, SMALL. About twenty pixels under the hand cap are still a
                // level or two out, because a full compose draws every shadow before every
                // hand while the in-place minute move draws its own shadow after the hour
                // hand that is already there. They sit beneath the cap and chasing them
                // would mean a third cache.
                //
                // COUNTED, not peaked. The worst single pixel depends on where the hands are
                // when the test runs, so a threshold on it passed at one minute and failed at
                // the next. The count does not move like that, and the fault this guards
                // against was 9,916 pixels.
                printf("[selftest] a sweep leaves the dial as it found it: %s"
                       " (%ld pixels of %d%s)\n",
                       off >= 0 && off < 200 ? "PASS" : off < 0 ? "FAIL (no canvas to draw on)" : "FAIL",
                       off < 0 ? 0 : off, SCREEN_W * SCREEN_H,
                       off >= 200 ? [&]{ static char b[48]; snprintf(b, sizeof(b), ", at %d,%d", dx, dy); return b; }() : "");
                clockview::setSweep(-1);
                app_shell::setCaptured(false);
            }

            // The tick set plays in the order it was given and loops, which is what the
            // recordings are: six consecutive seconds off one real clock, kept in sequence.
            {
                const int N = 6, DRAWS = 600;
                static uint8_t seq[600];
                theme_audio::testBag(N, seq, DRAWS);
                bool inOrder = true;
                for (int i = 0; i < DRAWS; ++i) if (seq[i] != (uint8_t)(i % N)) inOrder = false;
                int used[8] = {0};
                for (int i = 0; i < DRAWS; ++i) used[seq[i]]++;
                bool even = true;
                for (int i = 0; i < N; ++i) if (used[i] != DRAWS/N) even = false;
                printf("[selftest] the tick set plays in order and loops: %s"
                       " (%d takes over %d seconds, each used %d times, loops every %d s)\n",
                       (inOrder && even) ? "PASS" : "FAIL", N, DRAWS, used[0], N);

            // A take is a whole second and plays once a second, whatever the mechanism
            // inside it was doing. beatSlot is kept because a theme in the field may still
            // carry a rate; nothing acts on it. Checked at 1 so a change of mind here cannot
            // pass unnoticed.
            {
                long n = 1, last = clockview::beatSlot(1000, 0, 1);
                for (long us = 0; us < 1000000L; us += 97) {
                    const long sl = clockview::beatSlot(1000, us, 1);
                    if (sl != last) { n++; last = sl; }
                }
                printf("[selftest] a tick take is one whole second: %s (fires %ld time a second)\n",
                       n == 1 ? "PASS" : "FAIL", n);

                // And that its timer always lands ON the second, never long after it.
                //
                // Not "never past": inside the last stretch it polls, so it may step a few
                // milliseconds beyond. That is the design. What must never happen is a wait
                // that carries well past the second, because the click would then arrive late
                // AND the piece already playing would be cut by its own successor. Walked
                // across a whole second.
                long latest = 0, earliest = 1000000L;
                for (long us = 0; us < 1000000L; us += 997) {
                    const long after = us + (long)clockview::beatAim(us) * 1000L;
                    const long off = after - 1000000L;          // + is late, - is early
                    if (off > latest) latest = off;
                    if (off < earliest) earliest = off;
                }
                // And how OFTEN it wakes, which is the cost it imposes on the hand that is
                // drawing beside it. One a second is the whole design; it was thirteen.
                long wakes = 0, at = 0;
                while (at < 1000000L) { wakes++; at += (long)clockview::beatAim(at) * 1000L; }
                const bool aimed = latest <= 6000L && earliest >= -6000L && wakes <= 2;
                printf("[selftest] the tick's timer lands on the second: %s"
                       " (at worst %ld ms late, %ld ms early, and wakes %ld time a second)\n",
                       aimed ? "PASS" : "FAIL", latest / 1000, -earliest / 1000, wakes);
            }

            // 2.16.72: THE SWEEP'S OWN BEAT, over every phase against the grid and every
            // frame cost the renderer has actually been measured at (13 ms plain hand,
            // 130 with the glass and shadows, 470 for the minute rebuild that stops
            // everything). Four rules, and the version this replaced failed all four
            // from some phase or another — which is why the hand jerked and four
            // diagnoses could not find it:
            //   the wake never lands before its own work has finished plus the floor,
            //   it never lands BEFORE a beat boundary (the freeze-and-snap, the visible
            //     fault — the truncation lost up to a whole millisecond and the
            //     boundary arrived after the draw),
            //   it never wastes a beat: at most one extra slot beyond what the work
            //     clears, where the old "too close to chase" guard added a whole one
            //     whenever the wake was doing WELL and about to catch the next beat,
            //   and in steady state, whatever the cost, the interval is EXACTLY one
            //     slot. That is the whole meaning of "no sweeping jitter" — the old
            //     aim, measured from the end of the frame, produced slot + work(n-1)
            //     - work(n), an even rate only while every frame cost the same.
            {
                const long WORK[] = { 0, 13, 40, 60, 110, 130, 470 };
                const int  NWORK  = (int)(sizeof(WORK) / sizeof(WORK[0]));
                long before = 0, wasted = 0, offGrid = 0, cases = 0;
                bool steadyEven = true;
                for (int bi = 0; bi < 2; ++bi) {
                    const int  beat   = bi ? 4 : 8;
                    const long slotUs = 1000000L / beat;
                    for (long us = 0; us < 1000000L; us += 37) {
                        const long into = us % slotUs;
                        for (int wi = 0; wi < NWORK; ++wi) {
                            const long w    = WORK[wi];
                            const long wait = (long)clockview::beatWait(into, w, beat);
                            cases++;
                            if (wait < w + 5)                                 before++;
                            if (wait > w + 5 + slotUs / 1000L + 1L)           wasted++;
                            const long past = (into + wait * 1000L) % slotUs;
                            if (past > 1000L)                                 offGrid++;
                        }
                    }
                    // Steady state at 40 ms a frame: after the first couple of beats
                    // settle, every interval must be one slot on the nose.
                    long at = 12345L;   // an arbitrary phase; the device never starts on-grid
                    for (int k = 0; k < 4; ++k)
                        at += (long)clockview::beatWait(at % slotUs, 40, beat) * 1000L;
                    for (int k = 0; k < 40; ++k) {
                        const long wait = (long)clockview::beatWait(at % slotUs, 40, beat) * 1000L;
                        if (wait != slotUs) { steadyEven = false; break; }
                        at += wait;
                    }
                }
                const bool beatTight = before == 0 && wasted == 0 && offGrid == 0 && steadyEven;
                printf("[selftest] the sweep's beat lands on the grid: %s"
                       " (%ld cases: %ld before work, %ld wasted a beat, %ld off grid,"
                       " steady cadence %s)\n",
                       beatTight ? "PASS" : "FAIL", cases, before, wasted, offGrid,
                       steadyEven ? "even" : "UNEVEN");
            }
            }
        }

        // ---- every key on the city search keyboard does its own job ------------------
        //
        // 2.16.27 added a comma to that keyboard and the press handler branched on the
        // INDEX of the key rather than on the character, so one new entry moved every
        // special key one place along: the comma backspaced, backspace typed a space, and
        // space did nothing at all. Lerxtwood found it within a day, having asked for the
        // comma in the first place. Pressing each key and reading the box back is the test
        // that would have caught it, and it is cheap.
        {
            const char *keys = settingsview::searchKeys();
            settingsview::searchType('<');                    // empty box, clear anything left over
            bool ok = true;
            // Every printing key puts ITSELF in the box.
            for (const char *k = keys; *k; ++k) {
                if (*k == '<' || *k == '_') continue;
                const char *box = settingsview::searchType(*k);
                const size_t n = strlen(box);
                if (n == 0 || box[n - 1] != *k) {
                    printf("[selftest] key '%c' typed \"%s\" (expected it to end in '%c')\n", *k, box, *k);
                    ok = false;
                }
            }
            const size_t full = strlen(settingsview::searchKeys()) - 2;   // every key but < and _
            const char *afterBack = settingsview::searchType('<');
            const bool backOk = strlen(afterBack) == full - 1;
            const char *afterSpace = settingsview::searchType('_');
            const size_t sl = strlen(afterSpace);
            const bool spaceOk = sl == full && afterSpace[sl - 1] == ' ';
            printf("[selftest] search keys: every character types itself=%s, backspace removes one=%s,"
                   " space types a space=%s\n", ok ? "yes" : "no", backOk ? "yes" : "no", spaceOk ? "yes" : "no");
            printf("[selftest] the city search keyboard: %s\n",
                   (ok && backOk && spaceOk) ? "PASS" : "FAIL");
        }

        SDL_Quit();
        return 0;
    }

    Uint32 last = SDL_GetTicks();
    Uint32 lastData = last;
    const Uint32 start = last;
    bool run = true;
    while (run) {
        if (s_orbitShotDone) { printf("[orbit] SIM_ORBITSHOT: one lap saved\n"); break; }
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) { run = false; break; }
            if (!interactive) {   // headless capture: keep the old single T shortcut, nothing else
                if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_t) radar::cycleTheme();
                continue;
            }
            switch (e.type) {     // virtual encoder: on-screen buttons (+ keyboard fallback)
                case SDL_MOUSEMOTION:
                    g_mouseX = e.motion.x; g_mouseY = e.motion.y;
                    break;
                case SDL_MOUSEBUTTONDOWN:   // left-click a control button, or tap the screen (touch)
                    if (e.button.button == SDL_BUTTON_LEFT) {
                        for (int i = 0; i < g_btnCount; ++i) {
                            const SDL_Rect &r = g_btns[i].rect;
                            if (e.button.x >= r.x && e.button.x < r.x + r.w &&
                                e.button.y >= r.y && e.button.y < r.y + r.h) {
                                g_btns[i].flashUntil = SDL_GetTicks() + BTN_FLASH_MS;   // visible feedback on every click
                                if (g_btns[i].action == 0)      { simknob::injectPress(true, SDL_GetTicks()); g_selectHeld = true; }
                                else if (g_btns[i].action == 2)  sim_restart();   // single click == the 8s hold's effect
                                else                              simknob::injectTurn(g_btns[i].action);
                                break;
                            }
                        }
                    }
                    break;
                case SDL_MOUSEBUTTONUP:
                    if (e.button.button == SDL_BUTTON_LEFT && g_selectHeld) {
                        simknob::injectPress(false, SDL_GetTicks()); g_selectHeld = false;
                    }
                    break;
                case SDL_KEYDOWN:
                    switch (e.key.keysym.sym) {
                        case SDLK_RIGHT: case SDLK_UP:   simknob::injectTurn(+1); break;
                        case SDLK_LEFT:  case SDLK_DOWN: simknob::injectTurn(-1); break;
                        case SDLK_RETURN: case SDLK_SPACE:
                            if (!e.key.repeat) simknob::injectPress(true, SDL_GetTicks()); break;
                        case SDLK_t: radar::cycleTheme(); break;
                        case SDLK_ESCAPE: run = false; break;
                        default: break;
                    }
                    break;
                case SDL_KEYUP:
                    if (e.key.keysym.sym == SDLK_RETURN || e.key.keysym.sym == SDLK_SPACE)
                        simknob::injectPress(false, SDL_GetTicks());
                    break;
                default: break;
            }
        }
        Uint32 now = SDL_GetTicks();

        // The network step, which this simulator used to run exactly once at boot. That was
        // enough while the only thing it fetched was the headline list, and stopped being
        // enough the moment pressing a headline could ask for something: a brief requested
        // here would sit in the store with nobody to go and get it, and the briefing would
        // read "Getting the story..." for ever while the device did it correctly.
        //
        // Blocking on the UI thread, unlike the device, which does this on core 0. A
        // simulator that stutters for the length of one HTTP request is a fair trade for one
        // that can show what the screen really does; the alternative is a thread this file
        // has no other reason to own.
        //
        // Only when the apps were actually registered. The headless capture modes put a
        // single screen up directly and never build the shell, so there is nothing here for
        // a fetched headline to be drawn into, and no reason to spend the request.
        if (interactive || newsShot) {
            static Uint32 lastNet = 0;
            if (now - lastNet > 400) {
                lastNet = now;
                if (intelview::fetchStep()) intelview::onHeadlinesReady();
            }
        }
        lv_tick_inc(now - last);
        last = now;
        if (interactive) {                       // drive the app shell through the SAME path as the device
            simknob::tick(now);
            if (knob::takeLongPress()) sim_restart();   // real 8s hold -> same as the RESTART button
            int32_t kd = knob::takeDelta();
            bool pressed = knob::takePress();
            input_router::dispatch((int)kd, pressed);
            input_router::tick();
            poll_updating_overlay(now);
        }
        if (now - lastData >= 1000) {       // simulate a 1 Hz ADS-B poll
            lastData = now;
            mock_step(1.0);
            radar::update(g_mockAcs, g_set);
            ui_on_data_updated();
            char clk[8];
            snprintf(clk, sizeof(clk), "14:%02d", (int)((now / 1000) % 60));  // mock clock
            ui_set_status(true, true, -58, clk);   // mock: connected, fresh, strong signal
            ui_set_battery(78, false, true);   // mock battery
            ui_set_date("08 Jun 2026");        // mock date
            // The SHAPE main.cpp:3227 actually sends, coordinate tail included. It used to
            // stop at the IP, which is the reason the run-on address line was never visible
            // here: the real string is 24 characters longer and overflows the dial, the mock
            // very nearly fit. A mock shorter than the thing it stands in for hides exactly
            // the faults it exists to catch.
            settingsview::setNetInfo("Configure at " ORB_MDNS_ADDR "\n192.168.1.42");
            settingsview::setHomeCoords(28.53830, -81.37920, true);   // the Location readout
        }
        // fulfil route lookups with a mock (the sim has no network)
        char wc[12];
        if (route_pending(wc, sizeof(wc))) {
            static const char *cities[] = { "Madrid", "London", "Paris", "Berlin",
                                            "Rome", "Lisbon", "Amsterdam", "Dublin" };
            int h = 0;
            for (const char *p = wc; *p; ++p) h += (unsigned char)*p;
            route_store(wc, cities[h % 8], cities[(h / 2 + 3) % 8]);
        }
        // Same place main.cpp calls it: the crank steps on the loop's clock, not on a timer.
        // The simulator has to make this call too, or --windshot photographs a gauge that
        // nothing ever advanced.
        wind_notice::animate();
        lv_timer_handler();

        if (g_composite) {   // draw the Orb frame + live lens + control buttons
            present_composite(now);
            static bool fshotDone = false;
            const char *fshot = getenv("SIM_FRAMESHOT");   // one composite screenshot, then exit (alignment check)
            if (fshot && !fshotDone && now - start > 2500) {
                fshotDone = true;
                app_shell::selectApp(app_shell::APP_FLIGHT); ui_show_view(0);   // radar: content reaches the screen edge (best alignment check)
                lv_refr_now(NULL); present_composite(now);
                int ow, oh; SDL_GetRendererOutputSize(s_ren, &ow, &oh);
                SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 24, SDL_PIXELFORMAT_RGB24);
                if (surf) {
                    SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_RGB24, surf->pixels, surf->pitch);
                    SDL_SaveBMP(surf, fshot); SDL_FreeSurface(surf);
                    printf("[sim] saved composite %s\n", fshot);
                }
                run = false;
            }
            // one-off: grab whatever's on screen right now (Clock is the boot app, index 0,
            // already showing) — temporary dev tool, same idea as SIM_FRAMESHOT above.
            static bool cshotDone = false;
            const char *cshot = getenv("SIM_CLOCKSHOT");
            // SIM_SHOT_APP picks which app to photograph instead of whatever booted.
            // Anything past the radar is otherwise unreachable in a headless run, which is
            // exactly when a picture of one is wanted. Switched well before the shot rather
            // than in the same pass: selecting an app starts a transition, and a capture
            // taken immediately photographs the screen being left behind.
            static bool shotAppPicked = false;
            if (cshot && !shotAppPicked && now - start > 3000) {
                shotAppPicked = true;
                if (const char *which = getenv("SIM_SHOT_APP")) app_shell::selectApp(atoi(which));
            }
            if (cshot && !cshotDone && now - start > 5000) {
                cshotDone = true;
                lv_refr_now(NULL); present_composite(now);
                int ow, oh; SDL_GetRendererOutputSize(s_ren, &ow, &oh);
                SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 24, SDL_PIXELFORMAT_RGB24);
                if (surf) {
                    SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_RGB24, surf->pixels, surf->pitch);
                    SDL_SaveBMP(surf, cshot); SDL_FreeSurface(surf);
                    printf("[sim] saved clock shot %s\n", cshot);
                }
                run = false;
            }
        }

        // headless screenshot mode: grab the boot splash early (before it fades)
        static bool splashSaved = false;
        if (shotPath && !splashSaved && now - start > 900) {
            splashSaved = true;
            lv_refr_now(NULL);
            SDL_RenderClear(s_ren); SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
            int ow, oh; SDL_GetRendererOutputSize(s_ren, &ow, &oh);
            SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
            if (surf) {
                SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
                char path[300]; snprintf(path, sizeof(path), "%s-splash.bmp", shotPath);
                SDL_SaveBMP(surf, path); SDL_FreeSurface(surf);
                printf("[sim] saved %s\n", path);
            }
        }

        // headless capture of the firmware-update overlay (--updateshot <path>) or the
        // ready notice (--readyshot <path>). Same block: both are the same panel.
        static bool updateSaved = false;
        // Later than the other captures: the boot splash holds for about two seconds and
        // then fades, and at 1800 ms this photographed the splash instead of the screen.
        if (wifiShot && !updateSaved && now - start > 6000) {
            updateSaved = true;
            char path[300];
            app_shell::selectApp(app_shell::APP_SETTINGS);
            app_shell::setCaptured(true);
            settingsview::openWifiSetupPrompt();      // screen 1, on-device row selected
            lv_timer_handler(); lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-1-choice-a", wifiShot);
            sim_save_frame(path);
            settingsview::onTurn(1);                  // move to "Use my phone instead"
            lv_timer_handler(); lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-2-choice-b", wifiShot);
            sim_save_frame(path);
            settingsview::onPress();                  // screen 2
            lv_timer_handler(); lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-3-phone", wifiShot);
            sim_save_frame(path);
            // UX-024's notice, captured from the same run: on hardware it needs a device
            // with the card physically pulled, which is a worse way to check a layout.
            // The About page, because it is the one screen that shows the three live splash
            // lines — version, address and credits — which is what changed.
            settingsview::openAboutPage();
            for (int i = 0; i < 8; ++i) { SDL_Delay(40); lv_tick_inc(40); lv_timer_handler(); }
            lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-0-about", wifiShot);
            sim_save_frame(path);
            settingsview::openNoSdCardNotice(false);
            lv_timer_handler(); lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-4-nosd", wifiShot);
            sim_save_frame(path);

            // The network list, with the fake scan above in it. Two frames are not needed;
            // one shows a short name selected and a long one truncated beside it.
            settingsview::openWifiSetupPrompt();
            settingsview::onPress();                  // "Choose a network here" -> the list
            // Real time has to pass, not just handler calls: wifi_tick is a 300 ms LVGL
            // timer and pumping without advancing the clock never fires it, which is how
            // the first render of this frame photographed "Scanning..." instead of a list.
            // lv_tick_inc explicitly, not just SDL_Delay. The simulator advances LVGL's
            // clock once per pass of its main loop (see lv_tick_inc below), and this block
            // runs inside that pass — so sleeping alone leaves the clock frozen and the
            // 300 ms wifi_tick never fires. Two renders of this frame photographed
            // "Scanning..." before that was the answer rather than the timer period.
            for (int i = 0; i < 16; ++i) { SDL_Delay(60); lv_tick_inc(60); lv_timer_handler(); }
            lv_timer_handler(); lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-5-list", wifiShot);
            sim_save_frame(path);

            // ...and the password strip, part way through a word, with a letter selected.
            settingsview::onPress();                  // pick the highlighted network
            for (int i = 0; i < 6; ++i) { SDL_Delay(40); lv_tick_inc(40); lv_timer_handler(); }
            // OK selected, with DEL and Back either side of it. Deterministic because the
            // strip index is 0 on entry and the strip wraps: two detents left is Back, then
            // OK. This is the frame that shows whether the three word-keys crowd each other,
            // which a strip of single letters never would.
            settingsview::onTurn(-1); settingsview::onTurn(-1);
            lv_timer_handler(); lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-6-password-ok", wifiShot);
            sim_save_frame(path);
            // ...and part way through a word, with a letter selected.
            settingsview::onTurn(1); settingsview::onTurn(1);   // back to the letters
            for (int i = 0; i < 7; ++i) { settingsview::onTurn(1); settingsview::onPress(); }
            settingsview::onTurn(5);
            lv_timer_handler(); lv_refr_now(NULL);
            snprintf(path, sizeof(path), "%s-7-password-letter", wifiShot);
            sim_save_frame(path);
            run = false;
        }
        if ((updateShot || readyShot || bakeShot) && !updateSaved && now - start > 1800) {
            updateSaved = true;
            if (readyShot)     update_ui::ready(true);           // the after-an-update variant
            else if (bakeShot) { update_ui::bake_begin(12); update_ui::bake_progress("clock_plate.png", 3, 12); }
            else               update_ui::firmware_incoming();   // paints and calls lv_refr_now itself
            sim_save_frame(readyShot ? readyShot : bakeShot ? bakeShot : updateShot);
            run = false;
        }

        // --windshot: wind it down, shoot; wind it part way, shoot; finish the wind, shoot.
        static int windStep = 0;
        static Uint32 windAt = 0;
        if (windShot) {
            char path[300];
            auto detent = [&]() { input_router::dispatch(1, false); lv_timer_handler(); lv_refr_now(NULL); };
            // The crank and the gauge CHASE the knob now rather than snapping to it, so a
            // screenshot taken the instant the detents land photographs the chase part way
            // rather than the state under test. Let the animation settle first: half a second
            // of real time, which is well past the point it arrives.
            auto settle = [&]() {
                // lv_tick_inc EXPLICITLY, not just SDL_Delay. The simulator advances LVGL's
                // clock once per pass of its main loop, and this runs inside one pass, so
                // without it the animation timer never fires and the shot is of a gauge that
                // has not moved. Same trap the --wifishot block documents a few lines up.
                for (int i = 0; i < 16; ++i) {
                    SDL_Delay(35); lv_tick_inc(35);
                    wind_notice::animate();
                    lv_timer_handler();
                }
                lv_refr_now(NULL);
            };
            if (windStep == 0 && app_shell::count() > 0 && now - start > 3000) {
                // No stored wind exists here (NVS is device-only), so a theme that asks for
                // a mainspring reports run down straight away, which is the state under
                // test and also what a real Orb does the first time a design switches this
                // on: it wants winding before it will run.
                clock_wind::applyTheme(true, 86400, 5, false, true);
                app_shell::selectApp(app_shell::APP_CLOCK);
                lv_timer_handler();
                wind_notice::tick();
                lv_timer_handler(); lv_refr_now(NULL);
                snprintf(path, sizeof(path), "%s-asking.bmp", windShot);
                sim_save_frame(path);
                printf("[sim] --windshot: a run-down clock asks to be wound: %s\n",
                       wind_notice::showing() ? "PASS" : "FAIL");
                // The wrong way is a crown that slips, and it must not creep the gauge.
                input_router::dispatch(-1, false); lv_timer_handler();
                printf("[sim] --windshot: turning back winds nothing: %s (%d)\n",
                       clock_wind::progress() == 0 ? "PASS" : "FAIL", clock_wind::progress());
                windStep = 1; windAt = now;
            } else if (windStep == 1 && now - windAt > 400) {
                for (int k = 0; k < clock_wind::detentsForFullWind() / 2; ++k) detent();
                settle();
                snprintf(path, sizeof(path), "%s-half.bmp", windShot);
                sim_save_frame(path);
                printf("[sim] --windshot: half wound, gauge at %d of %d: %s\n",
                       clock_wind::progress(), clock_wind::detentsForFullWind(),
                       wind_notice::showing() ? "PASS" : "FAIL");
                windStep = 2; windAt = now;
            } else if (windStep == 2 && now - windAt > 400) {
                for (int k = 0; k < clock_wind::detentsForFullWind(); ++k) detent();
                wind_notice::tick();
                lv_timer_handler(); lv_refr_now(NULL);
                snprintf(path, sizeof(path), "%s-wound.bmp", windShot);
                sim_save_frame(path);
                printf("[sim] --windshot: the fifth turn puts the clock back: %s\n",
                       (!wind_notice::showing() && !clock_wind::stopped()) ? "PASS" : "FAIL");
                printf("[sim] --windshot: and it is running again, charge %.2f\n", clock_wind::charge());
                // The wind screen HIDES the clock rather than covering it, which is what made
                // it fast, and a dismiss that forgot to unhide would leave the Orb showing
                // nothing at all. Not a cosmetic failure: a black round object with no way
                // back. Checked here because it is not visible in a screenshot of a screen
                // that is meant to be full of clock either way.
                printf("[sim] --windshot: the clock is visible again afterwards: %s\n",
                       (lv_scr_act() && !lv_obj_has_flag(lv_scr_act(), LV_OBJ_FLAG_HIDDEN))
                           ? "PASS" : "FAIL");
                run = false;
            }
        }

        // --knobshot: press on the clock, shoot; press again, shoot.
        static int knobStep = 0;
        static Uint32 knobAt = 0;
        // THE ROCK LEAVES EVERY SCREEN, Settings included.
        //
        // Settings captures the knob for its list, and for a while that also switched the rock
        // off there, so the one gesture the Orb teaches for reaching the menu did nothing on
        // one screen. Reversed 2026-09-11 at Zion's request. This is the assertion that keeps
        // it reversed: a captured screen, a rock, and the switcher must be open afterwards.
        //
        // Through simknob rather than straight at the router, because the rock is decided in
        // the knob driver from detent timing, and that is the thing under test here.
        static int rockStep = 0;
        if (rockShot) {
            auto pump = [&]() {
                const int32_t kd = knob::takeDelta();
                const bool pr = knob::takePress();
                input_router::dispatch((int)kd, pr);
                lv_timer_handler();
            };
            if (rockStep == 0 && app_shell::count() > 0 && now - start > 3000) {
                if (app_shell::browsing()) { simknob::injectPress(true, now); simknob::injectPress(false, now); pump(); }
                app_shell::selectApp(app_shell::APP_SETTINGS);
                lv_timer_handler(); lv_refr_now(NULL);
                printf("[sim] --rockshot: on Settings, captured=%d browsing=%d\n",
                       (int)app_shell::captured(), (int)app_shell::browsing());
                printf("[sim] --rockshot: Settings has the knob: %s\n", app_shell::captured() ? "PASS" : "FAIL");
                rockStep = 1;
            } else if (rockStep == 1 && now - start > 3600) {   // past the rock window, so the
                simknob::injectTurn(-1); pump();                 // switch itself cannot count
                SDL_Delay(120); lv_tick_inc(120);
                simknob::injectTurn(+1); pump();
                lv_timer_handler(); lv_refr_now(NULL);
                char path[300];
                snprintf(path, sizeof(path), "%s-rocked.bmp", rockShot);
                sim_save_frame(path);
                printf("[sim] --rockshot: a rock on Settings opens the switcher: %s (browsing=%d)\n",
                       app_shell::browsing() ? "PASS" : "FAIL", (int)app_shell::browsing());
                run = false;
            }
        }

        if (knobShot) {
            // Straight at the router, the way the other harnesses in this file drive it.
            // Going through simknob would queue the edge for a poll that runs elsewhere in
            // this loop, and the knob driver is not what is under test here: the rock
            // detector already has its own selftest above. What this checks is the routing,
            // from "a press nothing handled" to the panel and back.
            auto knobPress = [&]() {
                input_router::dispatch(0, true);
                lv_timer_handler(); lv_refr_now(NULL);
            };
            char path[300];
            // Waits for the ROSTER, not for a stopwatch. The first version fired at 2500 ms,
            // before any app had registered, so pressCurrent() found an empty shell rather
            // than a clock that ignores presses. It passed, and it was testing nothing.
            if (knobStep == 0 && app_shell::count() > 0 && now - start > 3000) {
                // Whatever the boot left up has to be gone first, or this photographs the
                // splash with a panel over it and proves nothing about the clock.
                printf("[sim] --knobshot: before the press, app=\"%s\" (%d of %d) browsing=%d awaitingAck=%d\n",
                       app_shell::name() ? app_shell::name() : "?", app_shell::index(),
                       app_shell::count(), (int)app_shell::browsing(), (int)update_ui::awaitingAck());
                if (app_shell::browsing()) knobPress();
                // Explicitly, rather than trusting whatever the boot happened to leave up.
                // The clock is the screen this feature is about: it is the first thing a new
                // Orb shows and the only launch-one app with no press handler.
                app_shell::selectApp(app_shell::APP_CLOCK);
                lv_timer_handler(); lv_refr_now(NULL);
                knobPress();
                snprintf(path, sizeof(path), "%s-shown.bmp", knobShot);
                sim_save_frame(path);
                printf("[sim] --knobshot: press on the clock raised the panel: %s\n",
                       knob_help::showing() ? "PASS" : "FAIL");
                knobStep = 1; knobAt = now;
            } else if (knobStep == 1 && now - knobAt > 600) {
                // BOTH inputs, because the panel claims both on its own bottom line. A turn
                // that failed to clear it would strand somebody on a screen whose only
                // instruction had just been ignored, and only a press was ever checked here.
                knobPress();
                printf("[sim] --knobshot: a press dismissed it: %s\n",
                       !knob_help::showing() ? "PASS" : "FAIL");
                knobPress();
                printf("[sim] --knobshot: it came back for a second press: %s\n",
                       knob_help::showing() ? "PASS" : "FAIL");
                input_router::dispatch(1, false);   // one detent, no press
                lv_timer_handler(); lv_refr_now(NULL);
                printf("[sim] --knobshot: a turn dismissed it too: %s\n",
                       !knob_help::showing() ? "PASS" : "FAIL");
                snprintf(path, sizeof(path), "%s-gone.bmp", knobShot);
                sim_save_frame(path);
                printf("[sim] --knobshot: back on \"%s\"\n", app_shell::name() ? app_shell::name() : "?");
                run = false;
            }
        }

        // --newsshot: turn, turn, shoot; press, wait for the gateway, shoot.
        //
        // Wall-clock stepped rather than frame-counted because the second half genuinely
        // waits on the network: the brief is a real request to the real worker, and a state
        // machine that fires on frame numbers would photograph "Getting the story..." on a
        // slow morning and call it a pass.
        static int wxStep = 0;
        static Uint32 wxAt = 0;
        if (wxShot) {
            if (wxStep == 0 && now - start > 3000) {
#if APPS_LAUNCH_ONE
                // The weather map is not on this build's roster (CUT-01), so there is
                // nothing for this harness to photograph. Said rather than silently
                // capturing whatever screen happens to be up, which is how the --shot
                // harness quietly photographed the Clock for six weeks.
                printf("[sim] --wxshot: the weather map is not in this build "
                       "(APPS_LAUNCH_ONE in config.h). Nothing to capture.\n");
                run = false;
#else
                app_shell::selectApp(app_shell::APP_WEATHER);
#endif
                wxStep = 1; wxAt = now;
            } else if (wxStep == 1 && now - wxAt > 6000) {
                char path[300]; snprintf(path, sizeof(path), "%s-a.bmp", wxShot);
                sim_save_frame(path);
                wxStep = 2; wxAt = now;
            } else if (wxStep == 2 && now - wxAt > 1200) {
                char path[300]; snprintf(path, sizeof(path), "%s-b.bmp", wxShot);
                sim_save_frame(path);
                run = false;
            }
        }

        static int setStep = 0;
        static Uint32 setAt = 0;
        if (setShot) {
            if (setStep == 0 && now - start > 2500) {
                app_shell::selectApp(app_shell::APP_SETTINGS);
                setStep = 1; setAt = now;
            } else if (setStep == 1 && now - setAt > 1200) {
                // All the way to the bottom of the ten-row list, which is where every row
                // above the last two used to pile up.
                for (int q = 0; q < 12; ++q) input_router::dispatch(1, false);
                setStep = 2; setAt = now;
            } else if (setStep == 2 && now - setAt > 600) {
                char path[300]; snprintf(path, sizeof(path), "%s-bottom.bmp", setShot);
                sim_save_frame(path);
                // Back up three rows from Back to Theme and open it, so the picker gets
                // captured too. Two themes on a card can carry the same display name, and
                // two identical rows with no way to tell them apart is the thing this
                // second shot exists to check.
                for (int q = 0; q < 3; ++q) input_router::dispatch(-1, false);
                setStep = 3; setAt = now;
            } else if (setStep == 3 && now - setAt > 400) {
                input_router::dispatch(0, true);
                setStep = 4; setAt = now;
            } else if (setStep == 4 && now - setAt > 800) {
                char path[300]; snprintf(path, sizeof(path), "%s-themes.bmp", setShot);
                sim_save_frame(path);
                run = false;
            }
        }

        static int newsStep = 0;
        static Uint32 newsAt = 0;
        if (newsShot) {
            if (newsStep == 0 && now - start > 2500) {
                app_shell::selectApp(app_shell::APP_INTEL);
                printf("[newsshot] count=%d idx=%d name=%s\n", app_shell::count(), app_shell::index(), app_shell::name());
                for (int q = 0; q < app_shell::count(); ++q)
                    printf("[newsshot]   %d: %s%s\n", q, app_shell::nameAt(q), app_shell::hiddenAt(q) ? " (hidden)" : "");
                newsStep = 1; newsAt = now;
            } else if (newsStep == 1 && now - newsAt > 3500) {
                // Two detents: the selection lands on the third headline, which is the one
                // arrangement that shows a dimmed row both above and below it.
                input_router::dispatch(1, false);
                input_router::dispatch(1, false);
                newsStep = 2; newsAt = now;
            } else if (newsStep == 2 && now - newsAt > 400) {
                char path[300]; snprintf(path, sizeof(path), "%s-list.bmp", newsShot);
                sim_save_frame(path);
                input_router::dispatch(0, true);      // press: open the briefing
                newsStep = 3; newsAt = now;
            } else if (newsStep == 3 && now - newsAt > 6000) {
                char path[300]; snprintf(path, sizeof(path), "%s-brief.bmp", newsShot);
                sim_save_frame(path);
                run = false;
            }
        }

        // SIM_APP=<name or index>: start on a chosen app instead of whatever comes up first.
        // Added for the moving background (THEME_CAPS 55), which lives on the clock and so
        // could not be watched at all by a --gif capture that always filmed the radar. Useful
        // beyond that: any screen that has to be watched MOVING, rather than photographed
        // once, needs a way to be the one on screen while it is filmed.
        {
            // Checked every pass rather than set once. The splash finishes on its own clock
            // and puts the shell back on its own choice afterwards, so a single selection
            // made while the splash was still up was quietly undone and the capture filmed
            // whatever the shell preferred. Re-asserting costs a string compare a frame.
            if (now - start > 2500) {
                if (const char *want = getenv("SIM_APP")) {
                    if (strcasecmp(app_shell::name(), want) != 0) {
                    bool done = false;
                    for (int i = 0; i < app_shell::count() && !done; ++i) {
                        app_shell::selectApp(i);
                        if (!strcasecmp(app_shell::name(), want)) done = true;
                    }
                    if (!done) {
                        const int idx = atoi(want);
                        app_shell::selectApp(idx >= 0 && idx < app_shell::count() ? idx : 0);
                    }
                    if (app_shell::index() == app_shell::APP_CLOCK) clockview::refresh();
                    lv_timer_handler();
                    }
                }
            }
        }

        // animated GIF capture (--gif <prefix>): grab frames after the splash fades
        static Uint32 lastGif = 0;
        static int gifFrame = 0;
        if (gifPath && now - start > 3000 && now - lastGif >= 55) {
            lastGif = now;
            if (gifFrame >= 60) { run = false; }
            else {
                SDL_RenderClear(s_ren); SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
                int ow, oh; SDL_GetRendererOutputSize(s_ren, &ow, &oh);
                SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
                if (surf) {
                    SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
                    char path[300]; snprintf(path, sizeof(path), "%s-%03d.bmp", gifPath, gifFrame);
                    SDL_SaveBMP(surf, path); SDL_FreeSurface(surf);
                }
                gifFrame++;
            }
        }

        // headless screenshot mode (--shot <prefix>): settle, then grab all views/themes
        if (shotPath && now - start > 4000) {
            for (int k = 0; k < 150; ++k) {              // fast-forward to build up the flow map
                mock_step(1.0);
                radar::update(g_mockAcs, g_set);
            }
            radar::select(0);                            // select an aircraft so the card shows
            ui_on_data_updated();
            { char wc[12]; if (route_pending(wc, sizeof(wc))) route_store(wc, "Madrid", "London"); }
            ui_on_data_updated();                        // pick up the mock route for the card
            int ow, oh;
            SDL_GetRendererOutputSize(s_ren, &ow, &oh);
            // View indices are tile ids: 0 = Flight Tracker, 1 = Weather Radar. The old
            // "list" and "stats" shots went with those screens when touch was removed,
            // and Weather moved from tile 3 down to tile 1.
            struct Shot { const char *name; int view; int theme; bool forecast; };
            const Shot shots[5] = {
                { "aviator", 0, THEME_AVIATOR, false },
                { "orb", 0, THEME_ORB, false },
                { "military",0, THEME_MILITARY, false },
                { "weather", 1, THEME_AVIATOR, false },
                { "forecast",1, THEME_AVIATOR, true },
            };
            for (int v = 0; v < (int)(sizeof(shots) / sizeof(shots[0])); ++v) {
                radar::setTheme(shots[v].theme);
                ui_set_weather_forecast(shots[v].forecast);
                ui_show_view(shots[v].view);
                lv_refr_now(NULL);                       // force the view into the buffer
                SDL_RenderClear(s_ren);
                SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
                SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
                if (surf) {
                    SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, surf->pixels, surf->pitch);
                    char path[300];
                    snprintf(path, sizeof(path), "%s-%s.bmp", shotPath, shots[v].name);
                    SDL_SaveBMP(surf, path);
                    SDL_FreeSurface(surf);
                    printf("[sim] saved %s\n", path);
                }
            }
            radar::setTheme(THEME_AVIATOR);

            // Clock: whichever face the active theme resolves to. This used to walk all
            // three stock faces by calling the knob-push handler between shots, back when a
            // press cycled them. Pressing does nothing on this screen now — the face is a
            // property of the theme, not something to flip through — so there is one shot.
            clockview::init();
            lv_scr_load(clockview::screen());
            {
                // The canvas is taken in onEnter() and the face is painted by a once-a-second
                // tick, neither of which has happened at this point, so the capture below
                // used to be a black disc every time.
                clockview::onEnter();
                clockview::refresh();
                lv_timer_handler();
                lv_refr_now(NULL);
                SDL_RenderClear(s_ren);
                SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
                SDL_Surface *fsurf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
                if (fsurf) {
                    SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, fsurf->pixels, fsurf->pitch);
                    char path[300];
                    snprintf(path, sizeof(path), "%s-clock.bmp", shotPath);
                    SDL_SaveBMP(fsurf, path);
                    SDL_FreeSurface(fsurf);
                    printf("[sim] saved %s\n", path);
                }
            }

            // App shell: register the real six apps (Intel/Surveillance get a plain
            // placeholder screen here, they need WiFi/SD not present in this desktop
            // build) so the switcher overlay and Settings render with the real lineup.
            lv_obj_t *unavailScreen1 = lv_obj_create(NULL);
            lv_obj_set_style_bg_color(unavailScreen1, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(unavailScreen1, LV_OPA_COVER, 0);
            lv_obj_t *unavailScreen2 = lv_obj_create(NULL);
            lv_obj_set_style_bg_color(unavailScreen2, lv_color_black(), 0);
            lv_obj_set_style_bg_opa(unavailScreen2, LV_OPA_COVER, 0);
            settingsview::init();
            app_shell::add(clockview::screen(), "Clock");
            app_shell::add(radarScreen, "Flight Tracker", nullptr, nullptr, false, []() { ui_show_view(0); });
            app_shell::add(radarScreen, "Weather Radar", nullptr, nullptr, false, []() { wx_map_prepare(g_set.homeLat, g_set.homeLon, 0); ui_weather_art_attach(); ui_show_view(1); });
            app_shell::add(unavailScreen1, "News");
            app_shell::add(unavailScreen2, "Surveillance");
            app_shell::add(settingsview::screen(), "Settings", settingsview::onPress, settingsview::onTurn, true, settingsview::onEnter, settingsview::onExit);
            app_shell::begin();

            // Settings: jump straight there, no slide, and grab the base menu list.
            //
            // By position, NOT app_shell::APP_SETTINGS. This harness registers its own
            // reduced roster above — six entries, two of them placeholders, no Stock
            // Ticker — so the Slot enum does not describe it. The enum jump used to work
            // here purely because APP_SETTINGS was 5 and this list also happened to put
            // Settings at 5; the moment the enum was corrected for the device's real
            // roster, that became an out-of-range no-op and this screenshot would have
            // quietly captured the Clock instead, with nothing in the log to say so.
            // Settings is the last app registered above, and that is what is asserted here.
            app_shell::selectApp(app_shell::count() - 1);
            lv_timer_handler();
            lv_refr_now(NULL);
            SDL_RenderClear(s_ren);
            SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
            SDL_Surface *setSurf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
            if (setSurf) {
                SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, setSurf->pixels, setSurf->pitch);
                char path[300]; snprintf(path, sizeof(path), "%s-settings.bmp", shotPath);
                SDL_SaveBMP(setSurf, path); SDL_FreeSurface(setSurf);
                printf("[sim] saved %s\n", path);
            }

            // Menu (app-switcher) overlay: land on Flight Tracker so both neighbours
            // (Clock, Weather Radar) show in the strip, then open the switcher.
            app_shell::selectApp(app_shell::APP_FLIGHT);
            app_shell::openSwitcher();
            lv_timer_handler();
            lv_refr_now(NULL);
            SDL_RenderClear(s_ren);
            SDL_RenderCopy(s_ren, s_tex, NULL, NULL);
            SDL_Surface *menuSurf = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ARGB8888);
            if (menuSurf) {
                SDL_RenderReadPixels(s_ren, NULL, SDL_PIXELFORMAT_ARGB8888, menuSurf->pixels, menuSurf->pitch);
                char path[300]; snprintf(path, sizeof(path), "%s-menu.bmp", shotPath);
                SDL_SaveBMP(menuSurf, path); SDL_FreeSurface(menuSurf);
                printf("[sim] saved %s\n", path);
            }

            run = false;
        }
        SDL_Delay(5);
    }

    if (s_frameTex) SDL_DestroyTexture(s_frameTex);
    SDL_DestroyTexture(s_tex);
    SDL_DestroyRenderer(s_ren);
    SDL_DestroyWindow(s_win);
    SDL_Quit();
    return 0;
}
