#include "locmap.h"

#ifdef ARDUINO
#include <Arduino.h>
#include <WiFi.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <new>
#include <stdio.h>
#include "config.h"
#include "net_fetch.h"
// Before PNGdec on purpose (see custom_sprite.cpp): its bundled zlib leaks `#define local static`.
#include <PNGdec.h>

namespace {

constexpr int Z = 15;                 // about 3.7 m per pixel at mid latitudes: streets, not regions
constexpr int W = 466, H = 466;
constexpr int TILE = 256;

volatile locmap::State s_state = locmap::IDLE;
volatile bool s_cancel = false;
uint16_t     *s_buf = nullptr;
lv_img_dsc_t  s_dsc;
double s_lat, s_lon; uint32_t s_bg, s_tone;
bool   s_radar = false; double s_radiusKm = 0;
// A request that arrived while the previous one was still running: started when it ends.
bool   s_pend = false, s_pendRadar = false; double s_pLat, s_pLon, s_pRadius; uint32_t s_pBg, s_pTone;
void   mapTask(void *);
void   launch();
PNG   *s_png = nullptr;
// Per-tile placement, read by the PNG line callback.
int    s_ox = 0, s_oy = 0;
lv_color_t s_cBg, s_cTone;

// Recolour one OSM pixel into the theme: paper -> bg, ink -> tone. strength caps how far toward
// the tone it may go (255 = full, lower for a backdrop that must stay quiet).
uint16_t shade(uint16_t p, int fade, int strength) {
    const int r = (p >> 11) << 3, g = ((p >> 5) & 63) << 2, b = (p & 31) << 3;
    const int L = (r * 77 + g * 150 + b * 29) >> 8;          // 0 dark .. 255 paper
    int amt = (255 - L) * 3 / 2; if (amt > 255) amt = 255;   // lift faint casings; land stays near the background
    amt = amt * (255 - fade) / 255;
    amt = amt * strength / 255;
    return lv_color_mix(s_cTone, s_cBg, (lv_opa_t)amt).full;
}
uint16_t *s_tileBuf = nullptr;
int onTileLine(PNGDRAW *d) {
    if (!s_tileBuf || d->y >= TILE) return 1;
    s_png->getLineAsRGB565(d, s_tileBuf + d->y * TILE, PNG_RGB565_LITTLE_ENDIAN, 0x00000000);
    return 1;
}

int onLine(PNGDRAW *d) {
    const int cy = s_oy + d->y;
    if (cy < 0 || cy >= H) return 1;
    uint16_t line[TILE];
    s_png->getLineAsRGB565(d, line, PNG_RGB565_LITTLE_ENDIAN, 0x00000000);
    // Fade the lower part toward the background so the coordinates stay readable over streets.
    int fade = 0;
    if (cy > 250) fade = (cy - 250) * 255 / 50; if (fade > 190) fade = 190;
    for (int x = 0; x < d->iWidth; ++x) {
        const int cx = s_ox + x;
        if (cx < 0 || cx >= W) continue;
        s_buf[cy * W + cx] = shade(line[x], fade, 255);
    }
    return 1;
}

void worldPx(double lat, double lon, double *px, double *py) {
    const double n = (double)(1 << Z);
    const double rad = lat * M_PI / 180.0;
    *px = (lon + 180.0) / 360.0 * n * TILE;
    *py = (1.0 - log(tan(rad) + 1.0 / cos(rad)) / M_PI) / 2.0 * n * TILE;
}

void finish(locmap::State st) {
    if (st != locmap::READY || s_cancel) {
        if (s_buf) { heap_caps_free(s_buf); s_buf = nullptr; }
        s_state = s_cancel ? locmap::IDLE : locmap::FAILED;
    } else {
        s_state = locmap::READY;
    }
    s_cancel = false;
    if (s_pend) {
        s_pend = false;
        s_lat = s_pLat; s_lon = s_pLon; s_bg = s_pBg; s_tone = s_pTone; s_radar = s_pendRadar; s_radiusKm = s_pRadius;
        s_state = locmap::RUNNING;
        launch();
    }
    vTaskDelete(nullptr);
}

void mapTask(void *) {
    s_cBg = lv_color_hex(s_bg); s_cTone = lv_color_hex(s_tone);
    s_buf = (uint16_t *)heap_caps_malloc((size_t)W * H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_buf) { Serial.println("[locmap] no PSRAM"); finish(locmap::FAILED); return; }
    for (int i = 0; i < W * H; ++i) s_buf[i] = s_cBg.full;
    if (!s_png) {
        void *mem = heap_caps_malloc(sizeof(PNG), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!mem) { finish(locmap::FAILED); return; }
        s_png = new (mem) PNG();
    }
    if (s_radar) {
        // ---- Weather backdrop: lower zoom, resampled to the radar's scale -------------------
        const int Zr = (int)lround(log2(156543.03 * cos(s_lat * M_PI / 180.0) / (s_radiusKm * 1000.0 / 178.0)));
        const int zr = Zr < 4 ? 4 : (Zr > 12 ? 12 : Zr);
        const double mppZ = 156543.03 * cos(s_lat * M_PI / 180.0) / (double)(1 << zr);   // metres per tile pixel
        const double k = (s_radiusKm * 1000.0 / 178.0) / mppZ;                           // tile px per canvas px
        double cwx, cwy;
        { const double n = (double)(1 << zr), rad = s_lat * M_PI / 180.0;
          cwx = (s_lon + 180.0) / 360.0 * n * TILE; cwy = (1.0 - log(tan(rad) + 1.0 / cos(rad)) / M_PI) / 2.0 * n * TILE; }
        const int X0 = locmap::RADAR_X0, X1 = X0 + 360;
        const double wLeft = cwx + (X0 - 233) * k, wRight = cwx + (X1 - 233) * k;
        const double wTop  = cwy + (X0 - 233) * k, wBot   = cwy + (X1 - 233) * k;
        const int rtx0 = (int)floor(wLeft / TILE), rtx1 = (int)floor(wRight / TILE);
        const int rty0 = (int)floor(wTop / TILE),  rty1 = (int)floor(wBot / TILE);
        const int rn = 1 << zr;
        uint16_t *tb = (uint16_t *)heap_caps_malloc(TILE * TILE * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!tb) { Serial.println("[locmap] radar: no tile buffer"); finish(locmap::FAILED); return; }
        s_tileBuf = tb;
        int got = 0, tried = 0;
        for (int ty = rty0; ty <= rty1 && !s_cancel; ++ty) {
            for (int tx = rtx0; tx <= rtx1 && !s_cancel; ++tx) {
                if (ty < 0 || ty >= rn) continue;
                const int txw = ((tx % rn) + rn) % rn;
                char url[96];
                snprintf(url, sizeof(url), "https://tile.openstreetmap.org/%d/%d/%d.png", zr, txw, ty);
                ++tried;
                uint8_t *img = nullptr; size_t len = 0;
                if (!net_fetch_psram(url, ORB_USER_AGENT, &img, &len, 120000, 4000, 9000)) { Serial.printf("[locmap] fetch failed %s\n", url); continue; }
                bool ok = false;
                if (s_png->openRAM(img, len, onTileLine) == PNG_SUCCESS) { ok = s_png->decode(nullptr, 0) == PNG_SUCCESS; s_png->close(); }
                heap_caps_free(img);
                if (!ok) continue;
                ++got;
                // Every canvas pixel whose world position lands in this tile samples it.
                for (int dy = X0; dy < X1; ++dy) {
                    const double wyp = cwy + (dy - 233) * k;
                    const int sy = (int)floor(wyp) - ty * TILE;
                    if (sy < 0 || sy >= TILE) continue;
                    for (int dx = X0; dx < X1; ++dx) {
                        const double wxp = cwx + (dx - 233) * k;
                        const int sx = (int)floor(wxp) - tx * TILE;
                        if (sx < 0 || sx >= TILE) continue;
                        s_buf[dy * W + dx] = shade(tb[sy * TILE + sx], 0, 125);
                    }
                }
            }
        }
        heap_caps_free(tb); s_tileBuf = nullptr;
        Serial.printf("[locmap] radar z%d %d/%d tiles (%.1f km)\n", zr, got, tried, s_radiusKm);
        s_dsc.header.always_zero = 0; s_dsc.header.w = W; s_dsc.header.h = H;
        s_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
        s_dsc.data_size = (uint32_t)W * H * 2; s_dsc.data = (const uint8_t *)s_buf;
        finish(got > 0 ? locmap::READY : locmap::FAILED);
        return;
    }
    double wx, wy; worldPx(s_lat, s_lon, &wx, &wy);
    const double left = wx - locmap::PIN_X, top = wy - locmap::PIN_Y;     // canvas origin in world px
    const int tx0 = (int)floor(left / TILE), tx1 = (int)floor((left + W - 1) / TILE);
    const int ty0 = (int)floor(top / TILE),  ty1 = (int)floor((top + H - 1) / TILE);
    const int nmax = 1 << Z;
    int got = 0, tried = 0;
    for (int ty = ty0; ty <= ty1 && !s_cancel; ++ty) {
        for (int tx = tx0; tx <= tx1 && !s_cancel; ++tx) {
            if (ty < 0 || ty >= nmax) continue;
            const int txw = ((tx % nmax) + nmax) % nmax;
            char url[96];
            snprintf(url, sizeof(url), "https://tile.openstreetmap.org/%d/%d/%d.png", Z, txw, ty);
            ++tried;
            uint8_t *img = nullptr; size_t len = 0;
            if (!net_fetch_psram(url, ORB_USER_AGENT, &img, &len, 120000, 4000, 9000)) { Serial.printf("[locmap] fetch failed %s\n", url); continue; }
            s_ox = (int)lround(tx * (double)TILE - left);
            s_oy = (int)lround(ty * (double)TILE - top);
            if (s_png->openRAM(img, len, onLine) == PNG_SUCCESS) {
                if (s_png->decode(nullptr, 0) == PNG_SUCCESS) ++got;
                s_png->close();
            }
            heap_caps_free(img);
        }
    }
    Serial.printf("[locmap] %d/%d tiles\n", got, tried);
    s_dsc.header.always_zero = 0; s_dsc.header.w = W; s_dsc.header.h = H;
    s_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
    s_dsc.data_size = (uint32_t)W * H * 2; s_dsc.data = (const uint8_t *)s_buf;
    finish(got > 0 ? locmap::READY : locmap::FAILED);
}

}  // namespace

