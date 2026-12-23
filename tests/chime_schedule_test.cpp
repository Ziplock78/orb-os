// Host test for src/chime_schedule: g++ -std=c++17 -Isrc tests/chime_schedule_test.cpp src/chime_schedule.cpp src/chime_synth.cpp -o /tmp/chime_sched_test
#include "chime_schedule.h"
#include "chime_synth.h"
#include <cstdio>
#include <set>
using namespace chime_schedule;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main() {
    Config c;
    // Modes
    for (int q = 0; q < 4; ++q) CHECK(planFor(c, 10, q).play && !planFor(c, 10, q).strikeOnly, "quarters rings q%d", q);
    c.mode = M_HALVES;  CHECK(!planFor(c, 10, 1).play && planFor(c, 10, 2).play && planFor(c, 10, 0).play && !planFor(c, 10, 3).play, "half hours");
    c.mode = M_HOURLY;  CHECK(planFor(c, 10, 0).play && !planFor(c, 10, 1).play && !planFor(c, 10, 2).play && !planFor(c, 10, 3).play, "hourly");
    c.mode = M_STRIKE_ONLY; CHECK(planFor(c, 10, 0).play && planFor(c, 10, 0).strikeOnly && !planFor(c, 10, 2).play, "strike only");
    c.mode = M_SILENT;  for (int q = 0; q < 4; ++q) CHECK(!planFor(c, 10, q).play, "silent q%d", q);
    // Quiet hours, including the window that wraps midnight
    c = Config(); c.quietOn = true; c.quietStart = 22; c.quietEnd = 7;
    CHECK(inQuietHours(c, 22) && inQuietHours(c, 23) && inQuietHours(c, 0) && inQuietHours(c, 6) && !inQuietHours(c, 7) && !inQuietHours(c, 12) && !inQuietHours(c, 21), "wrapping window");
    CHECK(!planFor(c, 23, 0).play && planFor(c, 7, 0).play && planFor(c, 21, 3).play, "quiet hours silence the strikes too");
    c.quietStart = 13; c.quietEnd = 15;
    CHECK(inQuietHours(c, 13) && inQuietHours(c, 14) && !inQuietHours(c, 15) && !inQuietHours(c, 12), "same-day window");
    c.quietOn = false; CHECK(!inQuietHours(c, 14), "off");
    c.quietOn = true; c.quietStart = c.quietEnd = 5; CHECK(!inQuietHours(c, 5), "empty window is no window");

    // Seasons
    CHECK(christmasSeason(12, 1) && christmasSeason(12, 25) && christmasSeason(12, 26) && !christmasSeason(12, 27) && !christmasSeason(11, 30) && !christmasSeason(7, 4), "season");

    // Melody picking
    const int n = chime_synth::count();
    int rot = 0; Config pl; pl.playlist = P_ROTATE;
    std::set<int> seen; int prev = -1; bool anyCarol = false;
    for (int i = 0; i < n * 2; ++i) {
        const int s = pickMelody(pl, 0, 7, 4, rot, 0); seen.insert(s);
        CHECK(s != prev || n <= 1, "rotation moves on"); prev = s;
        if (chime_synth::styleCategory(s) == chime_synth::CAT_CHRISTMAS) anyCarol = true;
    }
    CHECK(!anyCarol, "no carols in July");
    printf("rotation visited %zu of %d melodies in 2 laps\n", seen.size(), n);
    pl.playlist = P_RANDOM; seen.clear();
    for (uint32_t r = 0; r < 4000; ++r) { const int s = pickMelody(pl, 0, 7, 4, rot, r * 2654435761u); seen.insert(s); if (chime_synth::styleCategory(s) == chime_synth::CAT_CHRISTMAS) anyCarol = true; }
    CHECK(!anyCarol, "random keeps carols out of July");
    CHECK(seen.size() > 1, "random varies");
    bool dec = false; seen.clear();
    pl.playlist = P_SEASONAL; rot = 0;
    for (int i = 0; i < 40; ++i) { const int s = pickMelody(pl, 0, 12, 10, rot, 0); seen.insert(s); if (chime_synth::styleCategory(s) != chime_synth::CAT_CHRISTMAS) dec = true; }
    printf("seasonal in December: %zu distinct\n", seen.size());
    CHECK(pickMelody(pl, 3, 7, 4, rot, 0) == 3, "seasonal out of season follows the selection");
    pl.playlist = P_SINGLE; CHECK(pickMelody(pl, 2, 12, 10, rot, 5) == 2, "single follows the selection");
    printf(fails ? "\n%d FAILED\n" : "\nALL PASSED\n", fails);
    return fails ? 1 : 0;
}
