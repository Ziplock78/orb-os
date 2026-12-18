#pragma once
#include <lvgl.h>
// "Radio" app for the shell: an internet-radio tuner. A turn moves the dial through the
// stations (it tunes once the dial rests), a push starts or stops playback. The stream stops
// when the app is left, because the memory it needs is the memory TLS needs everywhere else.
namespace radioview {
    void      init();
    lv_obj_t* screen();
    void      onEnter();
    void      onExit();
    void      onPress();
    void      onTurn(int delta);
}