namespace {
void launch() {
    if (xTaskCreatePinnedToCore(mapTask, "locmap", 8192, nullptr, 1, nullptr, 0) != pdPASS) s_state = locmap::FAILED;
}
void start(bool radar, double lat, double lon, uint32_t bg, uint32_t tone, double radiusKm) {
    if (s_state == locmap::RUNNING) {
        const bool same = radar == s_radar && (!radar || fabs(radiusKm - s_radiusKm) < 0.01);
        if (same) { s_cancel = false; s_pend = false; return; }          // resume one that was being abandoned
        s_pend = true; s_pendRadar = radar; s_pLat = lat; s_pLon = lon; s_pBg = bg; s_pTone = tone; s_pRadius = radiusKm;
        s_cancel = true;                                                // the running one ends, then this starts
        return;
    }
    if (s_state == locmap::READY) {
        if (radar == s_radar && (!radar || fabs(radiusKm - s_radiusKm) < 0.01)) return;
        if (s_buf) { heap_caps_free(s_buf); s_buf = nullptr; }          // a different kind of map: start over
        s_state = locmap::IDLE;
    }
    if (!(WiFi.status() == WL_CONNECTED)) { s_state = locmap::FAILED; return; }
    s_lat = lat; s_lon = lon; s_bg = bg; s_tone = tone; s_cancel = false; s_radar = radar; s_radiusKm = radiusKm; s_pend = false;
    s_state = locmap::RUNNING;
    launch();
}
}  // namespace

void locmap::request(double lat, double lon, uint32_t bg, uint32_t tone) { start(false, lat, lon, bg, tone, 0); }
void locmap::requestRadar(double lat, double lon, uint32_t bg, uint32_t tone, double radiusKm) { start(true, lat, lon, bg, tone, radiusKm); }
bool locmap::isRadar() { return s_radar; }
locmap::State locmap::state() { return s_state; }
const lv_img_dsc_t *locmap::image() { return s_state == READY ? &s_dsc : nullptr; }
void locmap::release() {
    s_pend = false;
    if (s_state == RUNNING) { s_cancel = true; return; }
    if (s_buf) { heap_caps_free(s_buf); s_buf = nullptr; }
    s_state = IDLE;
}

#else
void locmap::request(double, double, uint32_t, uint32_t) {}
void locmap::requestRadar(double, double, uint32_t, uint32_t, double) {}
bool locmap::isRadar() { return false; }
locmap::State locmap::state() { return IDLE; }
const lv_img_dsc_t *locmap::image() { return nullptr; }
void locmap::release() {}
#endif
