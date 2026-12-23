#include "chime_synth.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace chime_synth {

namespace {

constexpr float PI_F = 3.14159265358979f;

// One note of a melody: a pitch (MIDI number, 0 = a rest), optionally a second pitch struck at
// the same moment, and how long it is before the next one, in sixteenths.
struct Note { uint8_t a, b, ticks; };

// A bell-set chime: what the clock rings at each quarter, as bell numbers (lowest = 1, "a" = 10,
// "b" = 11), phrases separated by '|'. q[0] is :15, q[1] is :30, q[2] is :45, q[3] is the hour
// (before the strikes). Westminster and its relatives build these from five phrases; Guildford,
// Canterbury and Bow Bells are their own tunes at each quarter, so the table is per quarter.
struct Bell {
    const char *id;
    const char *name;
    uint8_t     cat;
    const char *q[4];
    float       hz[12];       // [1..11] bell frequencies; [0] unused
    float       strikeHz;     // the hour bell
    float       unit;         // seconds per beat; every note is one beat and the last of a phrase is two
};

// A melody: notes in one run, cut into four sections.
struct Sectioned {
    const char   *id;
    const char   *name;
    uint8_t       cat;
    const Note   *notes;
    uint16_t      count;
    uint16_t      secEnd[4];  // index one past the last note of each section
    uint16_t      msPerTick;
    uint8_t       strikeMidi;
};

float midiHz(int m) { return 440.0f * powf(2.0f, (float)(m - 69) / 12.0f); }

// Pitches: Westminster is the Cambridge/Big Ben quarter bells (G#4 F#4 E4 B3, key of E); the
// eight-bell tunes are one octave scale each, in the key the common triple-chime movements are
// tuned to (Whittington in D, St Michael's in F).
const Bell LEGACY[] = {
    // Phrases (bell numbers): A 4321, B 2431, C 2342, D 4231, E 1342. :15 = A, :30 = B C,
    // :45 = D E A, the hour = B C D E.
    { "westminster", "Westminster", CAT_TRADITIONAL,
      { "4321", "2431|2342", "4231|1342|4321", "2431|2342|4231|1342" },
      { 0, 246.94f, 329.63f, 369.99f, 415.30f },
      164.81f, 0.50f },
    { "whittington", "Whittington", CAT_TRADITIONAL,
      { "87654321", "82736451|86427531", "87436521|24685231|87654321", "82736451|86427531|87436521|24685231" },
      { 0, 293.66f, 329.63f, 369.99f, 392.00f, 440.00f, 493.88f, 554.37f, 587.33f },
      146.83f, 0.30f },
    { "st_michaels", "St Michael's", CAT_TRADITIONAL,
      { "87654321", "82347561|54362781", "78342561|57384261|87654321", "82347561|54362781|78342561|57384261" },
      { 0, 349.23f, 392.00f, 440.00f, 466.16f, 523.25f, 587.33f, 659.26f, 698.46f },
      174.61f, 0.30f },
    { "winchester", "Winchester", CAT_TRADITIONAL,
      { "642135", "124653|642531", "236512|624351|642135", "124653|642531|236512|624351" },
      { 0, 261.63f, 293.66f, 329.63f, 349.23f, 392.00f, 440.00f },
      130.81f, 0.40f },
};
constexpr int N_LEGACY = (int)(sizeof(LEGACY) / sizeof(LEGACY[0]));

// Generated from tools/melodies/*.json by tools/gen_melodies.py: BELLS[] (more bell-set chimes),
// MELODIES[] (sectioned tunes). Both may be empty.
#include "chime_melody_data.h"

constexpr int N_GEN_BELLS = (int)(sizeof(GEN_BELLS) / sizeof(GEN_BELLS[0])) - GEN_BELLS_PAD;
constexpr int N_GEN_TUNES = (int)(sizeof(GEN_TUNES) / sizeof(GEN_TUNES[0])) - GEN_TUNES_PAD;

// ---- melodies loaded from chime packs on the card ----------------------------------------------
// A pack is a text file of melodies (format in docs/chime-packs.md). Each loaded melody is a small
// record plus its notes, allocated through the hook below so the device can put them in PSRAM.
constexpr int MAX_LOADED = MAX_PACKED;
struct Loaded {
    char     id[32];
    char     name[44];
    char     pack[20];
    uint8_t  cat;
    bool     bells;
    Note    *notes;          // sectioned melodies
    uint16_t count;
    uint16_t secEnd[4];
    uint16_t ms;
    uint8_t  strike;
    Bell     bell;           // bell sets: the strings below are owned by qbuf
    char    *qbuf;
};
Loaded *s_loaded[MAX_LOADED] = { nullptr };
int     s_nLoaded = 0;
void *(*g_alloc)(size_t) = malloc;
void  (*g_free)(void *)  = free;

char  s_catName[MAX_CATS][24] = { "Traditional", "Church bells", "Musical", "Christmas", "Custom" };
int   s_nCats = CAT_COUNT;

bool eqNoCase(const char *a, const char *b) {
    for (; *a && *b; ++a, ++b) { char x = *a, y = *b; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return false; }
    return *a == *b;
}

// Resolve a style number to one of the three shapes.
enum Kind { K_NONE, K_BELL, K_CUCKOO, K_SECT };
struct Resolved {
    Kind kind = K_NONE;
    const Bell *bell = nullptr;
    const Note *notes = nullptr;
    uint16_t count = 0;
    const uint16_t *secEnd = nullptr;
    uint16_t ms = 0;
    uint8_t strike = 60;
    const char *id = "", *name = "";
    uint8_t cat = CAT_TRADITIONAL;
};
Resolved resolve(int style) {
    Resolved r;
    if (style < 0) return r;
    if (style < N_LEGACY) { r.kind = K_BELL; r.bell = &LEGACY[style]; r.id = r.bell->id; r.name = r.bell->name; r.cat = r.bell->cat; return r; }
    if (style == CUCKOO) { r.kind = K_CUCKOO; r.id = "cuckoo"; r.name = "Cuckoo"; return r; }
    int i = style - STYLE_COUNT;
    if (i < N_GEN_BELLS) { r.kind = K_BELL; r.bell = &GEN_BELLS[i]; r.id = r.bell->id; r.name = r.bell->name; r.cat = r.bell->cat; return r; }
    i -= N_GEN_BELLS;
    if (i < N_GEN_TUNES) {
        const Sectioned &s = GEN_TUNES[i];
        r.kind = K_SECT; r.notes = s.notes; r.count = s.count; r.secEnd = s.secEnd; r.ms = s.msPerTick;
        r.strike = s.strikeMidi; r.id = s.id; r.name = s.name; r.cat = s.cat; return r;
    }
    i -= N_GEN_TUNES;
    if (i < s_nLoaded && s_loaded[i]) {
        const Loaded &c = *s_loaded[i];
        r.id = c.id; r.name = c.name; r.cat = c.cat;
        if (c.bells) { r.kind = K_BELL; r.bell = &c.bell; return r; }
        r.kind = K_SECT; r.notes = c.notes; r.count = c.count; r.secEnd = c.secEnd; r.ms = c.ms; r.strike = c.strike;
        return r;
    }
    return r;
}

// One row per instrument. ratio: partial frequencies against the note. amp / t60: strength and
// seconds to fall 60 dB for a quarter-hour note. The hour strike is the same material struck
// harder and left to ring (see HOUR_AMP and HOUR_T60). attackMs lets a gong swell.
struct ToneDef {
    const char *name;
    float ratio[3];
    float amp[3];
    float t60[3];
    float pitch;
    float attackMs;
};
const float HOUR_AMP[3] = { 1.0f, 1.4f, 1.9f };
const float HOUR_T60    = 1.75f;
constexpr float RING_CAP_S = 4.0f;   // a voice is cut here, at least 40 dB down

const ToneDef TONES[TONE_COUNT] = {
    // Tubular bells: a free-free bar rings at 1 : 2.76 : 5.40, which is why a tower clock sounds
    // like a clock and not like a bell. The default, and what the synth always was.
    { "Tubular bells",    { 1.0f, 2.76f, 5.40f }, { 1.00f, 0.40f, 0.16f }, { 2.8f, 1.1f, 0.45f }, 1.0f, 0 },
    // Grandfather clock rods: a thin steel rod struck by a hammer, brighter and drier than a tube.
    { "Grandfather rods", { 1.0f, 2.93f, 5.15f }, { 1.00f, 0.55f, 0.30f }, { 1.5f, 0.6f, 0.25f }, 1.0f, 0 },
    // A big hung bell: the minor-third partial over the note is what makes it a bell and not a tube.
    { "Cathedral bells",  { 1.0f, 1.20f, 2.00f }, { 1.00f, 0.62f, 0.50f }, { 6.0f, 4.5f, 2.5f }, 1.0f, 0 },
    // Cast brass: harder and brighter, with a shorter ring and partials that do not line up.
    { "Brass bells",      { 1.0f, 2.32f, 4.24f }, { 1.00f, 0.70f, 0.48f }, { 2.2f, 1.2f, 0.6f }, 1.0f, 0 },
    // A tower of small bells, an octave up, crisp and quick to clear for the next note.
    { "Carillon",         { 1.0f, 1.20f, 2.00f }, { 1.00f, 0.55f, 0.65f }, { 2.4f, 1.5f, 0.8f }, 2.0f, 0 },
    // A gong: partials nowhere near harmonic, a slow swell and a long, dark wash.
    { "Gong",             { 1.0f, 1.47f, 2.09f }, { 1.00f, 0.90f, 0.70f }, { 6.0f, 4.5f, 3.0f }, 1.0f, 55 },
    // A comb tine: one clear pitch with a tiny bright ping on top, gone in under a second.
    { "Music box",        { 1.0f, 6.27f, 3.00f }, { 1.00f, 0.28f, 0.10f }, { 0.8f, 0.16f, 0.10f }, 1.0f, 0 },
    // Hand-rung bells: nearly harmonic, a light shimmer, a medium ring.
    { "Handbells",        { 1.0f, 2.01f, 3.97f }, { 1.00f, 0.50f, 0.30f }, { 1.8f, 0.9f, 0.5f }, 1.0f, 0 },
    // An FM-style bell: clean and glassy, with non-integer upper partials.
    { "Synthesized bells", { 1.0f, 3.50f, 7.07f }, { 1.00f, 0.60f, 0.35f }, { 2.4f, 1.2f, 0.7f }, 1.0f, 0 },
    // Orchestral chimes: tubular bells played in a hall, brighter and with a longer tail.
    { "Orchestral chimes", { 1.0f, 2.76f, 5.40f }, { 1.00f, 0.60f, 0.30f }, { 4.5f, 1.8f, 0.8f }, 1.0f, 0 },
};
int g_tone = TONE_TUBE;

// Bell number of a sequence character: '1'..'9', 'a' = 10, 'b' = 11. 0 for anything else.
int bellOf(char c) { return c >= '1' && c <= '9' ? c - '0' : (c == 'a' ? 10 : (c == 'b' ? 11 : 0)); }
const char *sequenceFor(const Bell &b, int quarter) { return b.q[(quarter >= 1 && quarter <= 3) ? quarter - 1 : 3]; }

// "64:2" "60+64:4" "0:3" -> notes. Returns how many were written; stops quietly at `max`.
int parseSection(const char *s, Note *out, int max) {
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == '\t' || *s == ',') ++s;
        if (!*s) break;
        char *e;
        long a = strtol(s, &e, 10);
        if (e == s) { while (*s && *s != ' ' && *s != '\t') ++s; continue; }   // not a number: skip the word
        long b = 0;
        if (*e == '+') { s = e + 1; b = strtol(s, &e, 10); }
        long t = 1;
        if (*e == ':') { s = e + 1; t = strtol(s, &e, 10); }
        s = e;
        if (a < 0 || a > 127) a = 0;
        if (b < 0 || b > 127) b = 0;
        if (t < 1) t = 1; if (t > 64) t = 64;
        out[n++] = Note{ (uint8_t)a, (uint8_t)b, (uint8_t)t };
    }
    return n;
}

}  // namespace

