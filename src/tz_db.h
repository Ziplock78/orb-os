#pragma once
// The time zones whose clocks change, or did in 2026: "America/New_York" ->
// "EST5EDT,M3.2.0,M11.1.0". Everywhere else a place's offset from UTC says all there is to say.
// The table is made by tools/gen_tz_db.py. No Arduino in here, so tests/tz_db_test.cpp runs it
// on the host.
#include <string.h>

namespace tz_db {
struct Zone {
    const char *name;
    long        low, high;   // the offsets it showed in 2026, in seconds east of UTC
    const char *posix;       // its rule from now on
};
}  // namespace tz_db

#include "tz_db_data.h"      // TZ_DB[], made of those

namespace tz_db {
// A zone by name, or nullptr when the table has no such name.
inline const Zone *find(const char *name) {
    for (const auto &z : TZ_DB) if (!strcmp(z.name, name)) return &z;
    return nullptr;
}

// Some zone that changes its clocks by this rule. nullptr for an offset, which changes nothing.
inline const Zone *with_rule(const char *posix) {
    for (const auto &z : TZ_DB) if (strchr(posix, ',') && !strcmp(z.posix, posix)) return &z;
    return nullptr;
}

// CAN THIS CLOCK BE SET FOR THIS PLACE? Firmware up to 2.19 did not save what its clock was set
// for, and the scope may have been pointed somewhere else since.
//   saved, shown    the clock: what that firmware saved, and the offset it shows right now
//   here, offset    the place: its zone in the table, if it has one, and its offset right now
inline bool could_be(const char *saved, long shown, const Zone *here, long offset) {
    if (const Zone *rule = with_rule(saved)) {
        // A rule, from the old /legacy page: the same two times as here...
        if (here && strchr(here->posix, ',')) return rule->low == here->low && rule->high == here->high;
        return offset == rule->low || offset == rule->high;   // ...or one of them all year
    }
    // An offset: the time it is here, or the time it was here in 2026, before the clocks changed
    // (issue #27) or the law did.
    return shown == offset || (here && (shown == here->low || shown == here->high));
}
}  // namespace tz_db
