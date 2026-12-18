#include "chime_synth.h"

#include <math.h>
#include <string.h>

namespace chime_synth {

namespace {

constexpr float PI_F = 3.14159265358979f;

struct Tune {
    const char *name;
    int         notes;        // notes in one phrase
    const char *phrase[5];    // bell numbers, 1 = lowest, one digit per note
    float       hz[9];        // [1..8] bell frequencies; [0] unused
    float       strikeHz;     // the hour bell
    float       unit;         // seconds per beat; every note is one beat and the last is two
};

// Bell numbers are the published ones. Pitches: Westminster is the Cambridge/Big Ben quarter
// bells (G#4 F#4 E4 B3, key of E); the eight-bell tunes are one octave scale each, in the key
// the common triple-chime movements are tuned to (Whittington in D, St Michael's in F).
const Tune TUNES[] = {
    { "Westminster", 4,
      { "4321", "2431", "2342", "4231", "1342" },
      { 0, 246.94f, 329.63f, 369.99f, 415.30f },
      164.81f, 0.50f },
    { "Whittington", 8,
      { "87654321", "82736451", "86427531", "87436521", "24685231" },
      { 0, 293.66f, 329.63f, 369.99f, 392.00f, 440.00f, 493.88f, 554.37f, 587.33f },
      146.83f, 0.30f },
    { "St Michael's", 8,
      { "87654321", "82347561", "54362781", "78342561", "57384261" },
      { 0, 349.23f, 392.00f, 440.00f, 466.16f, 523.25f, 587.33f, 659.26f, 698.46f },
      174.61f, 0.30f },
    { "Winchester", 6,
      { "642135", "124653", "642531", "236512", "624351" },
      { 0, 261.63f, 293.66f, 329.63f, 349.23f, 392.00f, 440.00f },
      130.81f, 0.40f },
};
constexpr int N_TUNES = (int)(sizeof(TUNES) / sizeof(TUNES[0]));

// Which of the five phrases play at each quarter. Index 0 is the top of the hour.
const uint8_t ORDER_HOUR[]  = { 1, 2, 3, 4 };
const uint8_t ORDER_Q1[]    = { 0 };
const uint8_t ORDER_Q2[]    = { 1, 2 };
const uint8_t ORDER_Q3[]    = { 3, 4, 0 };

// Tubular chime / bar partials: a free-free bar rings at 1 : 2.76 : 5.40, which is why a
// grandfather clock sounds like a clock and not like a bell.
const float RATIO[3] = { 1.0f, 2.76f, 5.40f };

// One row per Tone. ratio: partial frequencies against the note. amp / t60: strength and seconds
// to fall 60 dB for a quarter bell then the hour bell. pitch: multiplier on the note, because a
// wood block sounds like a pitch only when it is high and a big bell only when it is low.
struct ToneDef {
    const char *name;
    float ratio[3];
    float ampQ[3], ampH[3];
    float t60Q[3], t60H[3];
    float pitch;
};
const ToneDef TONES[TONE_COUNT] = {
    { "Tube",             { 1.0f, 2.76f, 5.40f }, { 1.00f, 0.40f, 0.16f }, { 1.00f, 0.60f, 0.34f }, { 2.8f, 1.1f, 0.45f }, { 5.0f, 2.2f, 1.0f }, 1.0f },
    // A thin steel rod: brighter and lighter than the tube, with a shorter shimmer.
    { "Rod",              { 1.0f, 2.93f, 5.15f }, { 1.00f, 0.55f, 0.30f }, { 1.00f, 0.65f, 0.40f }, { 1.5f, 0.6f, 0.25f }, { 2.6f, 1.0f, 0.4f }, 1.5f },
    // Wood: a knock with almost no ring, high enough to read as a pitch.
    { "Woodblock",        { 1.0f, 2.30f, 3.70f }, { 1.70f, 1.10f, 0.60f }, { 1.70f, 1.20f, 0.70f }, { 0.16f, 0.08f, 0.04f }, { 0.28f, 0.12f, 0.06f }, 2.0f },
    // Struck steel: a low clank whose partials do not line up, which is the industrial part.
    // Shorter than a bell, because it is a hammer on a girder and not something hung to ring.
    { "Industrial",       { 1.0f, 1.59f, 2.14f }, { 1.00f, 0.85f, 0.65f }, { 1.00f, 0.90f, 0.70f }, { 2.2f, 1.3f, 0.7f }, { 3.6f, 2.2f, 1.2f }, 0.5f },
    // A hung bell: the minor-third partial over the note is what makes it a bell and not a tube.
    { "Bells",            { 1.0f, 1.20f, 2.00f }, { 1.00f, 0.62f, 0.50f }, { 1.00f, 0.70f, 0.55f }, { 4.5f, 3.2f, 1.8f }, { 7.0f, 5.0f, 3.0f }, 1.0f },
};
int g_tone = TONE_TUBE;

}  // namespace

const char *styleName(int style) {
    if (style == CUCKOO) return "Cuckoo";
    if (style < 0 || style >= N_TUNES) return "";
    return TUNES[style].name;
}

const char *toneName(int t) { return (t >= 0 && t < TONE_COUNT) ? TONES[t].name : ""; }
void setTone(int t) { if (t >= 0 && t < TONE_COUNT) g_tone = t; }
int  tone() { return g_tone; }

bool styleIsValid(int style) { return style >= 0 && style < STYLE_COUNT; }

static const uint8_t *orderFor(int quarter, int &n) {
    switch (quarter) {
        case 1:  n = (int)sizeof(ORDER_Q1);   return ORDER_Q1;
        case 2:  n = (int)sizeof(ORDER_Q2);   return ORDER_Q2;
        case 3:  n = (int)sizeof(ORDER_Q3);   return ORDER_Q3;
        default: n = (int)sizeof(ORDER_HOUR); return ORDER_HOUR;
    }
}

int phrasesAt(int style, int quarter) {
    if (style < 0 || style >= N_TUNES) return 0;
    int n; orderFor(quarter, n); return n;
}

int phraseOrder(int quarter, uint8_t *out, int outMax) {
    int n; const uint8_t *o = orderFor(quarter, n);
    if (n > outMax) n = outMax;
    for (int i = 0; i < n; ++i) out[i] = o[i];
    return n;
}

int strikesFor(int hour24) {
    const int h = ((hour24 % 12) + 12) % 12;
    return h == 0 ? 12 : h;
}

int phraseNotes(int style, int phrase, uint8_t *out, int outMax) {
    if (style < 0 || style >= N_TUNES || phrase < 0 || phrase > 4) return 0;
    const Tune &t = TUNES[style];
    const int n = t.notes < outMax ? t.notes : outMax;
    for (int i = 0; i < n; ++i) out[i] = (uint8_t)(t.phrase[phrase][i] - '0');
    return n;
}

float bellHz(int style, int bell) {
    if (style < 0 || style >= N_TUNES || bell < 1 || bell > 8) return 0.0f;
    return TUNES[style].hz[bell];
}

float strikeHz(int style) {
    if (style < 0 || style >= N_TUNES) return 0.0f;
    return TUNES[style].strikeHz;
}

void Player::addEvent(uint32_t start, float hz, float gain, uint8_t kind) {
    if (m_nEv >= MAX_EVENTS) return;
    m_ev[m_nEv++] = Event{ start, hz, gain, kind };
}

void Player::begin(int style, int hour24, int quarter) {
    memset(m_voice, 0, sizeof(m_voice));
    m_nEv = 0; m_next = 0; m_pos = 0; m_done = true;
    if (!styleIsValid(style)) return;
    if (quarter < 0 || quarter > 3) quarter = 0;
    m_style = style;
    const float sr = (float)SAMPLE_RATE;

    if (style == CUCKOO) {
        // One call per quarter passed at :15 :30 :45 (1, 2, 3), the hour count on the hour.
        // A real cuckoo clock gives one at the half and the hour count; the extra quarters
        // follow the same "a little more each time" rule as the bell tunes, and the minute
        // already tells you which it is.
        const int calls = quarter ? quarter : strikesFor(hour24);
        float t = 0.25f;
        for (int i = 0; i < calls; ++i) {
            addEvent((uint32_t)(t * sr),          987.77f, 1.0f, 2);   // cu   (B5)
            addEvent((uint32_t)((t + 0.23f) * sr), 783.99f, 1.0f, 3);  // koo  (G5)
            t += 0.95f;
        }
        m_done = (m_nEv == 0);
        return;
    }

    const Tune &tune = TUNES[style];
    int nOrder; const uint8_t *order = orderFor(quarter, nOrder);
    float t = 0.10f;
    for (int p = 0; p < nOrder; ++p) {
        const char *ph = tune.phrase[order[p]];
        for (int i = 0; i < tune.notes; ++i) {
            const float beats = (i == tune.notes - 1) ? 2.0f : 1.0f;
            addEvent((uint32_t)(t * sr), tune.hz[ph[i] - '0'], 1.0f, 0);
            t += beats * tune.unit;
        }
    }
    if (quarter == 0) {
        // The hour: a breath after the tune, then one stroke per hour, unhurried.
        t += 0.9f;
        const int n = strikesFor(hour24);
        for (int i = 0; i < n; ++i) {
            addEvent((uint32_t)(t * sr), tune.strikeHz, 1.0f, 1);
            t += 1.8f;
        }
    }
    m_done = (m_nEv == 0);
}

float Player::scheduledSeconds() const {
    if (!m_nEv) return 0.0f;
    return (float)m_ev[m_nEv - 1].start / (float)SAMPLE_RATE;
}

void Player::startVoice(const Event &e) {
    Voice *v = nullptr;
    for (int i = 0; i < MAX_VOICES; ++i) if (!m_voice[i].on) { v = &m_voice[i]; break; }
    if (!v) {                                      // pool full: take the oldest
        v = &m_voice[0];
        for (int i = 1; i < MAX_VOICES; ++i) if (m_voice[i].born < v->born) v = &m_voice[i];
    }
    memset(v, 0, sizeof(*v));
    v->on = true; v->kind = e.kind; v->born = m_pos;
    const float sr = (float)SAMPLE_RATE;

    if (e.kind >= 2) {                             // cuckoo
        v->phase = 0.0f; v->n = 0.0f;
        v->hz0 = e.hz;
        v->hz1 = e.hz * (e.kind == 2 ? 0.975f : 0.96f);
        v->len = (e.kind == 2 ? 0.20f : 0.42f) * sr;
        v->left = (int32_t)v->len;
        return;
    }

    // A struck bell: a few damped partials. Each is a complex rotor that shrinks by a fixed
    // factor per sample, which is an exponential decay for four multiplies and no sinf().
    const bool hour = (e.kind == 1);
    const ToneDef &td = TONES[g_tone];
    const float *amp = hour ? td.ampH : td.ampQ;
    const float *t60 = hour ? td.t60H : td.t60Q;
    for (int i = 0; i < 3; ++i) {
        const float hz = e.hz * td.pitch * td.ratio[i];
        if (hz > 0.45f * sr) { v->p[i] = Partial{ 0, 0, 1, 0 }; continue; }   // above what 16 kHz holds
        const float w = 2.0f * PI_F * hz / sr;
        const float r = powf(10.0f, -3.0f / (t60[i] * sr));
        v->p[i] = Partial{ amp[i] * e.gain, 0.0f, r * cosf(w), r * sinf(w) };
    }
    v->left = (int32_t)(t60[0] * sr);
}

float Player::tickVoice(Voice &v) {
    if (v.kind >= 2) {
        // Cuckoo: a stopped-pipe whistle, which is nearly a sine with a trace of 2nd and 3rd.
        const float x = v.n / v.len;
        const float hz = v.hz0 + (v.hz1 - v.hz0) * x;
        v.phase += 2.0f * PI_F * hz / (float)SAMPLE_RATE;
        if (v.phase > 2.0f * PI_F) v.phase -= 2.0f * PI_F;
        const float atk = v.n < 0.012f * SAMPLE_RATE ? v.n / (0.012f * SAMPLE_RATE) : 1.0f;
        const float rel = (v.len - v.n) < 0.05f * SAMPLE_RATE ? (v.len - v.n) / (0.05f * SAMPLE_RATE) : 1.0f;
        const float env = atk * rel * (1.0f - 0.35f * x);
        v.n += 1.0f;
        if (--v.left <= 0) v.on = false;
        return (sinf(v.phase) + 0.12f * sinf(2.0f * v.phase) + 0.05f * sinf(3.0f * v.phase)) * env * 0.8f;
    }
    float y = 0.0f;
    for (int i = 0; i < 3; ++i) {
        Partial &p = v.p[i];
        const float c = p.rc * p.c - p.rs * p.s;
        const float s = p.rs * p.c + p.rc * p.s;
        p.c = c; p.s = s;
        y += s;
    }
    if (--v.left <= 0) v.on = false;
    return y;
}

size_t Player::render(int16_t *out, size_t frames) {
    if (m_done) return 0;
    size_t n = 0;
    while (n < frames) {
        while (m_next < m_nEv && m_ev[m_next].start <= m_pos) startVoice(m_ev[m_next++]);
        float mix = 0.0f;
        bool any = false;
        for (int i = 0; i < MAX_VOICES; ++i) {
            if (!m_voice[i].on) continue;
            any = true;
            mix += tickVoice(m_voice[i]);
        }
        if (!any && m_next >= m_nEv) { m_done = true; break; }
        // A few bells at once can sum past full scale; saturate smoothly instead of clipping.
        const float g = 0.32f * mix;
        const float y = g / (1.0f + 0.6f * fabsf(g));
        int v = (int)(y * 30000.0f);
        if (v > 32767) v = 32767; else if (v < -32768) v = -32768;
        out[2 * n] = out[2 * n + 1] = (int16_t)v;
        ++n; ++m_pos;
    }
    return n;
}

}  // namespace chime_synth