const char *categoryName(int c) { return (c >= 0 && c < s_nCats) ? s_catName[c] : ""; }
int categoryCount() { return s_nCats; }
int categoryIndex(const char *name) {
    if (!name || !*name) return CAT_CUSTOM;
    if (eqNoCase(name, "church")) return CAT_CHURCH;
    if (eqNoCase(name, "classical")) return CAT_MUSICAL;
    for (int i = 0; i < s_nCats; ++i) if (eqNoCase(name, s_catName[i])) return i;
    if (s_nCats >= MAX_CATS) return CAT_CUSTOM;
    snprintf(s_catName[s_nCats], sizeof(s_catName[0]), "%s", name);
    return s_nCats++;
}

int customCount() { int n = 0; for (int i = 0; i < s_nLoaded; ++i) if (s_loaded[i] && s_loaded[i]->cat == CAT_CUSTOM) ++n; return n; }
int loadedCount() { return s_nLoaded; }
const char *stylePack(int style) {
    int i = style - STYLE_COUNT - N_GEN_BELLS - N_GEN_TUNES;
    return (i >= 0 && i < s_nLoaded && s_loaded[i]) ? s_loaded[i]->pack : "";
}
void setAllocator(void *(*alloc)(size_t), void (*release)(void *)) { g_alloc = alloc ? alloc : malloc; g_free = release ? release : free; }

