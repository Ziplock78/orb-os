#pragma once
// When the clock rings, and which melody it rings. Pure logic (no ESP32): tests/chime_schedule_test.cpp
// runs it on a desktop.
//
//   Mode        :15   :30   :45   :00
//   Quarters     x     x     x     x   (the tune grows through the hour, the hour counts)
//   Half hours         x           x
//   Hourly                         x   (the whole tune, then the strikes)
//   Strike only                    x   (the strikes alone, no tune)
//   Silent
//
// Quiet hours suppress everything in the window, strikes included.
#include <stdint.h>

namespace chime_schedule {

enum Mode { M_QUARTERS = 0, M_HALVES, M_HOURLY, M_STRIKE_ONLY, M_SILENT, M_COUNT };
enum Playlist { P_SINGLE = 0, P_RANDOM, P_ROTATE, P_SEASONAL, P_COUNT };

struct Config {
    uint8_t mode       = M_QUARTERS;
    uint8_t playlist   = P_SINGLE;
    bool    quietOn    = false;
    uint8_t quietStart = 22;      // hour 0..23 the quiet window opens
    uint8_t quietEnd   = 7;       // hour 0..23 it closes (the chime at this hour rings)
};

const char *modeName(int mode);
const char *playlistName(int playlist);

// True when the window covers this hour. A window that wraps midnight (22 -> 7) is normal.
bool inQuietHours(const Config &c, int hour24);

struct Plan { bool play; bool strikeOnly; };
// quarter: 0 = top of the hour, 1/2/3 = :15 :30 :45.
Plan planFor(const Config &c, int hour24, int quarter);

// Christmas season, for the seasonal playlist and for keeping carols out of July: Dec 1 to Dec 26.
bool christmasSeason(int month, int mday);

// Pick the melody for the coming clock hour. `selected` is the style chosen in Settings (what a
// single-melody playlist rings). `rot` is the rotation cursor, kept by the caller and saved.
// `rnd` is any random number. Returns a chime_synth style number.
int pickMelody(const Config &c, int selected, int month, int mday, int &rot, uint32_t rnd);

}  // namespace chime_schedule
