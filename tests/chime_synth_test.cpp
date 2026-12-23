// Host test for src/chime_synth: g++ -std=c++17 -O2 -Isrc tests/chime_synth_test.cpp src/chime_synth.cpp -o /tmp/chime_synth_test
// With an output directory as argv[1] it also writes a WAV of every chime for listening.
#include "chime_synth.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <filesystem>
#include <fstream>
#include <sstream>

using namespace chime_synth;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static std::string seq(int style, int quarter) {
    char b[160]; quarterSequence(style, quarter, b, sizeof b); return b;
}

static void writeWav(const char *path, const std::vector<int16_t> &mono) {
    FILE *f = fopen(path, "wb"); if (!f) return;
    uint32_t dataBytes = (uint32_t)mono.size() * 2, riff = 36 + dataBytes, rate = SAMPLE_RATE, br = rate * 2;
    uint16_t fmt = 1, ch = 1, ba = 2, bits = 16; uint32_t sixteen = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f); fwrite(&sixteen, 4, 1, f);
    fwrite(&fmt, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f); fwrite(&br, 4, 1, f);
    fwrite(&ba, 2, 1, f); fwrite(&bits, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&dataBytes, 4, 1, f);
    fwrite(mono.data(), 2, mono.size(), f); fclose(f);
}

static std::vector<int16_t> renderTone(int tone, int hour, int quarter) {
    setTone(tone);
    Player p; p.begin(WESTMINSTER, hour, quarter);
    std::vector<int16_t> out; int16_t buf[512];
    size_t n; while ((n = p.render(buf, 256)) > 0) for (size_t i = 0; i < n; ++i) out.push_back(buf[2 * i]);
    return out;
}

static void toneChecks(const char *dir) {
    double rms[TONE_COUNT], len[TONE_COUNT];
    for (int t = 0; t < TONE_COUNT; ++t) {
        auto a = renderTone(t, 3, 0);
        double e = 0; int pk = 0; for (auto v : a) { e += (double)v * v; pk = std::max(pk, std::abs((int)v)); }
        rms[t] = sqrt(e / a.size()); len[t] = a.size() / (double)SAMPLE_RATE;
        printf("tone %-18s  %.1fs  rms %.0f  peak %d\n", toneName(t), len[t], rms[t], pk);
        CHECK(pk > 3000 && pk <= 32767, "tone %s peak %d", toneName(t), pk);
        CHECK(len[t] > 3.0 && len[t] < 60.0, "tone %s length %.1f", toneName(t), len[t]);
        if (dir) { char path[256]; snprintf(path, sizeof path, "%s/tone_%d.wav", dir, t); writeWav(path, a); }
    }
    CHECK(len[TONE_MUSIC_BOX] < len[TONE_TUBE], "music box should clear faster than tubular bells");
    CHECK(len[TONE_CATHEDRAL] >= len[TONE_TUBE], "cathedral bells should ring at least as long as tubular bells");
    CHECK(std::string(toneName(TONE_TUBE)) == "Tubular bells" && std::string(toneName(TONE_RODS)) == "Grandfather rods", "names");
    CHECK(std::string(toneName(TONE_COUNT - 1)) == "Orchestral chimes" && TONE_COUNT == 10, "ten instruments");
    setTone(TONE_TUBE);
    CHECK(tone() == TONE_TUBE && std::string(toneName(99)).empty(), "tone names");
}

// Every melody in the library, on every instrument: finishes, fits the event table, is audible
// and never clips. The library is whatever tools/gen_melodies.py generated.
static int loadAllPacks() {
    int n = 0;
    namespace fs = std::filesystem;
    if (!fs::exists("chimepacks")) { printf("(no chimepacks directory: run from the repo root)\n"); return 0; }
    for (auto &e : fs::directory_iterator("chimepacks")) {
        if (e.path().extension() != ".chimes") continue;
        std::ifstream f(e.path()); std::stringstream ss; ss << f.rdbuf();
        char pack[40]; const int k = loadPack(e.path().stem().string().c_str(), ss.str().c_str(), pack, sizeof pack);
        printf("pack %-14s %2d melodies\n", pack, k); n += k;
    }
    return n;
}

