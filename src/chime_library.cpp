#include "chime_library.h"

#include "audio.h"
#include "chime_synth.h"
#include "theme_sd.h"
#include "theme_select.h"

#ifdef ARDUINO
#include <Arduino.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <SD.h>
#endif

#include <stdio.h>
#include <string.h>

namespace {

// No ceiling at all any more, and that is the point. Chimes are STREAMED off the card rather
// than loaded, so the only thing a length costs is the seconds it takes to play. The limit
// existed because the whole file was held in memory, and on a chip where the clock alone takes
// two and a half megabytes there is no length that is both generous and safe. Somebody wanting
// a cuckoo clock, or a full Westminster with twelve strikes, can have one.

struct Entry {
    char slug[theme_select::MAX_SLUG_LEN];   // "" for a built-in
    char name[40];
    int  builtin;                            // index into the flash library, or -1
    int  synth;                              // a chime_synth style number, or -1
    int  cat;                                // chime_synth::Category, or REC_CAT for recordings
};

// Every synthesised melody, then flash recordings, then one per theme.
constexpr int REC_CAT  = chime_synth::MAX_CATS;           // "Recordings": flash clips and theme chimes
constexpr int LIST_MAX = theme_select::MAX_THEMES + 4 + chime_synth::MAX_MELODIES;
Entry  s_list[LIST_MAX];
int    s_count = 0;
int    s_sel   = 0;
// The picker can be narrowed to one category, which is what keeps scrolling through forty
// melodies from being an ordeal. -1 = all. s_view maps a position in the narrowed list to s_list.
int    s_filter = -1;
int    s_view[LIST_MAX];
int    s_nView = 0;

#ifdef ARDUINO
constexpr const char *NVS_NS  = "capsuleradar";
// The identity, not the index. "b:<n>" is a built-in, "t:<slug>" is a theme's.
constexpr const char *NVS_KEY = "chimeSel";   // "b:<n>" flash, "m:<id>" melody ("s:<n>" is the old form), "t:<slug>" theme
#endif

// A theme's display name, out of its own theme.json. Falls back to the slug, which is ugly but
// never wrong; a picker listing "modern-2th5" is worse than one listing "Modern" and far
// better than one listing nothing.
void theme_name(const char *slug, char *out, size_t outLen) {
    snprintf(out, outLen, "%s", slug);
#ifdef ARDUINO
    char path[64];
    snprintf(path, sizeof(path), "/themes/%s/theme.json", slug);
    File f = SD.open(path, FILE_READ);
    if (!f) return;
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) return;
    const char *n = doc["name"].as<const char *>();
    if (n && *n) snprintf(out, outLen, "%s", n);
#endif
}

// Does this theme ship a chime? Read from its own manifest rather than by probing for the
// file, for the reason every other loader on this device does: a push never deletes from the
// card, so a chime.pcm from an older push of the same theme outlives the design that wanted
// it, and offering it would be listing a sound the theme has already dropped.
bool theme_has_chime(const char *slug) {
#ifdef ARDUINO
    char path[64];
    snprintf(path, sizeof(path), "/themes/%s/theme.json", slug);
    File f = SD.open(path, FILE_READ);
    if (!f) return false;
    JsonDocument doc;
    const DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) return false;
    for (JsonVariantConst v : doc["assets"].as<JsonArrayConst>()) {
        const char *a = v.as<const char *>();
        if (a && !strcmp(a, "chime.pcm")) return true;
    }
#else
    (void)slug;
#endif
    return false;
}

// Nothing to load. A built-in needs its index handed to the flash player; a theme's is read
// off the card at the moment it rings.
void load_selected() {
    if (s_sel < 0 || s_sel >= s_count) return;
    const Entry &e = s_list[s_sel];
    if (e.builtin >= 0) audio_set_chime(e.builtin);
}

void path_for(const Entry &e, char *out, size_t outLen) {
    snprintf(out, outLen, "/themes/%s/chime.pcm", e.slug);
}

void save() {
#ifdef ARDUINO
    if (s_sel < 0 || s_sel >= s_count) return;
    char id[48];
    const Entry &e = s_list[s_sel];
    if (e.builtin >= 0)    snprintf(id, sizeof(id), "b:%d", e.builtin);
    else if (e.synth >= 0) snprintf(id, sizeof(id), "m:%s", chime_synth::styleId(e.synth));
    else                   snprintf(id, sizeof(id), "t:%s", e.slug);
    Preferences p;
    if (!p.begin(NVS_NS, false)) return;
    p.putString(NVS_KEY, id);
    p.end();
#endif
}

