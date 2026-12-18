#pragma once
// How the Radio and Location screens dress themselves. Orb Studio has no editor for either,
// so they borrow from the Headlines screen's styling, the nearest text screen a theme does
// design: its background colour and plate, its four text colours (title/text/source/stale),
// its typefaces and its glass overlay. A theme that styled nothing there leaves the screens
// exactly as they always were (themed == false).
#include <lvgl.h>

namespace app_look {

struct Look {
    bool themed;
    lv_color_t bg, head, main, soft, dim, accent;
    const lv_font_t *fBig, *fMid, *fSmall;   // theme faces if shipped, else the compiled sizes passed in
    bool fontsThemed;
};

// Fallbacks are the screen's own original look, used whole when the theme styled nothing.
Look get(const lv_font_t *bigDef, const lv_font_t *midDef, const lv_font_t *smallDef,
         lv_color_t bgDef, lv_color_t headDef, lv_color_t mainDef, lv_color_t softDef, lv_color_t dimDef, lv_color_t accentDef);

// Put the theme's plate behind everything on `scr` and its glass over it (no-ops without art).
void attach_art(lv_obj_t *scr, lv_obj_t **plate, lv_obj_t **glass);
void release_art();

}  // namespace app_look