static void libraryChecks(const char *dir) {
    const int packed = loadAllPacks();
    CHECK(packed >= 28, "expected the shipped packs to load (got %d)", packed);
    printf("library: %d melodies\n", count());
    for (int st = 0; st < count(); ++st) {
        CHECK(styleIsValid(st) && styleName(st)[0] && styleId(st)[0], "style %d has a name and an id", st);
        CHECK(styleFromId(styleId(st)) == st, "id round-trips for %s", styleId(st));
        for (int q = 0; q < 4; ++q) {
            Player p; p.begin(st, 12, q);
            CHECK(!p.truncated(), "%s q%d: event table overflowed (%d events)", styleName(st), q, p.eventCount());
        }
        for (int t = 0; t < TONE_COUNT; ++t) {
            setTone(t);
            Player p; p.begin(st, 5, 0);
            int peak = 0; size_t total = 0; int16_t buf[1024]; size_t got;
            while ((got = p.render(buf, 512)) > 0) {
                total += got;
                for (size_t i = 0; i < got; ++i) peak = std::max(peak, std::abs((int)buf[2 * i]));
                if (total > 16000u * 180u) { CHECK(false, "%s never ends", styleName(st)); break; }
            }
            CHECK(peak > 2500 && peak < 32700, "%s on %s: peak %d", styleName(st), toneName(t), peak);
        }
        setTone(TONE_TUBE);
        // the hour is longer than the half hour, which is longer than the quarter
        Player a, b, c; a.begin(st, 12, 1); b.begin(st, 12, 2); c.begin(st, 12, 3);
        CHECK(a.scheduledSeconds() < b.scheduledSeconds() + 0.01f && b.scheduledSeconds() < c.scheduledSeconds() + 0.01f || st == CUCKOO,
              "%s: quarters should grow", styleName(st));
        if (dir) {
            Player p; p.begin(st, 3, 0); std::vector<int16_t> mono; int16_t buf[1024]; size_t got;
            while ((got = p.render(buf, 512)) > 0) for (size_t i = 0; i < got; ++i) mono.push_back(buf[2 * i]);
            char path[256]; snprintf(path, sizeof path, "%s/lib_%s.wav", dir, styleId(st)); writeWav(path, mono);
            printf("  %-28s %-12s hour %.1fs\n", styleName(st), categoryName(styleCategory(st)), mono.size() / (float)SAMPLE_RATE);
        }
    }
    // strike only: no tune, just the count
    { Player p; p.begin(WESTMINSTER, 3, 0, true); Player q; q.begin(WESTMINSTER, 3, 0, false);
      CHECK(p.scheduledSeconds() < q.scheduledSeconds() - 1.0f && p.eventCount() == 3, "strike-only is the strikes alone (%d events)", p.eventCount()); }
    // independent levels: silencing the strike leaves the tune
    { Player p; p.setGains(1.0f, 0.0f); p.begin(WESTMINSTER, 3, 0); int16_t buf[1024]; size_t got; double eEnd = 0; size_t n = 0;
      const size_t tuneEnd = (size_t)(p.scheduledSeconds() * 0.4f * SAMPLE_RATE);
      while ((got = p.render(buf, 512)) > 0) { for (size_t i = 0; i < got; ++i) if (n + i > tuneEnd + 16000u * 6) eEnd += abs(buf[2 * i]); n += got; }
      CHECK(eEnd < 1.0e6, "strike level 0 should silence the strikes (tail energy %.0f)", eEnd); }
    // custom melody import
    clearCustom();
    const int cs = addCustom("demo", "name: Demo Tune\ntempo: 100\nstrike: 60\n64:2 62:2 60:4  # first\n60+67:4 0:2 72:2\n64:2\n65:2\n");
    CHECK(cs >= 0 && std::string(styleName(cs)) == "Demo Tune" && styleCategory(cs) == CAT_CUSTOM && styleFromId("custom:demo") == cs, "custom import");
    { Player p; p.begin(cs, 3, 0); CHECK(p.eventCount() >= 8 + 3, "custom melody events %d", p.eventCount()); }
    CHECK(addCustom("junk", "no notes here\n") == -1, "junk custom rejected");
    clearCustom();
    CHECK(count() > 0 && styleFromId("custom:demo") == -1, "custom cleared");
}