// Find the stored identity in the list that exists NOW. A theme that has been deleted since is
// simply not there, and the first built-in stands in rather than silence on the hour.
int restore_index() {
#ifdef ARDUINO
    Preferences p;
    if (!p.begin(NVS_NS, true)) return 0;
    String id = p.getString(NVS_KEY, "");
    p.end();
    if (id.length() == 0) {
        // Never chosen: default to Westminster Quarters, so a fresh Orb counts :15 :30 :45 and
        // the hour without anyone opening Settings. A saved choice always wins over this.
        for (int i = 0; i < s_count; ++i) if (s_list[i].synth == chime_synth::WESTMINSTER) return i;
        return 0;
    }
    if (id.startsWith("b:")) {
        const int n = id.substring(2).toInt();
        for (int i = 0; i < s_count; ++i) if (s_list[i].builtin == n) return i;
    } else if (id.startsWith("m:")) {
        const int st = chime_synth::styleFromId(id.c_str() + 2);
        for (int i = 0; i < s_count; ++i) if (st >= 0 && s_list[i].synth == st) return i;
    } else if (id.startsWith("s:")) {
        const int n = id.substring(2).toInt();
        for (int i = 0; i < s_count; ++i) if (s_list[i].synth == n) return i;
    } else if (id.startsWith("t:")) {
        const char *want = id.c_str() + 2;
        for (int i = 0; i < s_count; ++i) if (!strcmp(s_list[i].slug, want)) return i;
    }
    Serial.printf("[chime] saved choice \"%s\" is not installed; falling back\n", id.c_str());
#endif
    return 0;
}

#ifdef ARDUINO
void *psram_alloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }
void  psram_free(void *p)   { heap_caps_free(p); }
#endif

// Chime packs: every /chimes/*.chimes on the card is a pack of melodies, and every /chimes/*.chime
// is a single one (format in docs/chime-packs.md and chime_synth.h). The library is rebuilt from
// the card each time, so deleting a file removes its chimes. The records live in PSRAM.
void load_packs() {
    chime_synth::clearLoaded();
#ifdef ARDUINO
    chime_synth::setAllocator(psram_alloc, psram_free);
    if (!SD.exists("/chimes")) return;
    File dir = SD.open("/chimes");
    if (!dir) return;
    for (File f = dir.openNextFile(); f; f = dir.openNextFile()) {
        const char *nm = f.name();
        const char *base = strrchr(nm, '/'); base = base ? base + 1 : nm;
        const size_t blen = strlen(base);
        const bool pack   = blen > 7 && strcasecmp(base + blen - 7, ".chimes") == 0;
        const bool single = blen > 6 && strcasecmp(base + blen - 6, ".chime") == 0;
        if (f.isDirectory() || (!pack && !single) || base[0] == '.') { f.close(); continue; }
        char slug[24];
        const size_t ext = pack ? 7 : 6;
        snprintf(slug, sizeof(slug), "%.*s", (int)(blen - ext > 20 ? 20 : blen - ext), base);
        const size_t sz = f.size() < 32768 ? f.size() : 32768;
        char *buf = (char *)heap_caps_malloc(sz + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (buf) {
            const size_t got = f.read((uint8_t *)buf, sz);
            buf[got] = '\0';
            char packName[24];
            const int n = chime_synth::loadPack(single ? slug : "", buf, packName, sizeof(packName));
            Serial.printf("[chime] %s \"%s\": %d melod%s\n", pack ? "pack" : "file", slug, n, n == 1 ? "y" : "ies");
            heap_caps_free(buf);
        }
        f.close();
    }
    dir.close();
#endif
}

void rebuild_view() {
    s_nView = 0;
    for (int i = 0; i < s_count; ++i)
        if (s_filter < 0 || s_list[i].cat == s_filter) s_view[s_nView++] = i;
}

void build() {
    s_count = 0;
    // The synthesised library first, grouped by category, so the default (Westminster) is always
    // the first thing in the list and a picker narrowed to "All" still reads in a sensible order.
    const int total = chime_synth::count();
    for (int cat = 0; cat < chime_synth::categoryCount(); ++cat)
        for (int st = 0; st < total && s_count < LIST_MAX; ++st) {
            if (!chime_synth::styleIsValid(st) || chime_synth::styleCategory(st) != cat) continue;
            Entry &e = s_list[s_count++];
            e.slug[0] = '\0'; e.builtin = -1; e.synth = st; e.cat = cat;
            snprintf(e.name, sizeof(e.name), "%s", chime_synth::styleName(st));
        }
    // Flash recordings: still here for anyone who likes the sampled Westminster better.
    const int builtins = audio_chime_count();
    for (int i = 0; i < builtins && s_count < LIST_MAX; ++i) {
        Entry &e = s_list[s_count++];
        e.slug[0] = '\0'; e.builtin = i; e.synth = -1; e.cat = REC_CAT;
        snprintf(e.name, sizeof(e.name), "%s (recording)", audio_chime_name(i));
    }
    char slugs[theme_select::MAX_THEMES][theme_select::MAX_SLUG_LEN];
    const int n = theme_select::listInstalled(slugs);
    for (int i = 0; i < n && s_count < LIST_MAX; ++i) {
        if (!theme_has_chime(slugs[i])) continue;
        Entry &e = s_list[s_count++];
        snprintf(e.slug, sizeof(e.slug), "%s", slugs[i]);
        e.builtin = -1; e.synth = -1; e.cat = REC_CAT;
        theme_name(slugs[i], e.name, sizeof(e.name));
    }
    rebuild_view();
}

}  // namespace