int count() { return STYLE_COUNT + N_GEN_BELLS + N_GEN_TUNES + s_nLoaded; }

const char *styleName(int style) { return resolve(style).name; }
const char *styleId(int style)   { return resolve(style).id; }
int  styleCategory(int style)    { return resolve(style).cat; }
bool styleIsValid(int style)     { return resolve(style).kind != K_NONE; }
bool styleInRotation(int style)  { const Resolved r = resolve(style); return r.kind == K_BELL || (r.kind == K_SECT && r.count > 0); }
bool styleIsSectioned(int style) { return resolve(style).kind == K_SECT; }

int styleFromId(const char *id) {
    if (!id || !*id) return -1;
    const int n = count();
    for (int i = 0; i < n; ++i) if (!strcmp(resolve(i).id, id)) return i;
    return -1;
}

const char *toneName(int t) { return (t >= 0 && t < TONE_COUNT) ? TONES[t].name : ""; }
void setTone(int t) { if (t >= 0 && t < TONE_COUNT) g_tone = t; }
int  tone() { return g_tone; }

void clearLoaded() {
    for (int i = 0; i < MAX_LOADED; ++i) {
        if (!s_loaded[i]) continue;
        g_free(s_loaded[i]->notes); g_free(s_loaded[i]->qbuf); g_free(s_loaded[i]);
        s_loaded[i] = nullptr;
    }
    s_nLoaded = 0;
    s_nCats = CAT_COUNT;     // categories a pack invented go with it
}
void clearCustom() { clearLoaded(); }

