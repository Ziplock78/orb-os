// Host test for the pixel orbit's walk and its panel geometry (src/burnin_orbit.h).
//
//   c++ -std=c++17 -Wall -Wextra -I src tests/burnin_orbit_test.cpp -o /tmp/burnin_orbit_test \
//     && /tmp/burnin_orbit_test
//
// What it guards, because each one would only show up on the glass:
//   - every offset is even, or the CO5300's 2 px window alignment breaks and updates tear;
//   - every step is one 2 px move, or the picture visibly jumps;
//   - the walk visits the whole 5x5 grid once per lap, or the wear does not spread evenly;
//   - place() keeps an aligned window aligned at every offset, and cuts it to the panel.
#include "burnin_orbit.h"

#include <stdio.h>
#include <stdlib.h>

static int s_fail = 0;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            ++s_fail;                                                          \
            printf("FAIL %s:%d  %s  ", __FILE__, __LINE__, #cond);             \
            printf(__VA_ARGS__);                                               \
            printf("\n");                                                      \
        }                                                                      \
    } while (0)

static int iabs(int v) { return v < 0 ? -v : v; }

static void test_walk() {
    using namespace burnin;
    CHECK(kSteps == 25, "kSteps=%d", kSteps);
    CHECK(kWalk[0].x == 0 && kWalk[0].y == 0, "the walk must start at the centre");

    bool seen[5][5] = {};
    for (int i = 0; i < kSteps; ++i) {
        const Offset o = kWalk[i];
        CHECK(o.x % 2 == 0 && o.y % 2 == 0, "entry %d (%d,%d) is odd", i, o.x, o.y);
        CHECK(iabs(o.x) <= kMaxPx && iabs(o.y) <= kMaxPx, "entry %d (%d,%d) out of range", i, o.x, o.y);
        const int gx = (o.x + 4) / 2, gy = (o.y + 4) / 2;
        CHECK(!seen[gx][gy], "entry %d (%d,%d) visited twice", i, o.x, o.y);
        seen[gx][gy] = true;

        // One 2 px move to the next entry, the last one wrapping to the first.
        const Offset n = kWalk[(i + 1) % kSteps];
        const int dx = iabs(n.x - o.x), dy = iabs(n.y - o.y);
        CHECK((dx == 0 || dx == 2) && (dy == 0 || dy == 2) && (dx + dy) > 0,
              "step %d -> %d is (%d,%d) -> (%d,%d)", i, (i + 1) % kSteps, o.x, o.y, n.x, n.y);
    }
    for (int gx = 0; gx < 5; ++gx)
        for (int gy = 0; gy < 5; ++gy)
            CHECK(seen[gx][gy], "grid point (%d,%d) never visited", gx * 2 - 4, gy * 2 - 4);

    CHECK(offsetAt(kSteps).x == kWalk[0].x && offsetAt(kSteps).y == kWalk[0].y, "offsetAt wraps");
    CHECK(offsetAt(-1).x == kWalk[kSteps - 1].x && offsetAt(-1).y == kWalk[kSteps - 1].y,
          "offsetAt(-1) wraps backwards");
}

static void test_place() {
    using namespace burnin;
    const int W = 466, H = 466;
    Window win;

    // No orbit: an in-bounds rectangle comes back unchanged.
    CHECK(place(10, 20, 30, 40, 0, 0, W, H, win), "in bounds");
    CHECK(win.x == 10 && win.y == 20 && win.w == 30 && win.h == 40 && win.skipX == 0 && win.skipY == 0,
          "got %d,%d %dx%d skip %d,%d", win.x, win.y, win.w, win.h, win.skipX, win.skipY);

    // Full screen moved right/down by 4: the last 4 columns/rows fall off, none skipped.
    CHECK(place(0, 0, W, H, 4, 4, W, H, win), "shift +4");
    CHECK(win.x == 4 && win.y == 4 && win.w == W - 4 && win.h == H - 4 && win.skipX == 0 && win.skipY == 0,
          "got %d,%d %dx%d skip %d,%d", win.x, win.y, win.w, win.h, win.skipX, win.skipY);

    // Full screen moved left/up by 4: starts at 0, the first 4 columns/rows are skipped.
    CHECK(place(0, 0, W, H, -4, -4, W, H, win), "shift -4");
    CHECK(win.x == 0 && win.y == 0 && win.w == W - 4 && win.h == H - 4 && win.skipX == 4 && win.skipY == 4,
          "got %d,%d %dx%d skip %d,%d", win.x, win.y, win.w, win.h, win.skipX, win.skipY);

    // Entirely off the panel.
    CHECK(!place(0, 0, 2, 2, -4, 0, W, H, win), "off the left edge");
    CHECK(!place(W - 2, 0, 2, 2, 4, 0, W, H, win), "off the right edge");
    CHECK(!place(0, 0, 0, 10, 0, 0, W, H, win), "empty rectangle");

    // Alignment, exhaustively over the edges that matter: every aligned rectangle (even start,
    // odd end, which is what rounder_cb hands LVGL) at every offset in the walk must still be
    // aligned after the move and the cut, and must stay inside the panel.
    int checked = 0;
    for (int s = 0; s < kSteps; ++s) {
        const Offset o = kWalk[s];
        const int xs[] = {0, 2, 230, W - 10, W - 4, W - 2};
        const int ws[] = {2, 4, 10, 40, W};
        for (int x : xs) for (int y : xs) for (int w : ws) for (int h : ws) {
            if (x + w > W || y + h > H) continue;
            if (!place(x, y, w, h, o.x, o.y, W, H, win)) continue;
            ++checked;
            CHECK(win.x % 2 == 0 && win.y % 2 == 0, "odd start %d,%d at (%d,%d)", win.x, win.y, o.x, o.y);
            CHECK((win.x + win.w - 1) % 2 == 1 && (win.y + win.h - 1) % 2 == 1,
                  "even end at (%d,%d): %d,%d %dx%d", o.x, o.y, win.x, win.y, win.w, win.h);
            CHECK(win.x >= 0 && win.y >= 0 && win.x + win.w <= W && win.y + win.h <= H,
                  "outside the panel: %d,%d %dx%d", win.x, win.y, win.w, win.h);
            // What is read from the source must be exactly what lands on the panel.
            CHECK(win.x - o.x == x + win.skipX && win.y - o.y == y + win.skipY,
                  "skip does not match the move: x=%d ox=%d win.x=%d skip=%d", x, o.x, win.x, win.skipX);
        }
    }
    CHECK(checked > 1000, "only %d placements checked", checked);
}

int main() {
    test_walk();
    test_place();
    if (s_fail) { printf("%d check(s) failed\n", s_fail); return 1; }
    printf("burnin_orbit: all checks passed\n");
    return 0;
}
