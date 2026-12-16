#pragma once
// Burn-in protection: the pixel orbit.
//
// WHY. The Orb is an AMOLED that shows the same theme for hours, and every theme has parts
// that never move: background, glass, dial rings, tick marks, labels, the plate. OLED pixels
// age with how long and how brightly they are lit, so those parts wear faster than their
// neighbours and in time their outline stays on the glass. Dimming (main.cpp's idle dim and
// face-down sleep) only slows that down. Moving the whole image a few pixels every few
// minutes spreads every edge's wear over a few pixels instead of one line, and on a round
// 466 px dial a move of 2-4 px cannot be seen.
//
// HOW. Every so often the whole picture moves to the next position of a fixed walk round a
// 5x5 grid of offsets, each 2 px apart, within +-4 px of centre. Every position is visited
// once per lap, so the wear spreads evenly, and every step is ONE 2 px move (sideways, up/down
// or diagonal), never a jump across the grid that the eye could catch.
//
// WHERE. The offset is applied where pixels reach the panel (display.cpp's write path, and
// the simulator's presentation), never by the screens. So every screen, overlay and theme is
// covered, including ones that do not exist yet, and none of them can forget to take part.
//
// WHY EVEN NUMBERS. The CO5300 needs every write window to start on an even pixel and end on
// an odd one, in both axes (display.cpp's rounder_cb), or partial updates tear and ghost. An
// even offset keeps an aligned window aligned. An odd one would undo the rounder on every
// write. place() below asserts nothing about this; the table is what guarantees it, and
// tests/burnin_orbit_test.cpp checks the table.
//
// This header is pure (no LVGL, no Arduino) so the host test can compile it on its own. The
// scheduling half, which needs an LVGL timer, is in burnin_orbit.cpp.
#include <stdint.h>

namespace burnin {

struct Offset { int8_t x, y; };

// The walk. Starts at the centre, spirals out to the outer ring, goes once round it, comes
// back through the inner ring, and the last entry is one diagonal step from the first, so
// the lap closes without a jump.
constexpr Offset kWalk[] = {
    { 0,  0}, {-2,  0}, {-4,  0}, {-4,  2}, {-4,  4}, {-2,  4}, { 0,  4}, { 2,  4}, { 4,  4},
    { 4,  2}, { 4,  0}, { 4, -2}, { 4, -4}, { 2, -4}, { 0, -4}, {-2, -4}, {-4, -4}, {-4, -2},
    {-2, -2}, { 0, -2}, { 2, -2}, { 2,  0}, { 2,  2}, { 0,  2}, {-2,  2},
};
constexpr int kSteps = (int)(sizeof(kWalk) / sizeof(kWalk[0]));   // 25
constexpr int kMaxPx = 4;                                          // furthest any entry goes

inline Offset offsetAt(int i) {
    i %= kSteps;
    if (i < 0) i += kSteps;
    return kWalk[i];
}

// Where a logical rectangle lands on the panel once the picture is moved by (ox, oy), cut to
// the panel. skipX/skipY say how many of the rectangle's leading columns/rows fell off the
// left/top edge, so the caller starts reading its pixels that far in. Returns false when
// nothing of it is left on the panel.
struct Window { int x, y, w, h, skipX, skipY; };

inline bool place(int x, int y, int w, int h, int ox, int oy, int panelW, int panelH,
                  Window &out) {
    int x1 = x + ox, y1 = y + oy;
    int x2 = x1 + w - 1, y2 = y1 + h - 1;
    const int skipX = x1 < 0 ? -x1 : 0;
    const int skipY = y1 < 0 ? -y1 : 0;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 > panelW - 1) x2 = panelW - 1;
    if (y2 > panelH - 1) y2 = panelH - 1;
    if (w <= 0 || h <= 0 || x2 < x1 || y2 < y1) return false;
    out = { x1, y1, x2 - x1 + 1, y2 - y1 + 1, skipX, skipY };
    return true;
}

// ---- the schedule (burnin_orbit.cpp) -----------------------------------------------------

// Moves the picture. display::setOrbit on the Orb, the simulator's own on the desktop.
using ApplyFn = void (*)(int ox, int oy);

// Start the walk: one step every stepMs, on an LVGL timer, so it runs on the render loop and
// never races a flush. Applies the current position at once.
void begin(ApplyFn apply, uint32_t stepMs);

// On by default. Turning it off puts the picture back in the centre straight away.
void setEnabled(bool on);
bool enabled();

// Move to the next position now. The timer's job; also /orbit?step=1, so a test does not
// wait minutes for each step. Does nothing while the orbit is off.
void step();

Offset current();   // (0,0) while off
int    position();  // index into kWalk, 0..kSteps-1

}  // namespace burnin