namespace {
// One melody being read out of a pack. Allocated once per load (it is a few KB) and thrown away.
struct Builder {
    char     id[32], name[44];
    uint8_t  cat;
    bool     bells, any;
    Note     notes[160];
    int      count, nsec;
    uint16_t secEnd[4];
    uint16_t ms;
    uint8_t  strike;
    int      bellMidi[11], nb;
    float    unit;
    char     q[4][200];
    int      qlen[4];
};

void builderReset(Builder &b) {
    memset(&b, 0, sizeof(b));
    b.cat = CAT_CUSTOM; b.ms = 125; b.strike = 60; b.unit = 0.6f;
}

// "6 4 2 | 5 3" -> bell characters with '|' between phrases.
void parseBellSeq(const char *s, char *out, int outMax) {
    int n = 0;
    while (*s && n < outMax - 1) {
        while (*s == ' ' || *s == '\t' || *s == ',') ++s;
        if (!*s) break;
        if (*s == '|') { out[n++] = '|'; ++s; continue; }
        char *e; long v = strtol(s, &e, 10);
        if (e == s) { ++s; continue; }
        if (v >= 1 && v <= 11) out[n++] = "0123456789ab"[v];
        s = e;
    }
    out[n] = '\0';
}

// Finish the melody in `b` and add it to the library. Returns true if it was kept.
bool builderCommit(Builder &b, const char *pack) {
    if (!b.any || !b.id[0] || s_nLoaded >= MAX_LOADED) return false;
    for (int i = 0; i < count(); ++i) if (!strcmp(resolve(i).id, b.id)) return false;   // first one wins
    if (b.bells) {
        if (b.nb < 2) return false;
        for (int i = 0; i < 4; ++i) if (!b.q[i][0]) return false;
    } else {
        if (b.count == 0) return false;
        for (int i = b.nsec; i < 4; ++i) b.secEnd[i] = (uint16_t)b.count;    // missing sections are empty
    }
    Loaded *L = (Loaded *)g_alloc(sizeof(Loaded));
    if (!L) return false;
    memset(L, 0, sizeof(*L));
    snprintf(L->id, sizeof(L->id), "%s", b.id);
    snprintf(L->name, sizeof(L->name), "%s", b.name[0] ? b.name : b.id);
    snprintf(L->pack, sizeof(L->pack), "%s", pack ? pack : "");
    L->cat = b.cat; L->bells = b.bells;
    if (b.bells) {
        int total = 0; for (int i = 0; i < 4; ++i) total += (int)strlen(b.q[i]) + 1;
        L->qbuf = (char *)g_alloc((size_t)total);
        if (!L->qbuf) { g_free(L); return false; }
        char *w = L->qbuf;
        for (int i = 0; i < 4; ++i) { strcpy(w, b.q[i]); L->bell.q[i] = w; w += strlen(w) + 1; }
        L->bell.id = L->id; L->bell.name = L->name; L->bell.cat = b.cat;
        for (int i = 0; i < b.nb; ++i) L->bell.hz[i + 1] = midiHz(b.bellMidi[i]);
        L->bell.strikeHz = midiHz(b.strike); L->bell.unit = b.unit;
    } else {
        L->notes = (Note *)g_alloc(sizeof(Note) * (size_t)b.count);
        if (!L->notes) { g_free(L); return false; }
        memcpy(L->notes, b.notes, sizeof(Note) * (size_t)b.count);
        L->count = (uint16_t)b.count; L->ms = b.ms; L->strike = b.strike;
        for (int i = 0; i < 4; ++i) L->secEnd[i] = b.secEnd[i];
    }
    s_loaded[s_nLoaded++] = L;
    return true;
}
}  // namespace

