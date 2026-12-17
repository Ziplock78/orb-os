// g++ -std=c++17 -O2 -Isrc tests/tick_synth_test.cpp src/tick_synth.cpp -o /tmp/tick_synth_test [wav_dir]
#include "tick_synth.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
using namespace tick_synth;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static double centroid(const int16_t *s, size_t n) {   // crude spectral centroid by zero-crossing-weighted DFT bins
    double num = 0, den = 0;
    for (int k = 1; k < 200; ++k) {
        double f = k * 40.0, re = 0, im = 0;
        for (size_t i = 0; i < n; ++i) { double a = 2 * M_PI * f * i / SAMPLE_RATE; re += s[2*i] * cos(a); im += s[2*i] * sin(a); }
        double m = sqrt(re*re + im*im); num += m * f; den += m;
    }
    return den > 0 ? num / den : 0;
}
static void wav(const char *dir, const char *name, const std::vector<int16_t> &m) {
    char p[256]; snprintf(p, sizeof p, "%s/%s.wav", dir, name); FILE *f = fopen(p, "wb"); if (!f) return;
    uint32_t db = m.size()*2, riff = 36+db, r = SAMPLE_RATE, br = r*2, sx = 16; uint16_t fm=1,ch=1,ba=2,b=16;
    fwrite("RIFF",1,4,f); fwrite(&riff,4,1,f); fwrite("WAVEfmt ",1,8,f); fwrite(&sx,4,1,f); fwrite(&fm,2,1,f); fwrite(&ch,2,1,f);
    fwrite(&r,4,1,f); fwrite(&br,4,1,f); fwrite(&ba,2,1,f); fwrite(&b,2,1,f); fwrite("data",1,4,f); fwrite(&db,4,1,f); fwrite(m.data(),2,m.size(),f); fclose(f);
}
int main(int argc, char **argv) {
    static int16_t a[MAX_FRAMES*2], b[MAX_FRAMES*2];
    CHECK(render(THEME, 0, a, MAX_FRAMES) == 0, "THEME renders nothing");
    CHECK(render(99, 0, a, MAX_FRAMES) == 0 && render(-1, 0, a, MAX_FRAMES) == 0, "bad style");
    CHECK(render(WOOD, 0, nullptr, 10) == 0 && render(WOOD, 0, a, 0) == 0, "bad buffer");
    double cen[STYLE_COUNT] = {0};
    for (int st = 1; st < STYLE_COUNT; ++st) for (int v = 0; v < variants(st); ++v) {
        const size_t n = render(st, v, a, MAX_FRAMES);
        int pk = 0; for (size_t i = 0; i < n*2; ++i) pk = std::max(pk, std::abs((int)a[i]));
        CHECK(n > 100 && n <= MAX_FRAMES, "%s length %zu", styleName(st), n);
        CHECK(pk > 24000 && pk < 30000, "%s peak %d", styleName(st), pk);
        CHECK(a[0] == a[1] && std::abs((int)a[2*(n-1)]) < 1000, "%s stereo/ends clean", styleName(st));
        const size_t n2 = render(st, v, b, MAX_FRAMES);
        CHECK(n2 == n && !memcmp(a, b, n*4), "%s deterministic", styleName(st));
        if (v == 0) cen[st] = centroid(a, n);
        printf("%-12s v%d  %4zu frames (%3.0f ms)  peak %5d  centroid %5.0f Hz\n", styleName(st), v, n, n*1000.0/SAMPLE_RATE, pk, centroid(a, n));
        if (argc > 1) { char nm[64]; snprintf(nm, sizeof nm, "tick_%s_%d", styleName(st), v); for (char*c=nm;*c;++c) if(*c==' '||*c=='\'') *c='_';
            std::vector<int16_t> m; for (size_t i = 0; i < n; ++i) m.push_back(a[2*i]); wav(argv[1], nm, m); }
    }
    // distinct on purpose: grandfather is lowest, quartz and clockwork the highest
    CHECK(cen[GRANDFATHER] < cen[WOOD] && cen[WOOD] < cen[CLOCKWORK], "centroid order gf %.0f wood %.0f cw %.0f", cen[GRANDFATHER], cen[WOOD], cen[CLOCKWORK]);
    CHECK(cen[QUARTZ] > cen[WOOD], "quartz brighter than wood");
    { size_t n0 = render(TICKTOCK, 0, a, MAX_FRAMES); render(TICKTOCK, 1, b, MAX_FRAMES);
      CHECK(memcmp(a, b, n0*4) != 0, "tick and tock differ"); CHECK(variants(TICKTOCK) == 2 && variants(WOOD) == 1, "variants"); }
    // runtime: alternation and set()
    set(TICKTOCK); size_t b1, b2, b3; const uint8_t *p1 = next(b1), *p2 = next(b2), *p3 = next(b3);
    CHECK(p1 && p2 && p1 != p2 && p3 == p1 && b1 > 0, "tick-tock alternates");
    set(WOOD); const uint8_t *w1 = next(b1), *w2 = next(b2); CHECK(w1 && w1 == w2, "wood is one clip");
    set(THEME); CHECK(next(b1) == nullptr && get() == THEME, "theme means none");
    set(42); CHECK(get() == THEME, "bad style falls back to theme");
    printf(fails ? "\n%d FAILED\n" : "\nALL PASSED\n", fails); return fails != 0;
}
