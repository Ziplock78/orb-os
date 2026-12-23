#include "app_look.h"
#include "theme_style.h"
#include "theme_font.h"
#include "intel_sprite.h"

namespace app_look {

Look get(const lv_font_t *bigDef, const lv_font_t *midDef, const lv_font_t *smallDef,
         lv_color_t bgDef, lv_color_t headC, lv_color_t mainC, lv_color_t softC, lv_color_t dimC, lv_color_t accentC) {
    const theme_style::Intel &c = theme_style::intel();
    const theme_style::Intel d;
    const bool colours = c.bg != d.bg || c.titleColor != d.titleColor || c.textColor != d.textColor ||
                         c.sourceColor != d.sourceColor || c.staleColor != d.staleColor;
    const bool fonts = theme_font::intel_has_font(1) || theme_font::intel_has_font(2);
    Look l{};
    l.themed = colours || fonts || intelview::plate() != nullptr;
    l.fontsThemed = fonts;
    if (!l.themed) {
        l.bg = bgDef; l.head = headC; l.main = mainC; l.soft = softC; l.dim = dimC; l.accent = accentC;
        l.fBig = bigDef; l.fMid = midDef; l.fSmall = smallDef;
        return l;
    }
    l.bg = lv_color_hex(c.bg);
    l.head = lv_color_hex(c.titleColor);
    l.main = lv_color_hex(c.textColor);
    l.soft = lv_color_hex(c.sourceColor);
    l.dim = lv_color_mix(l.soft, l.bg, 110);        // the quiet end: ticks, hints, empty meter bars
    l.accent = lv_color_hex(c.staleColor);
    // A theme face is baked at one size, so it replaces the compiled one outright. The title
    // face is subsetted to the title's own words, so it is never used for station or place names.
    l.fBig   = theme_font::intel_has_font(1) ? theme_font::intel_text()   : bigDef;
    l.fMid   = theme_font::intel_has_font(2) ? theme_font::intel_source() : midDef;
    l.fSmall = l.fMid == midDef ? smallDef : l.fMid;
    return l;
}

void attach_art(lv_obj_t *scr, lv_obj_t **plate, lv_obj_t **glass) {
    if (const lv_img_dsc_t *p = intelview::plate()) {
        if (!*plate) { *plate = lv_img_create(scr); lv_obj_clear_flag(*plate, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE); }
        lv_img_set_src(*plate, p); lv_obj_center(*plate); lv_obj_move_background(*plate);
        lv_obj_clear_flag(*plate, LV_OBJ_FLAG_HIDDEN);
    } else if (*plate) lv_obj_add_flag(*plate, LV_OBJ_FLAG_HIDDEN);
    if (const lv_img_dsc_t *o = intelview::overlay()) {
        if (!*glass) { *glass = lv_img_create(scr); lv_obj_clear_flag(*glass, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE); }
        lv_img_set_src(*glass, o); lv_obj_center(*glass); lv_obj_move_foreground(*glass);
        lv_obj_clear_flag(*glass, LV_OBJ_FLAG_HIDDEN);
    } else if (*glass) lv_obj_add_flag(*glass, LV_OBJ_FLAG_HIDDEN);
}

void release_art() { intelview::sprite_release(); }

}  // namespace app_look