int main(int argc, char **argv) {
    toneChecks(argc > 1 ? argv[1] : nullptr);
    libraryChecks(argc > 1 ? argv[1] : nullptr);
    // --- the published sequences, bell 1 = lowest (Antique Clocks Guy / NAWCC tables) ---
    CHECK(seq(WESTMINSTER, 1) == "4321" && seq(WESTMINSTER, 2) == "2431|2342" && seq(WESTMINSTER, 3) == "4231|1342|4321" &&
          seq(WESTMINSTER, 0) == "2431|2342|4231|1342", "westminster quarters");
    CHECK(seq(WHITTINGTON, 1) == "87654321" && seq(WHITTINGTON, 2) == "82736451|86427531" &&
          seq(WHITTINGTON, 3) == "87436521|24685231|87654321" && seq(WHITTINGTON, 0) == "82736451|86427531|87436521|24685231", "whittington");
    CHECK(seq(ST_MICHAELS, 2) == "82347561|54362781" && seq(ST_MICHAELS, 0).substr(0, 8) == "82347561" && seq(ST_MICHAELS, 0).substr(27) == "57384261", "st michaels");
    CHECK(seq(WINCHESTER, 1) == "642135" && seq(WINCHESTER, 0) == "124653|642531|236512|624351", "winchester");
    // Westminster in pitches: quarter past is G# F# E B.
    CHECK(fabsf(bellHz(WESTMINSTER, 4) - 415.30f) < 0.1f && fabsf(bellHz(WESTMINSTER, 1) - 246.94f) < 0.1f, "westminster pitches");
    CHECK(phrasesAt(WESTMINSTER, 1) == 1 && phrasesAt(WESTMINSTER, 2) == 2 && phrasesAt(WESTMINSTER, 3) == 3 && phrasesAt(WESTMINSTER, 0) == 4, "phrases per quarter");
    CHECK(strikesFor(0) == 12 && strikesFor(12) == 12 && strikesFor(13) == 1 && strikesFor(23) == 11 && strikesFor(3) == 3, "strikes");

    // --- render everything: terminates, never clips, is not silent, grows each quarter ---
    for (int style = 0; style < STYLE_COUNT; ++style) {
        float prevLen = 0.0f;
        for (int quarter = 1; quarter <= 4; ++quarter) {
            const int q = quarter % 4;                        // 1,2,3,0
            const int hour = 15;                              // 3 o'clock: three strikes
            Player p; p.begin(style, hour, q);
            std::vector<int16_t> mono; int16_t buf[2 * 512]; size_t got;
            while ((got = p.render(buf, 512)) > 0) {
                for (size_t i = 0; i < got; ++i) mono.push_back(buf[2 * i]);
                if (mono.size() > 16000u * 120u) { CHECK(false, "never ends"); break; }
            }
            int peak = 0; double e = 0;
            for (int16_t s : mono) { peak = std::max(peak, std::abs((int)s)); e += (double)s * s; }
            const double rms = sqrt(e / std::max<size_t>(1, mono.size()));
            const float secs = mono.size() / (float)SAMPLE_RATE;
            printf("%-13s q=%d  %5.1fs  peak %5d  rms %6.0f  sched %.1fs\n", styleName(style), q, secs, peak, rms, p.scheduledSeconds());
            CHECK(peak > 3000 && peak < 32000, "level %s q%d peak %d", styleName(style), q, peak);
            CHECK(rms > 300, "too quiet %s q%d", styleName(style), q);
            CHECK(secs > prevLen - 0.01f, "%s q%d not longer than the previous quarter", styleName(style), q);
            prevLen = secs;
            if (argc > 1) {
                char path[256]; snprintf(path, sizeof(path), "%s/%s_q%d.wav", argv[1], styleName(style), q);
                for (char *c = path; *c; ++c) if (*c == ' ' || *c == '\'') *c = '_';
                writeWav(path, mono);
            }
        }
    }
    // Twelve o'clock really is the longest.
    { Player a, b; a.begin(WESTMINSTER, 0, 0); b.begin(WESTMINSTER, 1, 0);
      CHECK(a.scheduledSeconds() > b.scheduledSeconds() + 15.0f, "12 strikes vs 1"); }
    // Bad input must not crash or hang.
    { Player p; p.begin(99, 3, 0); int16_t b[64]; CHECK(p.render(b, 32) == 0, "bad style"); p.begin(WESTMINSTER, 3, 9); CHECK(p.render(b, 32) > 0, "bad quarter falls back to the hour"); }

    printf(fails ? "\n%d FAILED\n" : "\nALL PASSED\n", fails);
    return fails ? 1 : 0;
}

