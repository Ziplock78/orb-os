#include "tick_synth.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef ARDUINO
#include "audio.h"
#include "esp_heap_caps.h"
#endif

namespace tick_synth {

namespace {

constexpr float PI_F = 3.14159265358979f;

// A tiny deterministic noise source, so a clip is the same every time it is rendered (and a
// test can compare two renders).
struct Noise {
    uint32_t s = 0x2545F491u;
    float next() {                       // -1..1
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        return (float)(int32_t)s / 2147483648.0f;
    }
};

struct Spec {
    const char *name;
    int         variants;
};
const Spec SPECS[STYLE_COUNT] = {
    { "Off (theme's own)", 1 },
    { "Wood",        1 },
    { "Clockwork",   1 },
    { "Tick-Tock",   2 },
    { "Grandfather", 1 },
    { "Quartz",      1 },
};

// Add a damped sine: amp * exp(-t/tau) * sin(2 pi f t + phase).
void addRing(float *x, size_t n, float hz, float amp, float tauMs, float delayMs = 0.0f) {
    const float sr = (float)SAMPLE_RATE;
    const size_t d = (size_t)(delayMs * 0.001f * sr);
    const float r = expf(-1.0f / (tauMs * 0.001f * sr));
    const float w = 2.0f * PI_F * hz / sr;
    float c = amp, s = 0.0f, rc = r * cosf(w), rs = r * sinf(w);
    for (size_t i = d; i < n; ++i) {
        x[i] += s;
        const float nc = rc * c - rs * s, ns = rs * c + rc * s;
        c = nc; s = ns;
    }
}

// A burst of noise with a fast exponential decay and a one-pole high-pass (the "snap").
void addSnap(float *x, size_t n, float amp, float tauMs, float hpf, Noise &nz) {
    const float sr = (float)SAMPLE_RATE;
    const float r = expf(-1.0f / (tauMs * 0.001f * sr));
    float env = amp, prev = 0.0f, lp = 0.0f;
    for (size_t i = 0; i < n && env > 1e-4f; ++i) {
        const float v = nz.next();
        lp += hpf * (v - lp);            // low-passed copy; subtracting leaves the highs
        x[i] += (v - lp) * env;
        (void)prev;
        env *= r;
    }
}

}  // namespace

const char *styleName(int style) {
    return (style >= 0 && style < STYLE_COUNT) ? SPECS[style].name : "";
}
bool isSynth(int style) { return style > THEME && style < STYLE_COUNT; }
int  variants(int style) { return (style >= 0 && style < STYLE_COUNT) ? SPECS[style].variants : 0; }

size_t render(int style, int variant, int16_t *out, size_t maxFrames) {
    if (!isSynth(style) || !out || maxFrames == 0) return 0;
    if (variant < 0 || variant >= SPECS[style].variants) variant = 0;
    const size_t n = maxFrames < MAX_FRAMES ? maxFrames : MAX_FRAMES;
    static float x[MAX_FRAMES];          // scratch; render() is not re-entrant, which is fine
    memset(x, 0, n * sizeof(float));
    Noise nz;
    size_t len = 0;                      // how much of the clip is meaningful

    switch (style) {
    case WOOD:                           // a soft knock: a round body, almost no top
        len = 1000;
        addRing(x, n, 620.0f, 0.9f, 9.0f);
        addRing(x, n, 1240.0f, 0.45f, 5.0f);
        addRing(x, n, 1900.0f, 0.18f, 3.0f);
        addSnap(x, n, 0.18f, 1.5f, 0.35f, nz);
        break;
    case CLOCKWORK:                      // an escapement: all top, over in a few milliseconds
        len = 700;
        addSnap(x, n, 0.9f, 2.2f, 0.10f, nz);
        addRing(x, n, 2850.0f, 0.55f, 4.0f);
        addRing(x, n, 4100.0f, 0.40f, 3.0f);
        addRing(x, n, 1650.0f, 0.22f, 6.0f);
        break;
    case TICKTOCK:                       // same body, two pitches a fourth apart
        len = 1100;
        if (variant == 0) { addRing(x, n, 1180.0f, 0.9f, 8.0f); addRing(x, n, 2360.0f, 0.30f, 4.0f); }
        else              { addRing(x, n,  880.0f, 0.9f, 10.0f); addRing(x, n, 1760.0f, 0.30f, 5.0f); }
        addSnap(x, n, 0.25f, 1.6f, 0.20f, nz);
        break;
    case GRANDFATHER:                    // the pendulum's tock: low, round, with a little length
        len = 2200;
        addRing(x, n, 168.0f, 1.0f, 38.0f);
        addRing(x, n, 336.0f, 0.55f, 24.0f);
        addRing(x, n, 640.0f, 0.22f, 12.0f);
        addSnap(x, n, 0.14f, 2.5f, 0.30f, nz);
        break;
    case QUARTZ:                         // a little electronic tick
        len = 480;
        addRing(x, n, 3300.0f, 0.9f, 2.2f);
        addRing(x, n, 6600.0f, 0.25f, 1.2f);
        addSnap(x, n, 0.30f, 0.7f, 0.15f, nz);
        break;
    }
    if (len > n) len = n;

    // Normalise to a fixed peak so the styles sit at the same level against each other, and
    // ramp the last 3 ms to zero so no clip ends on a step.
    float peak = 0.0f;
    for (size_t i = 0; i < len; ++i) peak = fmaxf(peak, fabsf(x[i]));
    const float g = peak > 1e-6f ? 0.85f * 32767.0f / peak : 0.0f;
    const size_t fade = 48 < len ? 48 : len;
    for (size_t i = 0; i < len; ++i) {
        float v = x[i] * g;
        if (i + fade >= len) v *= (float)(len - i) / (float)fade;
        const int16_t s = (int16_t)v;
        out[2 * i] = out[2 * i + 1] = s;
    }
    return len;
}

// ---- runtime ----

namespace {
int16_t *s_clip[2] = { nullptr, nullptr };
size_t   s_frames[2] = { 0, 0 };
int      s_style = THEME;
int      s_phase = 0;

void *grab(size_t bytes) {
#ifdef ARDUINO
    // PSRAM, like the audio task's own scratch: internal RAM is what TLS needs.
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM);
    return p ? p : malloc(bytes);
#else
    return malloc(bytes);
#endif
}

void drop() {
    for (int i = 0; i < 2; ++i) {
        if (!s_clip[i]) continue;
#ifdef ARDUINO
        // The audio task may be halfway through this very buffer. Wait until it has let go.
        audio_release_pcm((const uint8_t *)s_clip[i]);
#endif
        free(s_clip[i]);                 // heap_caps_malloc memory is freed by plain free()
        s_clip[i] = nullptr; s_frames[i] = 0;
    }
}
}  // namespace

void set(int style) {
    if (style < 0 || style >= STYLE_COUNT) style = THEME;
    drop();
    s_style = style; s_phase = 0;
    if (!isSynth(style)) return;
    for (int v = 0; v < SPECS[style].variants; ++v) {
        int16_t *tmp = (int16_t *)grab(MAX_FRAMES * 2 * sizeof(int16_t));
        if (!tmp) continue;
        const size_t n = render(style, v, tmp, MAX_FRAMES);
        s_clip[v] = tmp; s_frames[v] = n;
    }
}

int beatsPerSecond(int style) { return (style == QUARTZ || style == CLOCKWORK) ? 2 : 1; }

int get() { return s_style; }

const uint8_t *next(size_t &bytes) {
    bytes = 0;
    if (!isSynth(s_style)) return nullptr;
    const int v = (SPECS[s_style].variants > 1) ? (s_phase++ & 1) : 0;
    if (!s_clip[v] || s_frames[v] == 0) return nullptr;
    bytes = s_frames[v] * 2 * sizeof(int16_t);
    return (const uint8_t *)s_clip[v];
}

}  // namespace tick_synth