int loadPack(const char *fallbackId, const char *text, char *packNameOut, int packNameMax) {
    if (!text) return 0;
    Builder *b = (Builder *)g_alloc(sizeof(Builder));
    if (!b) return 0;
    builderReset(*b);
    char pack[20] = "";
    snprintf(pack, sizeof(pack), "%s", fallbackId ? fallbackId : "");
    if (fallbackId && *fallbackId) { b->any = true; snprintf(b->id, sizeof(b->id), "custom:%s", fallbackId); snprintf(b->name, sizeof(b->name), "%s", fallbackId); }
    int added = 0;
    const char *p = text;
    while (*p) {
        const char *eol = strchr(p, '\n');
        char line[420];
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len); line[len] = '\0';
        p = eol ? eol + 1 : p + len;
        char *hash = strchr(line, '#'); if (hash) *hash = '\0';
        char *q = line; while (*q == ' ' || *q == '\t' || *q == '\r') ++q;
        size_t l = strlen(q); while (l && (q[l - 1] == ' ' || q[l - 1] == '\r' || q[l - 1] == '\t')) q[--l] = '\0';
        if (!l) continue;
        auto val = [](char *x, size_t skip) { x += skip; while (*x == ' ') ++x; return x; };
        if (q[0] == '[') {                                       // a new melody
            if (builderCommit(*b, pack)) ++added;
            builderReset(*b);
            char *e = strchr(q, ']'); if (e) *e = '\0';
            snprintf(b->id, sizeof(b->id), "%s", q + 1);
            b->any = true;
        }
        else if (!strncmp(q, "pack:", 5))     snprintf(pack, sizeof(pack), "%s", val(q, 5));
        else if (!strncmp(q, "name:", 5))     snprintf(b->name, sizeof(b->name), "%s", val(q, 5));
        else if (!strncmp(q, "category:", 9)) b->cat = (uint8_t)categoryIndex(val(q, 9));
        else if (!strncmp(q, "kind:", 5))     b->bells = !strncmp(val(q, 5), "bell", 4);
        else if (!strncmp(q, "tempo:", 6))    { int v = atoi(q + 6); if (v >= 40 && v <= 600) b->ms = (uint16_t)v; }
        else if (!strncmp(q, "strike:", 7))   { int v = atoi(q + 7); if (v >= 36 && v <= 96) b->strike = (uint8_t)v; }
        else if (!strncmp(q, "unit:", 5))     { float v = (float)atof(q + 5); if (v >= 0.15f && v <= 2.0f) b->unit = v; }
        else if (!strncmp(q, "bells:", 6)) {
            b->nb = 0; const char *c = q + 6;
            while (*c && b->nb < 11) { char *e; long v = strtol(c, &e, 10); if (e == c) break; b->bellMidi[b->nb++] = (int)v; c = e; }
            b->bells = true;
        }
        else if (q[0] == 'q' && q[1] >= '1' && q[1] <= '4' && q[2] == ':') { parseBellSeq(q + 3, b->q[q[1] - '1'], (int)sizeof(b->q[0])); b->bells = true; }
        else if (b->nsec < 4 && !b->bells) {
            b->count += parseSection(q, b->notes + b->count, 160 - b->count);
            b->secEnd[b->nsec++] = (uint16_t)b->count;
        }
    }
    if (builderCommit(*b, pack)) ++added;
    g_free(b);
    if (packNameOut && packNameMax > 0) snprintf(packNameOut, (size_t)packNameMax, "%s", pack);
    return added;
}

