#pragma once
// Box-filter decimator from a decoded MP3's sample rate to the device's 16 kHz stereo. The
// speaker is a small driver and the codec runs at 16 kHz, so a 44.1/48 kHz stream is averaged
// down rather than interpolated, which keeps the folded-back highs out of the sound for a few
// adds per input sample. Header-only and free of ESP32 so tests/radio_decode_test.cpp runs the
// exact code the device runs.
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>

namespace radio_resample {

constexpr int OUT_RATE = 16000;
constexpr int OUT_FRAMES = 256;

struct Resampler {
    int      inRate = 0;
    int32_t  phase = 0;
    int32_t  sumL = 0, sumR = 0;
    int      cnt = 0;
    int16_t  out[OUT_FRAMES * 2];
    int      nOut = 0;
    int      peak = 0;

    // `pcm` is `frames` frames of `ch` interleaved channels at `rate`. When `out` fills,
    // `flush()` is called and must consume it (nOut is reset afterwards).
    template <typename Flush>
    void feed(const int16_t *pcm, size_t frames, int ch, int rate, Flush flush) {
        if (rate <= 0 || ch <= 0) return;
        if (inRate != rate) { inRate = rate; phase = 0; sumL = sumR = 0; cnt = 0; }
        for (size_t i = 0; i < frames; ++i) {
            const int l = pcm[i * ch];
            const int r = ch > 1 ? pcm[i * ch + 1] : l;
            sumL += l; sumR += r; ++cnt;
            phase += OUT_RATE;
            if (phase >= inRate) {
                phase -= inRate;
                const int ol = sumL / cnt, orr = sumR / cnt;
                sumL = sumR = 0; cnt = 0;
                out[nOut * 2] = (int16_t)ol; out[nOut * 2 + 1] = (int16_t)orr;
                const int a = abs(ol); if (a > peak) peak = a;
                if (++nOut >= OUT_FRAMES) { flush(); nOut = 0; }
            }
        }
    }
};

}  // namespace radio_resample
