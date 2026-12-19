// Host test for src/tz_db.h: a few of its rules really do move the clock at the daylight saving
// changes, and none is written in a way that some Orb would misread.
//
//   c++ -std=c++17 -Wall -Wextra -Isrc tests/tz_db_test.cpp -o /tmp/tz_db_test && /tmp/tz_db_test
//
// This computer's C library interprets the rules here, and the Orb's is not the same one: it
// takes an hour before midnight ("/-1") for an enormous one. See gen_tz_db.py.
#include "tz_db.h"
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <time.h>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

// "HH:MM" of a UTC instant in a zone of the table.
static std::string local(const char *zone, time_t utc) {
    const tz_db::Zone *z = tz_db::find(zone);
    if (!z) return "not in the table";
    setenv("TZ", z->posix, 1);
    tzset();
    struct tm t;
    localtime_r(&utc, &t);
    char s[8];
    strftime(s, sizeof(s), "%H:%M", &t);
    return s;
}

int main() {
    for (const auto &z : TZ_DB) {
        CHECK(!strstr(z.posix, "/-"));
        CHECK(strcmp(z.posix, "CET-1CEST,M3.5.0,M10.5.0/3"));   // Arizona, to every release up to 2.19

        // Each month of 2027 is at one of the two offsets.
        setenv("TZ", z.posix, 1);
        tzset();
        for (time_t t = 1800000000; t < 1800000000 + 365 * 86400; t += 30 * 86400) {
            struct tm l;
            localtime_r(&t, &l);
            CHECK(l.tm_gmtoff == z.low || l.tm_gmtoff == z.high);
        }
    }
    CHECK(!tz_db::find("America/Phoenix"));   // never changes, so the offset is enough
    CHECK(!tz_db::find(""));
    // Every rule on the /legacy list that changes is found; an offset never is, not even one that
    // a zone has settled on since.
    for (const char *rule : {"GMT0BST,M3.5.0/1,M10.5.0", "EET-2EEST,M3.5.0/3,M10.5.0/4", "EST5EDT,M3.2.0,M11.1.0",
                             "CST6CDT,M3.2.0,M11.1.0", "MST7MDT,M3.2.0,M11.1.0", "PST8PDT,M3.2.0,M11.1.0",
                             "AKST9AKDT,M3.2.0,M11.1.0", "AEST-10AEDT,M10.1.0,M4.1.0/3", "NZST-12NZDT,M9.5.0,M4.1.0/3"})
        CHECK(tz_db::with_rule(rule));
    CHECK(!tz_db::with_rule("<+00>0"));
    CHECK(!tz_db::with_rule("MST7"));

    // Clocks set by an older firmware, when the first forecast arrives in December.
    const long H = 3600;
    const auto could = [](const char *saved, long shown, const char *here, long offset) {
        return tz_db::could_be(saved, shown, tz_db::find(here), offset);
    };
    CHECK(could("<+01>-1", 1 * H, "Europe/London", 0));                  // issue #27: located in summer
    CHECK(could("<+00>0", 0, "Europe/London", 0));                       // ...or in winter
    CHECK(could("<+09>-9", 9 * H, "Asia/Tokyo", 9 * H));
    CHECK(could("<-08>8", -8 * H, "America/Vancouver", -7 * H));         // located before the law changed
    CHECK(could("CST6CDT,M3.2.0,M11.1.0", -6 * H, "America/Chicago", -6 * H));
    CHECK(could("CST6CDT,M3.2.0,M11.1.0", -6 * H, "America/Mexico_City", -6 * H));   // the old page's guess
    CHECK(could("MST7MDT,M3.2.0,M11.1.0", -7 * H, "America/Edmonton", -6 * H));      // ...before the law changed
    CHECK(could("CST6CDT,M3.2.0,M11.1.0", -6 * H, "America/Edmonton", -6 * H));      // ...and after
    CHECK(!could("<-05>5", -5 * H, "Europe/London", 0));                 // the scope is somewhere else
    CHECK(!could("EST5EDT,M3.2.0,M11.1.0", -5 * H, "America/Chicago", -6 * H));
    CHECK(!could("EST5EDT,M3.2.0,M11.1.0", -5 * H, "America/Chicago", -5 * H));      // an hour in November
    CHECK(!could("UTC0", 0, "America/New_York", -5 * H));

    // Either side of each change. 2027: the US on 14 March and 7 November, Europe on 28 March.
    CHECK(local("America/New_York", 1805007599) == "01:59");   // 06:59:59 UTC
    CHECK(local("America/New_York", 1805007600) == "03:00");
    CHECK(local("America/New_York", 1825567199) == "01:59");   // 05:59:59 UTC
    CHECK(local("America/New_York", 1825567200) == "01:00");
    CHECK(local("Europe/London", 1806195599) == "00:59");      // 00:59:59 UTC
    CHECK(local("Europe/London", 1806195600) == "02:00");
    CHECK(local("Europe/Madrid", 1806195599) == "01:59");
    CHECK(local("Europe/Madrid", 1806195600) == "03:00");
    CHECK(local("America/Nuuk", 1806195599) == "22:59");
    CHECK(local("America/Nuuk", 1806195600) == "00:00");
    CHECK(local("Australia/Sydney", 1800000000) == "19:00");   // January, and their summer

    puts(g_fail ? "FAILED" : "ok");
    return g_fail ? 1 : 0;
}