int addCustom(const char *slug, const char *text) {
    const int before = s_nLoaded;
    loadPack(slug, text, nullptr, 0);
    return s_nLoaded > before ? STYLE_COUNT + N_GEN_BELLS + N_GEN_TUNES + before : -1;
}

int phrasesAt(int style, int quarter) {
    const Resolved r = resolve(style);
    if (r.kind == K_SECT) return quarter <= 0 || quarter > 3 ? 4 : quarter;
    if (r.kind != K_BELL) return 0;
    int n = 1;
    for (const char *c = sequenceFor(*r.bell, quarter); *c; ++c) if (*c == '|') ++n;
    return n;
}

int strikesFor(int hour24) {
    const int h = ((hour24 % 12) + 12) % 12;
    return h == 0 ? 12 : h;
}

int quarterSequence(int style, int quarter, char *out, int outMax) {
    const Resolved r = resolve(style);
    if (r.kind != K_BELL || outMax < 1) { if (outMax > 0) out[0] = '\0'; return 0; }
    int n = 0;
    for (const char *c = sequenceFor(*r.bell, quarter); *c && n < outMax - 1; ++c) out[n++] = *c;
    out[n] = '\0';
    return n;
}

float bellHz(int style, int bell) {
    const Resolved r = resolve(style);
    if (r.kind != K_BELL || bell < 1 || bell > 11) return 0.0f;
    return r.bell->hz[bell];
}

float strikeHz(int style) {
    const Resolved r = resolve(style);
    if (r.kind == K_BELL) return r.bell->strikeHz;
    if (r.kind == K_SECT) return midiHz(r.strike);
    return 0.0f;
}

float tuneSeconds(int style, int quarter) {
    static Player p;   // large: not for a task's stack
    p.begin(style, 12, quarter, false);
    return p.scheduledSeconds();
}

void Player::addEvent(uint32_t start, float hz, float gain, uint8_t kind) {
    if (m_nEv >= MAX_EVENTS) { m_trunc = true; return; }
    m_ev[m_nEv++] = Event{ start, hz, gain, kind };
}

