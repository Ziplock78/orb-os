#pragma once
// A street map for the Location screen's background, pulled from OpenStreetMap on entry rather
// than stored: up to nine 256 px tiles over HTTPS, stitched into one 466x466 RGB565 canvas in
// PSRAM, and recoloured on the way in so it takes the worn theme's colours (land fades to the
// background, streets and water show in the tone colour). Gone again when the screen is left.
// Runs on its own short-lived task so the dial never waits on the network.
#include <lvgl.h>
#include <stdint.h>

namespace locmap {

enum State { IDLE, RUNNING, READY, FAILED };

constexpr int PIN_X = 233, PIN_Y = 205;   // where the position falls on the canvas

// Start fetching a map centred on lat/lon. bg is the land colour, tone the colour of streets.
// No-op if one is already running or ready.
void request(double lat, double lon, uint32_t bg, uint32_t tone);
// Same canvas, same buffer, but zoomed out to sit under the Weather radar: centred on lat/lon
// at 233,233, scaled so radiusKm spans 178 px (the radar's own radius), tones softened so the
// rain stays the loudest thing. Only the middle 360x360 is filled; blit it from RADAR_X0.
constexpr int RADAR_X0 = 53;
void requestRadar(double lat, double lon, uint32_t bg, uint32_t tone, double radiusKm);
bool isRadar();
State state();
const lv_img_dsc_t *image();   // valid only while state() == READY
void release();                // free it (or have the running task free it when it ends)

}  // namespace locmap
