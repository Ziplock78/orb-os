#pragma once
#include <lvgl.h>
// "Location" app for the shell: where the Orb is, in the manner of a handheld GPS. Latitude and
// longitude, the place name, and what the position came from (a live GNSS fix on the -G board,
// otherwise the saved home location). A push switches decimal degrees / degrees-minutes-seconds.
namespace locationview {
    void      init();
    lv_obj_t* screen();
    void      onEnter();
    void      onExit();
    void      onPress();
}
