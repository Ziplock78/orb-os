#pragma once
// Synthesised clock ticks. A theme can ship recorded ticks (theme_audio), and when it does not
// the clock is silent; this gives the DEVICE a choice of tick, for the same reason the hourly
// chime is the device's: a sound you live with all day is not the same decision as the dial you
// look at, and somebody who likes one theme should not have to put up with its click.
//
// Like chime_synth, the sound generation is plain C++ with no ESP32 in it, so
// tests/tick_synth_test.cpp builds it on a desktop and can write the clips out as WAV files.
//
// FORMAT is the playback format everywhere else on the device: 16 kHz, 16-bit, stereo
// interleaved, both channels identical.

#include <stddef.h>
#include <stdint.h>

namespace tick_synth {

enum Style {
    THEME = 0,     // whatever the worn theme ships (nothing at all, for most). The default.
    WOOD,          // soft, round, a small wooden "tok"
    CLOCKWORK,     // sharp and dry, an escapement click
    TICKTOCK,      // two alternating pitches, tick then tock
    GRANDFATHER,   // a deep, slow tock
    QUARTZ,        // a tiny electronic tick
    STYLE_COUNT
};

constexpr int SAMPLE_RATE = 16000;
constexpr size_t MAX_FRAMES = 2400;    // the longest clip any style makes, 150 ms

const char *styleName(int style);      // "Theme's own", "Wood", ...; "" out of range
bool        isSynth(int style);        // everything but THEME
int         beatsPerSecond(int style); // 2 for Quartz and Clockwork (watch-like), 1 for the rest
int         variants(int style);       // 2 for TICKTOCK (tick, tock), 1 for the rest

// Render one clip. Returns the frames written (zero for THEME or bad input). Deterministic.
size_t render(int style, int variant, int16_t *out, size_t maxFrames);

// --- runtime: what the clock plays each second ---
// set() renders the style's clips into memory, releasing the old ones first. Safe to call
// from the UI thread while a tick is sounding on the audio task.
void set(int style);
int  get();

// The next click, alternating tick/tock for TICKTOCK. Null for THEME, which is how the clock
// knows to use the theme's own bank. The buffer stays valid until the next set().
const uint8_t *next(size_t &bytes);

}  // namespace tick_synth
