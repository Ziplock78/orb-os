// Host test for src/chime_synth: g++ -std=c++17 -O2 -Isrc tests/chime_synth_test.cpp src/chime_synth.cpp -o /tmp/chime_synth_test
// With an output directory as argv[1] it also writes a WAV of every chime for listening.
#include "chime_synth.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace chime_synth;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %s:%d  ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static std::string seq(int style, int phrase) {
    uint8_t n[16]; const int k = phraseNotes(style, phrase, n, 16);
    std::string s; for (int i = 0; i < k; ++i) s += char('0' + n[i]); return s;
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

int main(int argc, char **argv) {
    // --- the published sequences, bell 1 = lowest (Antique Clocks Guy / NAWCC tables) ---
    CHECK(seq(WESTMINSTER, 0) == "4321" && seq(WESTMINSTER, 1) == "2431" && seq(WESTMINSTER, 2) == "2342" &&
          seq(WESTMINSTER, 3) == "4231" && seq(WESTMINSTER, 4) == "1342", "westminster phrases");
    CHECK(seq(WHITTINGTON, 0) == "87654321" && seq(WHITTINGTON, 2) == "86427531" && seq(WHITTINGTON, 4) == "24685231", "whittington");
    CHECK(seq(ST_MICHAELS, 1) == "82347561" && seq(ST_MICHAELS, 4) == "57384261", "st michaels");
    CHECK(seq(WINCHESTER, 0) == "642135" && seq(WINCHESTER, 3) == "236512", "winchester");
    // Westminster in pitches: quarter past is G# F# E B.
    CHECK(fabsf(bellHz(WESTMINSTER, 4) - 415.30f) < 0.1f && fabsf(bellHz(WESTMINSTER, 1) - 246.94f) < 0.1f, "westminster pitches");

    // --- the hour is built the way a clock builds it ---
    uint8_t o[8];
    CHECK(phraseOrder(1, o, 8) == 1 && o[0] == 0, "q1");
    CHECK(phraseOrder(2, o, 8) == 2 && o[0] == 1 && o[1] == 2, "q2");
    CHECK(phraseOrder(3, o, 8) == 3 && o[0] == 3 && o[1] == 4 && o[2] == 0, "q3");
    CHECK(phraseOrder(0, o, 8) == 4 && o[0] == 1 && o[3] == 4, "hour");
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