void Player::begin(int style, int hour24, int quarter, bool strikeOnly) {
    memset(m_voice, 0, sizeof(m_voice));
    m_nEv = 0; m_next = 0; m_pos = 0; m_done = true; m_trunc = false;
    const Resolved r = resolve(style);
    if (r.kind == K_NONE) return;
    if (quarter < 0 || quarter > 3) quarter = 0;
    m_style = style;
    const float sr = (float)SAMPLE_RATE;

    if (r.kind == K_CUCKOO) {
        // One call per quarter passed at :15 :30 :45 (1, 2, 3), the hour count on the hour.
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

    float t = 0.10f;
    float strikeAt = 0.0f;
    if (!strikeOnly) {
        if (r.kind == K_BELL) {
            const Bell &tune = *r.bell;
            const char *seq = sequenceFor(tune, quarter);
            for (const char *c = seq; *c; ++c) {
                if (*c == '|') continue;
                const int bell = bellOf(*c);
                if (!bell) continue;
                // The last note of a phrase is held for two beats: the next character is a phrase
                // break or the end of the sequence.
                const bool last = (c[1] == '|' || c[1] == '\0');
                addEvent((uint32_t)(t * sr), tune.hz[bell], 1.0f, 0);
                t += (last ? 2.0f : 1.0f) * tune.unit;
            }
        } else {
            const int sections = phrasesAt(style, quarter);
            const float tick = (float)r.ms / 1000.0f;
            for (int s = 0; s < sections; ++s) {
                const int from = s == 0 ? 0 : r.secEnd[s - 1];
                const int to = r.secEnd[s];
                for (int i = from; i < to; ++i) {
                    const Note &n = r.notes[i];
                    const float g = n.b ? 0.72f : 1.0f;
                    if (n.a) addEvent((uint32_t)(t * sr), midiHz(n.a), g, 0);
                    if (n.b) addEvent((uint32_t)(t * sr), midiHz(n.b), g, 0);
                    t += (float)n.ticks * tick;
                }
                t += 0.12f;   // a breath between sections
            }
        }
        strikeAt = t + 0.9f;   // a breath after the tune, then one stroke per hour, unhurried
    } else {
        strikeAt = 0.25f;
    }
    if (quarter == 0) {
        t = strikeAt;
        const int n = strikesFor(hour24);
        const float hz = strikeHz(style);
        for (int i = 0; i < n; ++i) {
            addEvent((uint32_t)(t * sr), hz, 1.0f, 1);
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
    v->gain = (e.kind == 1 ? m_gStrike : m_gChime) * e.gain;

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
    float t60_0 = 0.0f;
    for (int i = 0; i < 3; ++i) {
        const float hz = e.hz * td.pitch * td.ratio[i];
        const float amp = td.amp[i] * (hour ? HOUR_AMP[i] : 1.0f);
        const float t60 = td.t60[i] * (hour ? HOUR_T60 : 1.0f);
        if (i == 0) t60_0 = t60;
        if (hz > 0.45f * sr) { v->p[i] = Partial{ 0, 0, 1, 0 }; continue; }   // above what 16 kHz holds
        const float w = 2.0f * PI_F * hz / sr;
        const float r = powf(10.0f, -3.0f / (t60 * sr));
        v->p[i] = Partial{ amp, 0.0f, r * cosf(w), r * sinf(w) };
    }
    v->att = td.attackMs * sr / 1000.0f;
    v->left = (int32_t)((t60_0 < RING_CAP_S ? t60_0 : RING_CAP_S) * sr);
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
        return (sinf(v.phase) + 0.12f * sinf(2.0f * v.phase) + 0.05f * sinf(3.0f * v.phase)) * env * 0.8f * v.gain;
    }
    float y = 0.0f;
    for (int i = 0; i < 3; ++i) {
        Partial &p = v.p[i];
        const float c = p.rc * p.c - p.rs * p.s;
        const float s = p.rs * p.c + p.rc * p.s;
        p.c = c; p.s = s;
        y += s;
    }
    if (v.att > 0.0f && v.n < v.att) y *= v.n / v.att;
    v.n += 1.0f;
    if (--v.left <= 0) v.on = false;
    return y * v.gain;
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
