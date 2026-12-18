#pragma once
// Synthesised quarter-hour chimes: Westminster, Whittington, St Michael's, Winchester and a
// cuckoo. Generated on the fly, so the whole family costs a few kilobytes of tables instead of
// half a megabyte of recorded audio per tune, and a tune can be any length.
//
// This file and chime_synth.cpp know nothing about the ESP32. They need only <math.h>, so the
// same code is compiled on a desktop by tests/chime_synth_test.cpp, which is how the note
// sequences are checked against the published ones without flashing a board.
//
// HOW A REAL CHIMING CLOCK COUNTS THE HOUR, AND SO DOES THIS
//   :15  phrase 1                         (a quarter of the tune)
//   :30  phrases 2, 3                     (half of it)
//   :45  phrases 4, 5, 1                  (three quarters)
//   :00  phrases 2, 3, 4, 5, then one strike of the hour bell per hour (1..12)
// Every tune is five short phrases. Each quarter plays a longer slice of them than the last,
// and the hour plays the whole tune and then counts. The first quarter always ends on a
// different note from the hour, which is what makes the hour sound finished.
//
// Sequences are from the clock-chime tables published by the Antique Clocks Guy and the NAWCC
// (bell numbers, lowest = 1), turned into pitches here. Whittington exists in at least four
// versions on real clocks; this is the Herschede one, the one most triple-chime movements play.

#include <stddef.h>
#include <stdint.h>

namespace chime_synth {

constexpr int SAMPLE_RATE = 16000;   // the ES8311 playback format used everywhere else in audio.cpp

enum Style {
    WESTMINSTER = 0,
    WHITTINGTON,
    ST_MICHAELS,
    WINCHESTER,
    CUCKOO,
    STYLE_COUNT
};

// What the bells are struck on. The tune is the same; this is the material. TUBE is what the
// synth always sounded like (a hung tubular chime) and stays the default.
enum Tone { TONE_TUBE = 0, TONE_ROD, TONE_WOODBLOCK, TONE_INDUSTRIAL, TONE_BELLS, TONE_COUNT };
const char *toneName(int tone);            // "Tube", "Rod", "Woodblock", "Industrial", "Bells"
void        setTone(int tone);             // applies to every bell voice started afterwards
int         tone();

const char *styleName(int style);          // "Westminster", ... ; "" out of range
bool        styleIsValid(int style);

// How many phrases the tune plays at this point in the hour. quarter: 1,2,3 = :15 :30 :45,
// 0 = the top of the hour. Cuckoo has no phrases and returns 0.
int phrasesAt(int style, int quarter);

// Hour strikes for a 24-hour clock reading: 1..12, with 0 and 12 both giving 12.
int strikesFor(int hour24);

// Bell numbers (1 = lowest) of one phrase of a tune, for tests and for anything that wants to
// draw the melody. Returns the note count (4, 8 or 6), or 0 if the arguments are out of range.
int phraseNotes(int style, int phrase, uint8_t *out, int outMax);

// Which of the five phrases play, in order, at a quarter. Returns how many were written.
int phraseOrder(int quarter, uint8_t *out, int outMax);

// Frequency in Hz of bell number `bell` (1 = lowest) in this tune, and of its hour bell.
float bellHz(int style, int bell);
float strikeHz(int style);

// One chime from start to finish, rendered a chunk at a time so a long hour does not need a
// long buffer. 16 kHz, 16-bit, stereo interleaved (both channels identical).
class Player {
public:
    // quarter: 0 = top of the hour, 1/2/3 = :15/:30/:45. hour24 only matters at quarter 0
    // (how many strikes) and for the cuckoo.
    void begin(int style, int hour24, int quarter);

    // Fill up to `frames` stereo frames. Returns how many it wrote; zero means finished.
    size_t render(int16_t *out, size_t frames);

    bool   done() const { return m_done; }
    // Seconds until the last note starts, ignoring its ring-out. For tests and for logging.
    float  scheduledSeconds() const;

private:
    static constexpr int MAX_EVENTS = 72;
    static constexpr int MAX_VOICES = 12;

    struct Event {
        uint32_t start;     // sample index
        float    hz;
        float    gain;
        uint8_t  kind;      // 0 = quarter bell, 1 = hour bell, 2 = cuckoo "cu", 3 = cuckoo "koo"
    };
    struct Partial { float c, s, rc, rs; };
    struct Voice {
        bool     on;
        uint8_t  kind;
        uint32_t born;
        int32_t  left;      // samples until it is inaudible
        Partial  p[3];
        // cuckoo: a whistle, not a bell
        float    phase, hz0, hz1, n, len;
    };

    void  addEvent(uint32_t start, float hz, float gain, uint8_t kind);
    void  startVoice(const Event &e);
    float tickVoice(Voice &v);

    Event    m_ev[MAX_EVENTS];
    int      m_nEv  = 0;
    int      m_next = 0;
    Voice    m_voice[MAX_VOICES];
    uint32_t m_pos  = 0;
    bool     m_done = true;
    int      m_style = 0;
};

}  // namespace chime_synth
