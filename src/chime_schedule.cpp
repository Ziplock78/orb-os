#include "chime_schedule.h"
#include "chime_synth.h"

#include <string.h>

namespace chime_schedule {

const char *modeName(int m) {
    static const char *N[M_COUNT] = { "Quarter hours", "Half hours", "Hourly", "Strike only", "Silent" };
    return (m >= 0 && m < M_COUNT) ? N[m] : "";
}
const char *playlistName(int p) {
    static const char *N[P_COUNT] = { "One melody", "Random", "Rotate", "Seasonal" };
    return (p >= 0 && p < P_COUNT) ? N[p] : "";
}

bool inQuietHours(const Config &c, int h) {
    if (!c.quietOn || c.quietStart == c.quietEnd) return false;
    if (c.quietStart < c.quietEnd) return h >= c.quietStart && h < c.quietEnd;
    return h >= c.quietStart || h < c.quietEnd;       // wraps midnight
}

Plan planFor(const Config &c, int hour24, int quarter) {
    Plan none{ false, false };
    if (c.mode == M_SILENT) return none;
    if (inQuietHours(c, hour24)) return none;
    switch (c.mode) {
        case M_QUARTERS:    return Plan{ true, false };
        case M_HALVES:      return (quarter == 0 || quarter == 2) ? Plan{ true, false } : none;
        case M_HOURLY:      return quarter == 0 ? Plan{ true, false } : none;
        case M_STRIKE_ONLY: return quarter == 0 ? Plan{ true, true } : none;
    }
    return none;
}

bool christmasSeason(int month, int mday) { return month == 12 && mday >= 1 && mday <= 26; }

namespace {
// Eligible for a shuffle or a rotation: in the library proper, and no carols out of season.
bool eligible(int style, bool xmas) {
    if (!chime_synth::styleInRotation(style)) return false;
    const bool carol = chime_synth::styleCategory(style) == chime_synth::CAT_CHRISTMAS;
    return xmas ? true : !carol;
}
int nextEligible(int from, bool xmas, bool onlyCarols) {
    const int n = chime_synth::count();
    for (int k = 1; k <= n; ++k) {
        const int i = ((from + k) % n + n) % n;
        if (onlyCarols) { if (chime_synth::styleInRotation(i) && chime_synth::styleCategory(i) == chime_synth::CAT_CHRISTMAS) return i; }
        else if (eligible(i, xmas)) return i;
    }
    return from;
}
}  // namespace

int pickMelody(const Config &c, int selected, int month, int mday, int &rot, uint32_t rnd) {
    const bool xmas = christmasSeason(month, mday);
    if (c.playlist == P_SEASONAL) {
        if ((month == 12 && mday == 31) || (month == 1 && mday == 1)) {
            const int s = chime_synth::styleFromId("auld_lang_syne");
            if (s >= 0) return s;
        }
        if (xmas) { rot = nextEligible(rot, true, true); return rot; }
        return selected;
    }
    if (c.playlist == P_ROTATE) { rot = nextEligible(rot, xmas, false); return rot; }
    if (c.playlist == P_RANDOM) {
        const int n = chime_synth::count();
        int pool = 0;
        for (int i = 0; i < n; ++i) if (eligible(i, xmas)) ++pool;
        if (pool == 0) return selected;
        int want = (int)(rnd % (uint32_t)pool);
        for (int i = 0; i < n; ++i) if (eligible(i, xmas) && want-- == 0) return i;
    }
    return selected;
}

}  // namespace chime_schedule