void chime_library::begin() {
    load_packs();
    build();
    s_sel = restore_index();
    load_selected();
#ifdef ARDUINO
    Serial.printf("[chime] %d available, playing \"%s\"\n", s_count, name(s_sel));
#endif
}

void chime_library::rescan() {
    // The identity is re-found in the rebuilt list, so installing an unrelated theme cannot
    // silently move somebody's chime to a different one.
    load_packs();
    build();
    s_sel = restore_index();
    load_selected();
}

// ---- the picker's view: everything below speaks in positions within the current filter --------
int chime_library::count() { return s_nView; }

const char *chime_library::name(int idx) {
    if (idx < 0 || idx >= s_nView) return "";
    return s_list[s_view[idx]].name;
}

int chime_library::selected() {
    for (int i = 0; i < s_nView; ++i) if (s_view[i] == s_sel) return i;
    return 0;      // the chosen one is filtered out: the picker opens at the top of the list
}

void chime_library::select(int idx) {
    if (idx < 0 || idx >= s_nView) return;
    s_sel = s_view[idx];
    save();
    load_selected();
}

void chime_library::preview(int idx) {
    if (idx < 0 || idx >= s_nView) return;
    const Entry &e = s_list[s_view[idx]];
    if (e.builtin >= 0) { audio_preview_chime(e.builtin); return; }
    // Half past: two phrases of the tune, or two calls of the cuckoo. Long enough to know the
    // tune, short enough that scrolling past it is not an ordeal, and the next one interrupts.
    if (e.synth >= 0) { audio_play_synth_chime(e.synth, 3, 2, true); return; }
    // Streamed, so scrolling the picker costs nothing but the reads, and there is no buffer
    // to keep alive or free under a task that might still be reading it.
    char path[64];
    path_for(e, path, sizeof(path));
    audio_play_file(path, true);
}

void chime_library::setFilter(int cat) { s_filter = cat < -1 ? -1 : (cat > REC_CAT ? REC_CAT : cat); rebuild_view(); }
int  chime_library::filter() { return s_filter; }
const char *chime_library::filterName() {
    if (s_filter < 0) return "All";
    if (s_filter == REC_CAT) return "Recordings";
    return chime_synth::categoryName(s_filter);
}
void chime_library::nextFilter() {
    // All -> each category that has something in it -> Recordings -> All.
    for (int step = 0; step <= REC_CAT + 1; ++step) {
        s_filter = s_filter >= REC_CAT ? -1 : s_filter + 1;
        rebuild_view();
        if (s_nView > 0) return;
    }
    s_filter = -1; rebuild_view();
}
void chime_library::filterToSelected() {
    s_filter = (s_sel >= 0 && s_sel < s_count) ? s_list[s_sel].cat : -1;
    rebuild_view();
}

int chime_library::selectedStyle() { return (s_sel >= 0 && s_sel < s_count) ? s_list[s_sel].synth : -1; }

void chime_library::playSelected() {
    if (s_sel < 0 || s_sel >= s_count) return;
    const Entry &e = s_list[s_sel];
    if (e.builtin >= 0) { audio_play(AUDIO_CHIME); return; }
    if (e.synth >= 0) { audio_play_synth_chime(e.synth, 12, 0, false); return; }
    char path[64];
    path_for(e, path, sizeof(path));
    audio_play_file(path, false);
}

bool chime_library::selectedIsQuarterChime() {
    return s_sel >= 0 && s_sel < s_count && s_list[s_sel].synth >= 0;
}

void chime_library::playAt(int hour24, int quarter) {
    if (s_sel < 0 || s_sel >= s_count) return;
    const Entry &e = s_list[s_sel];
    if (e.synth >= 0) { audio_play_synth_chime(e.synth, hour24, quarter, false); return; }
    if (quarter == 0) playSelected();
}

void chime_library::playStyle(int style, int hour24, int quarter, bool strikeOnly, bool preview) {
    audio_play_synth_chime(style, hour24, quarter, preview, strikeOnly);
}
