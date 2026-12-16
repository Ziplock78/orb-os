// The pixel orbit's schedule. The why, the walk and the geometry are in burnin_orbit.h.
#include "burnin_orbit.h"

#include <lvgl.h>

namespace burnin {
namespace {

ApplyFn     s_apply = nullptr;
lv_timer_t *s_timer = nullptr;
bool        s_on    = true;
int         s_idx   = 0;

void apply_current() {
    if (!s_apply) return;   // setEnabled() can run before begin(): settings load first
    const Offset o = current();
    s_apply(o.x, o.y);
}

void on_timer(lv_timer_t *) { step(); }

}  // namespace

void begin(ApplyFn apply, uint32_t stepMs) {
    s_apply = apply;
    if (!s_timer) s_timer = lv_timer_create(on_timer, stepMs, nullptr);
    else          lv_timer_set_period(s_timer, stepMs);
    apply_current();
}

void setEnabled(bool on) {
    if (on == s_on) return;
    s_on = on;
    s_idx = 0;   // off -> centre; back on -> start the lap from the centre
    apply_current();
}

bool enabled() { return s_on; }

void step() {
    if (!s_on) return;
    s_idx = (s_idx + 1) % kSteps;
    apply_current();
}

Offset current() { return s_on ? offsetAt(s_idx) : Offset{0, 0}; }
int    position() { return s_idx; }

}  // namespace burnin
