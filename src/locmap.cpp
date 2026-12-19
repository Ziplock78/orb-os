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
PNG   *s_png = nullptr;
// Per-tile placement, read by the PNG line callback.
int    s_ox = 0, s_oy = 0;
lv_color_t s_cBg, s_cTone;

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
        const uint16_t p = line[x];
        const int r = (p >> 11) << 3, g = ((p >> 5) & 63) << 2, b = (p & 31) << 3;
        const int L = (r * 77 + g * 150 + b * 29) >> 8;          // 0 dark .. 255 paper
        int amt = (255 - L) * 3 / 2; if (amt > 255) amt = 255;   // lift faint casings; land stays near the background
        amt = amt * (255 - fade) / 255;
        s_buf[cy * W + cx] = lv_color_mix(s_cTone, s_cBg, (lv_opa_t)amt).full;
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

void locmap::request(double lat, double lon, uint32_t bg, uint32_t tone) {
    if (s_state == RUNNING) { s_cancel = false; return; }     // resume one that was being abandoned
    if (s_state == READY) return;
    if (!(WiFi.status() == WL_CONNECTED)) { s_state = FAILED; return; }
    s_lat = lat; s_lon = lon; s_bg = bg; s_tone = tone; s_cancel = false;
    s_state = RUNNING;
    if (xTaskCreatePinnedToCore(mapTask, "locmap", 8192, nullptr, 1, nullptr, 0) != pdPASS) s_state = FAILED;
}
locmap::State locmap::state() { return s_state; }
const lv_img_dsc_t *locmap::image() { return s_state == READY ? &s_dsc : nullptr; }
void locmap::release() {
    if (s_state == RUNNING) { s_cancel = true; return; }
    if (s_buf) { heap_caps_free(s_buf); s_buf = nullptr; }
    s_state = IDLE;
}

#else
void locmap::request(double, double, uint32_t, uint32_t) {}
locmap::State locmap::state() { return IDLE; }
const lv_img_dsc_t *locmap::image() { return nullptr; }
void locmap::release() {}
#endif
