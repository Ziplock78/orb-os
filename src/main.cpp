// The Orb OS — entry point / glue. SKELETON: TODOs mark what to implement.
// Order of work is in CLAUDE.md (milestones). Bring up the Waveshare demo first.
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <vector>
#include <map>
#include "config.h"
#include "aircraft.h"
#include "geo.h"
#include "adsb_client.h"
#include "tls_memory.h"
#include "route.h"
#include "route_client.h"
#include "photo.h"
#include "photo_client.h"
#include "weather.h"
#include "weather_client.h"
#include "wx_radar.h"
#include "wx_radar_client.h"
#include "cloud_image.h"
#include "cloud_image_client.h"
#include "radar_view.h"
#include "radar_sprite.h"   // radar_sprite_release() — Flight Tracker's onExit
#include "custom_radar.h"             // CUSTOM_HAS_RADAR — a Launch Kit push changes the Flight Tracker knob's behavior
#include "ui.h"
#include "app_theme.h"
#include "theme_select.h"  // which Launch Kit theme (of however many are on the SD card) is active
#include "theme_art.h"     // pre-baked RGB565 art in flash: no SD read, no decode, no PSRAM
#include "theme_font.h"    // per-theme fonts, loaded from that same partition
#include "update_ui.h"     // on-screen "updating…" status, so mid-update never looks like broken
#include "orb_link.h"
#include "theme_pull.h"      // USB serial command channel: how a browser (Orb Studio) talks to this device
#include "custom_weld.h"   // CUSTOM_WELD_HASH — lets a push tell whether new firmware is needed
#include "orb_time.h"      // one honest read of the wall clock; NOT Arduino's retrying getLocalTime
#include "theme_style.h"   // per-theme app roster (theme_style::apps())
#include "clock_wind.h"    // the clock's virtual mainspring, THEME_CAPS 37
#include "wind_notice.h"   // ...and the panel that asks for it
#include "theme_audio.h"   // sounds a theme brings with it: wind.pcm, chime.pcm
#include "tick_synth.h"    // the device's own tick sounds
#include "chime_library.h"
#include "chime_schedule.h"
#include "chime_synth.h" // every chime on the device, from flash and from every theme
#include "display.h"                  // M0: CO5300 + LVGL bring-up
#include "lv_psram_alloc.h"           // [lvmem]: what the LVGL allocator holds, and where
#include "imu_qmi8658.h"             // face-down sleep
#include "battery.h"                 // AXP2101 battery gauge
#include "rtc_pcf85063.h"            // PCF85063 RTC (offline clock + date)
#include "audio.h"                   // ES8311 alert pings
#include "knob.h"                    // rotary encoder on the 8-pin header
#include "app_shell.h"               // "channel changer": knob flips between apps
#include "input_router.h"            // shared knob->app_shell routing (device + sim)
#include "diag_log.h"                // RTC-memory event ring buffer, survives a reboot
#include "sdcard.h"                  // microSD (TF) slot, SPI mode
#include "roads_sd.h"                // worldwide roads read off the SD card
#include "clock_view.h"              // clock app (app two)
#include "weather_view.h"           // animated weather-radar app (knob channel)
#include "settings_view.h"          // settings app (menu; captures the knob)
#include "custom_boot_target.h"       // CUSTOM_BOOT_TARGET — set by whichever Launch Kit push (clock/splash/radar) ran last
#include "custom_apps.h"              // CUSTOM_APP_* — which apps a theme flash includes in the menu
#include "spycam_view.h"             // Spy Cam: looping "security camera" flip-book
#include "intel_view.h"
#include "ticker_view.h"
#include "ticker.h"              // world headlines, read through the gateway
#include <set>                       // audio: track which contacts are in range
#include <string>
#include <WiFiManager.h>             // captive portal
#if __has_include("secrets.h")
#include "secrets.h"                 // optional, gitignored: DEV_WIFI_SSID / DEV_WIFI_PASS
#endif
#include <Preferences.h>            // NVS (persist theme/settings)
#include <time.h>                   // NTP/RTC clock + date
#include <WebServer.h>              // configuration web page
#include <ESPmDNS.h>                // http://theorb.local
// Wireless firmware update (ArduinoOTA + the browser upload page). Needs a second app
// partition to write the incoming image into, and partitions_16MB_themeart.csv gives
// that 6.25 MB to pre-baked theme art instead. Flip this and the partition table
// together, never one alone: with no OTA partition present the code below would compile
// and run but fail at the first write, which is worse than not offering it.
#define ORB_OTA_ENABLED 0
#if ORB_OTA_ENABLED
#include <ArduinoOTA.h>             // OTA firmware update over WiFi (PlatformIO/espota)
#include <Update.h>                 // browser OTA: self-flash an uploaded .bin
#endif
#include <esp_system.h>             // esp_reset_reason() for /health
#include <SD.h>                     // /sdput: write theme files straight to the microSD
#include <esp_heap_caps.h>          // largest-free-block metric (heap health)
#include <esp_wifi.h>               // WiFi driver control (reset must survive the reboot)
#include <nvs.h>                    // erase the driver's "nvs.net80211" namespace (WiFi reset)

// ---- shared state ----
static std::vector<Aircraft> g_aircraft;      // latest snapshot: g_acTable, flattened, every poll
static std::map<std::string, Aircraft> g_acTable;   // hex -> last known fix. Upserted, never wholesale
                                                     // replaced, so one missed poll dims a contact
                                                     // instead of deleting it. See applyPolledAircraft().
static SemaphoreHandle_t     g_ac_mutex;      // guards g_aircraft
// Handles captured at creation, purely so /taskmem can ask each task how much of its own
// stack it has ever come within of using (uxTaskGetStackHighWaterMark). Phase 0 of the
// 2026-08-22 memory investigation: before trimming anything, find out who is actually
// holding the internal RAM that ADS-B polling needs.
static TaskHandle_t          g_adsbTaskHandle = nullptr;
static TaskHandle_t          g_audioTaskHandle = nullptr;
static volatile bool         g_acDirty = false; // set when a new snapshot is ready
static AdsbClient            g_adsb;
static RadarSettings         g_settings;
static WiFiManager           g_wm;
static int                   g_brightnessDay = BRIGHTNESS_DEFAULT;   // user brightness (web/NVS)
static int                   g_volume = 60;                          // alert volume 0..100 (web/NVS)
// The clock's tick and the hourly chime, each 0..100 against g_volume, 0 being off.
// Deliberately low: a theme that arrives ticking at full volume is one somebody switches off
// rather than turns down. The tick is quieter than the chime because it is in the room all
// day where a chime is an event once an hour. Zion, 2026-10-05.
static int                   g_tickVol = 20;
static int                   g_chimeVol = 30;
static bool                  g_muted  = false;                       // mute alert pings
static int                   g_chimeIdx = 0;                         // selected chime (Settings/NVS)
static bool                  g_soundRadar = false;                   // on-device: radar pings on/off
static bool                  g_soundChime = false;                   // on-device: top-of-hour clock chime
static bool                  g_chimeQuarters = true;
// The chime schedule: when it rings (mode), which melody (playlist), when it stays quiet. The hour
// strike has its own level. Defaults are Westminster on tubular bells, quarters and strikes.
static chime_schedule::Config g_chimeCfg;
static int                   g_strikeVol = 30;
static int                   g_chimeRot  = 0;                        // rotation cursor, a style number                 // quarter-hour chimes too (synthesised tunes only)
static int                   g_alertMode = 2;                        // 0=off 1=emergencies 2=new+emergencies (web/NVS)
static float                 g_proximityKm = 0.0f;                   // proximity alert radius, km (0=off) (web/NVS)
static uint32_t              g_idleDimMs = IDLE_DIM_MS;              // dim after this idle time (0 = never)
static bool                  g_showSweep = true;                     // rotating sweep line on/off (web/NVS)
static int                   g_units = 0;                            // 0=Aviation 1=Metric 2=Imperial (web/NVS)
static int                   g_wxUnits = 0;                          // Weather app only: 0=Auto 1=Metric 2=Imperial (Settings/NVS)
// The weather app's two requests to the network task, which owns the frame buffers.
//
// The UI never allocates or frees them. It says "I have been opened" and "I have been
// closed", and the task acts on that between fetches, when it knows it is not writing into
// them. Freeing from the UI thread hung the device inside a minute: a decode already in
// flight kept writing into memory that had just been handed back.
static volatile bool         g_wxOpened   = false;
static volatile bool         g_wxClosed   = false;
static int                   g_wxZoomTier = 0;                       // Weather map range: 0=50mi 1=100mi (Settings/NVS)
static volatile bool         g_wxZoomChanged = false;                // set on cycle so adsb_task refetches immediately
static bool                  g_showAirports = true;                  // airport markers on/off (web/NVS)
static bool                  g_hideGround   = false;                 // skip on-ground aircraft in the feed (web/NVS)
static int                   g_minAltFt     = 0;                     // only show aircraft above this altitude, ft (0 = off) (web/NVS)
static int                   g_deadZonePx   = 0;                     // ignore aircraft inside this many px of scope center (0 = off) (pushed design)
static bool                  g_milOnly      = false;                 // only show military-flagged aircraft (web/NVS)
// Has a real location ever been established on this device? (NVS "locSet")
//
// Read by core 0 to decide whether polling the aircraft feed is worth doing at all, and by
// the status tick to tell the Flight Tracker whether it can honestly draw a sky. False on a
// fresh or factory-reset device until either the network lookup succeeds or the owner picks
// somewhere in Settings. Without it there was no difference between a device that had never
// located itself and one legitimately sitting on the compiled default, so a failed lookup
// showed the default's sky with the same confidence as a real fix.
static volatile bool         g_locationSet  = false;
// Has this boot already asked the network where it is? One attempt per boot: a network that
// refuses the lookup will keep refusing it, and the owner can always pick a place in
// Settings. File scope rather than a static inside loop() so host_location_reset() below can
// set it — without that, clearing locSet over the debug channel would fire the retry on the
// very next tick and the state under test would last about a second.
static bool                  g_locateTried  = false;
static int                   g_rotation = 0;                         // clockwise display rotation, 0..359° (web/NVS)
static int                   g_trailLen = 2;                         // aircraft trails 0=off 1=short 2=med 3=long (web/NVS)
static int                   g_maxAc = 12;                           // max aircraft drawn on the scope (web/NVS)
static bool                  g_bigText = false;                      // accessibility: large fonts (web/NVS, applied at boot)
static volatile bool         g_onBattery = false;                    // discharging (set on core 1, read on core 0)
static bool                  g_rtcSynced = false;                    // RTC written from NTP this session?
static std::vector<Aircraft> g_snap;                                 // last snapshot (instant re-render on zoom)
static volatile bool         g_requery = false;                      // range changed -> adsb_task re-begins
// Diagnostic override for the ADS-B poll interval (0 = use the compiled default). Exists
// because the poll is the biggest periodic work on the device and the prime suspect for a
// periodic frame hitch: proving that by changing one number live beats one flash per guess.
static volatile uint32_t     g_pollOverrideMs = 0;
// Set from the web /rdbg AND from the cable (orb_link "poll"). The cable matters: the whole
// point of this investigation is a device whose memory is too low to serve its own web page,
// which is precisely when the WiFi route to these controls stops existing.
void host_set_poll_override(uint32_t ms) { g_pollOverrideMs = ms; }
uint32_t host_get_poll_override() { return g_pollOverrideMs; }
static float                 g_requeryKm = 0.0f;
static volatile bool         g_feedOk = true;                        // ADS-B feed healthy? (HUD warning)
// Flight Tracker is the only consumer of ADS-B data, but adsb_task used to poll it
// every 2s regardless of which app was on screen. Each poll opens a fresh TLS
// session (WiFiClientSecure), and mbedTLS's handshake buffers come from internal
// RAM, not PSRAM — dozens of alloc/free cycles a minute fragment that heap even
// while the user is sitting on Clock or the menu. Set true only while Flight
// Tracker is the entered app (radar_show_home_custom / radar_exit_release_style).
static volatile bool         g_radarViewActive = false;
static volatile uint32_t     g_lastFeedOkMs = 0;                     // millis() of the last good poll (HUD staleness)

static volatile uint32_t     g_rebootAtMs = 0;
// Files written by the browser install page this session. Was a static local inside the
// upload handler; /installed needs to read it to report the count and reset it for the
// next install, so it lives out here now.
static int g_sdUpCount = 0;
// /theme?slug=... — applied from loop() rather than the request handler, because
// theme_select::set() reboots and would cut the HTTP reply off mid-flight.
static String                g_pendingSlug;
static volatile uint32_t     g_applySlugAtMs = 0;                       // !=0: reboot when millis() reaches it (clean start after WiFi config)
static String                g_tz = TZ_STR;                          // POSIX timezone (web-configurable, NVS); applied via configTzTime
// The name of wherever the Orb is, as the person who set it would say it ("Leeds, Utah").
// Beside g_tz because it is loaded in the same block and for the same reason: both are what
// a position MEANS rather than the position itself. Empty until something names it, which is
// the honest state for a device handed bare coordinates. THEME_CAPS 54.
static String                g_locName;
static volatile bool         g_weatherDirty = false;
static volatile bool         g_wxRadarDirty = false;
static volatile bool         g_wxAnimDirty = false;      // new Weather app: frame set ready
static volatile bool         g_cloudImageDirty = false;
static volatile bool         g_intelDirty = false;      // headlines: a fresh set is in the store
static volatile bool         g_tickerDirty = false;     // quotes: a fresh set is in the store

// Web-selectable time zones (label + POSIX TZ). The <option> value is the index; the save
// handler maps it back to the POSIX string stored in NVS and used by configTzTime at boot.
// (Index avoids putting POSIX strings with '<>' / ',' into HTML attributes.)
// offMin = standard (winter) UTC offset in minutes; dst = 1 if the zone observes DST.
// The web page uses these to auto-pick the visitor's zone from their browser clock.
static const struct { const char *label; const char *tz; int offMin; int dst; } TZOPTS[] = {
    {"UTC",                      "UTC0",                              0, 0},
    {"London / Lisbon",          "GMT0BST,M3.5.0/1,M10.5.0",          0, 1},
    {"Madrid / Paris / Berlin",  "CET-1CEST,M3.5.0,M10.5.0/3",       60, 1},
    {"Athens / Helsinki",        "EET-2EEST,M3.5.0/3,M10.5.0/4",     120, 1},
    {"New York (US Eastern)",    "EST5EDT,M3.2.0,M11.1.0",          -300, 1},
    {"Chicago (US Central)",     "CST6CDT,M3.2.0,M11.1.0",          -360, 1},
    {"Denver (US Mountain)",     "MST7MDT,M3.2.0,M11.1.0",          -420, 1},
    {"Phoenix (Arizona)",        "MST7",                            -420, 0},
    {"Los Angeles (US Pacific)", "PST8PDT,M3.2.0,M11.1.0",          -480, 1},
    {"Anchorage (Alaska)",       "AKST9AKDT,M3.2.0,M11.1.0",        -540, 1},
    {"Honolulu (Hawaii)",        "HST10",                           -600, 0},
    {"Argentina / Brazil (E)",   "<-03>3",                          -180, 0},
    {"India (IST)",              "<+0530>-5:30",                     330, 0},
    {"China / Singapore",        "<+08>-8",                          480, 0},
    {"Japan / Korea",            "JST-9",                            540, 0},
    {"Sydney (AU Eastern)",      "AEST-10AEDT,M10.1.0,M4.1.0/3",     600, 1},
    {"Auckland (NZ)",            "NZST-12NZDT,M9.5.0,M4.1.0/3",      720, 1},
};
static const int TZOPTS_N = sizeof(TZOPTS) / sizeof(TZOPTS[0]);

// Upsert this poll's contacts into the persistent table, drop what has aged past
// AC_HARD_EXPIRE_MS, then hand the render side a flat snapshot of everything left.
//
// This is the whole fix for a contact vanishing the instant one poll misses it (routine
// ADS-B reception gaps, not a fault): the table only ever adds and refreshes entries here,
// it never wipes one because THIS poll happened not to mention it. An entry that goes
// unmentioned simply keeps its last known fix and its lastUpdateMs stops advancing, which
// is what lets radar_view.cpp read its age and dim it. Called under g_ac_mutex.
static void applyPolledAircraft(std::vector<Aircraft> &fresh, uint32_t nowMs) {
    for (Aircraft &ac : fresh) {
        ac.lastUpdateMs = nowMs;              // one clock for "when main.cpp last heard this",
        g_acTable[std::string(ac.hex.c_str())] = ac;   // independent of anything adsb_client stamped
    }
    for (auto it = g_acTable.begin(); it != g_acTable.end(); ) {
        it = (nowMs - it->second.lastUpdateMs > AC_HARD_EXPIRE_MS) ? g_acTable.erase(it) : std::next(it);
    }
    g_aircraft.clear();
    g_aircraft.reserve(g_acTable.size());
    for (auto &kv : g_acTable) g_aircraft.push_back(kv.second);
}

// ---- networking task (core 0): fetch + parse, never touches the display ----
static void adsb_task(void*) {
    std::vector<Aircraft> fresh;
    bool wasConnected = false;
    uint32_t lastPoll = 0;
    uint32_t adsbBackoffMs = 0;                // extra delay after feed failures (exponential, 30s cap)
    uint32_t nextWeatherAt = UINT32_MAX;       // armed five seconds after WiFi connects
    uint32_t nextWxRadarAt = UINT32_MAX;
    int      wxFillIdx = WX_RADAR_FRAMES;      // which animation frame to fetch next (== FRAMES: idle)
    uint32_t wxGen = 0;                        // refresh generation, bumped each full loop
    uint32_t lastFeedOk = millis();          // self-heal: time of last good (or no-WiFi) poll
    // Has the feed EVER answered since this boot? The restart below is a recovery, and a
    // recovery needs something to recover to. If no poll has ever succeeded, restarting
    // cannot restore a working state that never existed; it just arrives back in the same
    // place twenty seconds later and tries again, forever. That is exactly what the Flight
    // Tracker was doing on 2026-08-22: rebooting every three minutes against a feed that was
    // refusing the request, which no restart was ever going to change.
    bool feedEverOk = false;
    bool wasRadarActive = false;
    for (;;) {
        const bool conn = (WiFi.status() == WL_CONNECTED);
        // Whether the theme has a Flight Tracker at all. A theme that hides it entirely has
        // no reachable screen and no reason to fetch. Whether anyone is LOOKING at it is a
        // separate question, answered below by g_radarViewActive, and it decides how often
        // the feed is asked: full rate on screen, a slow keep-warm for a while after, then
        // nothing until the tracker is opened again.
        const bool radarActive = theme_style::apps().flight;
        if (radarActive && !wasRadarActive) {
            // First tick after boot (or after a theme switch turns Flight Tracker back
            // on): poll right away and give the stuck-feed watchdog a fresh 180s window
            // rather than one dated from setup().
            lastPoll = 0;
            lastFeedOk = millis();
        }
        wasRadarActive = radarActive;

        // WIFI DOES NOT COME BACK BY ITSELF. WiFiManager's autoConnect runs once, at boot,
        // and nothing here ever tried again: this loop watched `conn` go false and then just
        // carried on asking a network it no longer had. Measured on the device 2026-08-23 —
        // four hours of uptime showing "No WiFi" with the router two metres away and the
        // credentials still saved, and it reconnected instantly the moment it was rebooted.
        //
        // A desk instrument has to survive its router restarting overnight without a person
        // power-cycling it, so: log the drop (previously silent, which is why this hid for so
        // long), then retry on a slow cadence. 20 s is unhurried enough not to thrash the
        // radio and quick enough that a blip costs one missed poll rather than a whole night.
        if (!conn && wasConnected) {
            Serial.println("[wifi] connection LOST");
            diag::log("wifi lost");
        }
        if (!conn) {
            static uint32_t s_wifiRetryAt = 0;
            if (millis() - s_wifiRetryAt > 20000UL) {
                s_wifiRetryAt = millis();
                Serial.println("[wifi] disconnected — reconnecting");
                WiFi.reconnect();
            }
        }
        if (conn && !wasConnected) {
            // disable WiFi modem power-save: on a mains-powered desk gadget it just adds latency
            // and makes RSSI bounce (feed goes stale -> amber bars) even sitting next to the router.
            WiFi.setSleep(false);
            Serial.printf("[adsb] WiFi up, IP %s\n", WiFi.localIP().toString().c_str());
            diag::log("wifi up %s", WiFi.localIP().toString().c_str());
            configTzTime(g_tz.c_str(), "pool.ntp.org", "time.nist.gov");  // local time (web-configurable TZ)
            Serial.println("[web] config: http://" ORB_MDNS_ADDR "/  (or the IP above)");
            nextWeatherAt = millis() + 5000UL; // let the first ADS-B poll complete before weather TLS
            nextWxRadarAt = millis() + 12000UL;
            // mDNS + OTA are started on core 1 (loop) to keep all mDNS use on one core
        }
        wasConnected = conn;
        // A feed outage is reported, not "recovered" by restarting the device. This used to
        // reboot once per power cycle after 180 s of failed polls, on the theory that the
        // internal heap had fragmented under TLS handshakes. The feeds have been plain HTTP
        // since 2026-08-17, so that theory no longer describes anything, and what the reboot
        // actually did was reset an Orb sitting on the CLOCK because a free public feed had
        // a bad three minutes (CanadianAvenger, 2026-09-16: "just had another reset"). A
        // desk clock does not restart itself over somebody else's server. If the link
        // itself is the problem the network task's own WiFi retry above handles it; if the
        // feed is, the scope says so and the backoff keeps asking politely.
        if (!conn || !radarActive) lastFeedOk = millis();
        else if (!feedEverOk) lastFeedOk = millis();
        else if (millis() - lastFeedOk > 180000UL) {
            lastFeedOk = millis();
            radar::setFeedNote("No aircraft feed\nStill trying\nEverything else still works");
            Serial.println("[adsb] no good poll for 180 s with WiFi up; staying up and retrying");
            diag::log("feed stuck 180s; staying up (heap %u)", (unsigned)ESP.getFreeHeap());
        }
        if (g_requery) {                          // display range changed (double-tap zoom)
            g_adsb.begin(g_settings.homeLat, g_settings.homeLon, g_requeryKm);
            g_requery = false;
            lastPoll = 0;                         // poll immediately at the new radius
        }
        if (conn) {
            // The live aircraft feed is the primary job, so poll FIRST every cycle. That keeps
            // it refreshing even while the user taps around — a slow route/photo lookup (below)
            // can block this single network task, so it must never get ahead of the feed.
            const uint32_t nowMs = millis();
            // ONLY WHILE SOMEBODY CAN SEE IT. The feed used to be polled every ten seconds
            // for as long as the theme had a Flight Tracker, clock or no clock, all night:
            // thousands of requests a day to a free public service for data nobody looked
            // at, which CanadianAvenger measured off the serial line and rightly called
            // unfriendly. Now: the tracker on screen polls at the full rate; for ten minutes
            // after it was last on screen (or after boot) it polls once a minute, so a quick
            // return finds a warm scope; after that it stops, and opening the tracker polls
            // at once. The "Loading aircraft" notice covers that first second or two.
            static uint32_t s_lastOnScreenMs = 0;
            static bool     s_wasOnScreen = false;
            const bool onScreen = g_radarViewActive;
            if (onScreen) s_lastOnScreenMs = nowMs;
            if (onScreen && !s_wasOnScreen) lastPoll = 0;      // just opened: ask now
            s_wasOnScreen = onScreen;
            const bool warm = onScreen || (nowMs - s_lastOnScreenMs) < 600000UL;
            const uint32_t baseInterval =
                g_pollOverrideMs ? g_pollOverrideMs
              : !onScreen        ? 60000UL
              : g_onBattery      ? POLL_INTERVAL_BATTERY_MS
                                 : POLL_INTERVAL_MS;
            const uint32_t pollInterval = baseInterval + adsbBackoffMs;
            // g_locationSet: no centre, no query. The coordinates are 0,0 until the network
            // lookup or Settings supplies a real one, and asking a free non-commercial API
            // every few seconds for the traffic over the Gulf of Guinea is a request nobody
            // wanted answered. The scope says "Location not set" meanwhile, so the silence
            // is explained rather than looking like a dead feed.
            if (radarActive && g_locationSet && warm && (lastPoll == 0 || nowMs - lastPoll >= pollInterval)) {  // aircraft feed, while it can be seen
                lastPoll = nowMs;
                static int failCount = 0;
                // poll() tries the fallback provider after a primary failure; keep the HUD
                // healthy through isolated misses and warn only after a sustained outage.
                // NO SYNTHESISED TRAFFIC. A real Orb shows the real sky, always.
                //
                // This used to fabricate eight aircraft whenever the active theme asked for
                // it, and the flag travelled INSIDE THE THEME FILE. That is the part that
                // made it indefensible rather than merely untidy: a theme is shared, so one
                // designer's debugging state became a stranger's device. Fly4Funn reported
                // his Orb full of SIM00x aircraft on 2026-09-27; he had never asked for
                // them, he had installed somebody else's theme. Panerai Punk was carrying
                // the flag in the library at the time.
                //
                // Zion, 2026-09-28: "on the real orb, it should always be real aircraft
                // traffic. There is never, ever a need for fake simulated air traffic."
                //
                // Orb Studio keeps the switch, because the reason for it is real: designing
                // a scope somewhere with no traffic overhead means nothing to design
                // against. But that is a question about a PREVIEW IN A BROWSER, and it is
                // answered there. Nothing about it reaches the card, and this device can no
                // longer invent an aircraft under any circumstances. A theme.json that still
                // carries the old flag is simply ignored, which is why the parse went too.
                if (g_adsb.poll(fresh)) {
                    Serial.printf("[adsb] fetched %u aircraft\n", (unsigned)fresh.size());
                    failCount = 0;
                    adsbBackoffMs = 0;                        // recovered: back to real-time polling
                    feedEverOk = true;                        // a restart now has a known-good state to return to
                    radar::setFeedNote(nullptr);              // back to the plain notice if it is somehow still up
                    g_feedOk = true;
                    const uint32_t receivedMs = millis();
                    lastFeedOk = receivedMs;
                    g_lastFeedOkMs = receivedMs;      // HUD: mark data as fresh

                    // Every poll upserts, empty or not: a poll that came back with nothing this
                    // cycle is not "the sky is empty," it is one sample, and the table already
                    // knows how to age a contact it did not hear about this time. See
                    // applyPolledAircraft() for the part that used to be a separate empty-poll
                    // grace timer — aging per contact made that timer's whole job redundant.
                    if (xSemaphoreTake(g_ac_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
                        applyPolledAircraft(fresh, receivedMs);
                        g_acDirty = true;
                        xSemaphoreGive(g_ac_mutex);
                    }
                } else if (g_adsb.lastWasRefused()) {
                    // The SERVER said no (4xx), which no amount of retrying changes. Two things
                    // follow, and both are the opposite of what the branch below does.
                    //
                    // Back off in minutes, not seconds: this is a rate limit, and the honest
                    // response to being told we ask too often is to ask far less often.
                    //
                    // And hold the watchdog off. lastFeedOk is pushed forward so the 180 s
                    // "feed stuck -> reboot" recovery cannot fire, because rebooting does not
                    // clear a rate limit; it just returns in twenty seconds and asks again,
                    // which is precisely how a temporary limit becomes a lasting one. That
                    // recovery exists for a fragmented heap, and this is not that.
                    if (++failCount >= 5) g_feedOk = false;
                    adsbBackoffMs = (adsbBackoffMs < 60000UL) ? 60000UL
                                  : (adsbBackoffMs < 300000UL) ? adsbBackoffMs * 2
                                                               : 300000UL;
                    lastFeedOk = millis();
                    // Say it on the dial too. The "Loading aircraft and location data" notice
                    // clears only when aircraft arrive, so a feed that never answers left it
                    // claiming to be loading for as long as the device was switched on.
                    radar::setFeedNote("No aircraft feed\nThe service is refusing requests\nTrying again in a few minutes");
                    Serial.printf("[adsb] refused by the feed (HTTP %d) — waiting ~%lus, not rebooting\n",
                                  g_adsb.refusedStatus(), (unsigned long)(adsbBackoffMs / 1000));
                } else {
                    if (++failCount >= 5) g_feedOk = false;   // sustained outage -> HUD warning
                    // A failed poll here is the TLS handshake starving on a fragmented internal
                    // heap (SSL -32512). Hammering both hosts only fragments it further and floods
                    // the log; backing off exponentially (2s -> 30s cap) lets the internal heap
                    // coalesce so a later handshake can allocate, and we snap straight back to
                    // real-time the instant a poll succeeds (see the success branch above).
                    adsbBackoffMs = (adsbBackoffMs == 0)     ? 2000UL
                                  : (adsbBackoffMs < 15000UL) ? adsbBackoffMs * 2
                                                              : 30000UL;
                    Serial.printf("[adsb] poll failed (backing off ~%lus)\n",
                                  (unsigned long)(adsbBackoffMs / 1000));
                }
            }
            // Forecasts change slowly. Fetch only after the live ADS-B poll has had priority.
            if ((int32_t)(nowMs - nextWeatherAt) >= 0) {
                Serial.printf("[weather] fetching %.5f, %.5f...\n",
                              g_settings.homeLat, g_settings.homeLon);
                WeatherSnapshot forecast;
                if (weather_fetch(g_settings.homeLat, g_settings.homeLon, forecast)) {
                    weather_store(forecast);
                    g_weatherDirty = true;
                    nextWeatherAt = millis() + WEATHER_REFRESH_MS;
                    Serial.println("[weather] forecast updated");
                } else {
                    nextWeatherAt = millis() + 60000UL;
                    Serial.println("[weather] fetch failed; retrying in 60s");
                }
            }
            // Weather radar animation: fetch the past frames one per pass (not all 9 in one
            // blocking burst) so each ~2-3s tile fetch yields back to the live ADS-B poll
            // between frames instead of freezing the feed for ~25s. wxFillIdx == FRAMES = idle.
            if (g_wxZoomChanged) {                     // zoom changed: restart the loop right away
                g_wxZoomChanged = false;
                wxFillIdx = 0; ++wxGen; nextWxRadarAt = nowMs;
            }
            // Opened: take the buffers and start a cycle NOW rather than waiting out the
            // five-minute refresh in front of somebody who just asked to see the weather.
            if (g_wxOpened) {
                g_wxOpened = false;
                wx_phase_set(WX_PHASE_BUFFERS);
#if !APPS_LAUNCH_ONE
                if (theme_style::apps().weather) wx_radar_begin();
#endif
                wxFillIdx = 0; ++wxGen; nextWxRadarAt = nowMs;
                wx_phase_set(WiFi.status() == WL_CONNECTED ? WX_PHASE_INDEX : WX_PHASE_NO_WIFI);
            }
            // Closed: give them back, but only from here, and only while idle. wxFillIdx ==
            // WX_RADAR_FRAMES means no frame is part-way through, which is the only moment
            // it is safe: this task is the one that writes into them.
            // The app has gone: abandon whatever is left of the current cycle rather than
            // finishing it. Each remaining frame is a PNG fetched and decoded for a screen
            // nobody is looking at, several seconds apiece, and until the cycle ends the
            // gate below cannot take the 1.2 MB back. Measured stuck at frame 1 of 5 with
            // the app closed, holding the lot.
            //
            // Safe HERE and nowhere else, for the same reason the release itself is: this is
            // the top of the network task's loop, so the fetch that was in flight has
            // already returned and no frame is part-way through being written.
            if (g_wxClosed && wxFillIdx < WX_RADAR_FRAMES) {
                Serial.printf("[wxradar] app closed at frame %d/%d; dropping the rest\n",
                              wxFillIdx, WX_RADAR_FRAMES);
                wxFillIdx = WX_RADAR_FRAMES;
            }
            if (g_wxClosed && wxFillIdx >= WX_RADAR_FRAMES) {
                g_wxClosed = false;
                wx_radar_release();
                // The road and coastline masks are NOT freed here. They are 16 KB each and
                // they are the one thing both threads can see, so keeping them makes "the
                // network task is mid-blit while the app closes" a non-question rather than
                // a window to be narrowed. The 1.2 MB of frame buffers is what matters.
                wx_phase_set(WX_PHASE_IDLE);
            }

            // A refresh must not start for an app nobody is looking at. Without the
            // !g_wxClosed here, the periodic timer kept arming a new cycle behind the closed
            // app: wxFillIdx went back to zero before the release gate above could ever
            // catch it idle, so 1.2 MB of frame buffers stayed held for the rest of the
            // session. The release was written to wait for a quiet moment and the refresh
            // guaranteed there was never one.
            //
            // Blocking the whole timer instead was worse and I tried it first: a cycle that
            // was part-way through when the app closed then never finished either, so
            // wxFillIdx never reached the value the gate waits for and the buffers were held
            // just the same. An in-flight fetch has to be allowed to complete, because the
            // task doing it is writing into those buffers and taking them away mid-write is
            // the hang this whole handshake exists to avoid.
            if (wxFillIdx >= WX_RADAR_FRAMES && (int32_t)(nowMs - nextWxRadarAt) >= 0
                && wx_radar_ready() && !g_wxClosed) {
                wxFillIdx = 0; ++wxGen;                // periodic refresh: start a new loop
            }
            if (wxFillIdx < WX_RADAR_FRAMES && (int32_t)(nowMs - nextWxRadarAt) >= 0) {
                const int r = wx_radar_fetch_frame(g_settings.homeLat, g_settings.homeLon,
                                                   g_wxZoomTier, wxGen, wxFillIdx);
                if (r == 1) {
                    g_wxRadarDirty = true;             // new frame committed
                    wxFillIdx++;
                    // Only READY once the whole loop is up. Saying so at the first frame
                    // would clear the notice over a map that still has four frames missing,
                    // and the animation would visibly stutter into life afterwards.
                    wx_phase_set(wxFillIdx >= WX_RADAR_FRAMES ? WX_PHASE_READY : WX_PHASE_FRAMES,
                                 wxFillIdx, WX_RADAR_FRAMES);
                    nextWxRadarAt = millis() + (wxFillIdx >= WX_RADAR_FRAMES ? WX_RADAR_REFRESH_MS : 250UL);
                } else if (r == 0) {                   // fewer frames than the loop length — cycle done
                    if (wxFillIdx > 0) g_wxRadarDirty = true;
                    wx_phase_set(wxFillIdx > 0 ? WX_PHASE_READY : WX_PHASE_FAILED, wxFillIdx, WX_RADAR_FRAMES);
                    wxFillIdx = WX_RADAR_FRAMES;
                    nextWxRadarAt = millis() + WX_RADAR_REFRESH_MS;
                } else {                               // error — retry the whole cycle in 60s
                    wx_phase_set(WiFi.status() == WL_CONNECTED ? WX_PHASE_FAILED : WX_PHASE_NO_WIFI,
                                 wxFillIdx, WX_RADAR_FRAMES);
                    wxFillIdx = WX_RADAR_FRAMES;
                    nextWxRadarAt = millis() + 60000UL;
                    Serial.println("[wxradar] fetch failed; retrying in 60s");
                }
            }
            // Satellite clouds (EUMETSAT) is no longer reachable from the Weather app's
            // knob-push cycle (see weather_press_cycle() in main.cpp) — nothing to spend
            // a periodic fetch + PSRAM cache on. nextCloudImageAt stays permanently
            // un-armed (UINT32_MAX) since it's never referenced now. cloud_image_fetch()
            // itself is untouched if this ever needs to come back on some other input.
            // Intel. One plain-HTTP request against a cached gateway response, well under
            // a kilobyte, so there is nothing to spread over several cycles. fetchStep() owns its own timing and returns immediately when
            // nothing is due, which is almost every pass through this loop.
            if (intelview::fetchStep()) g_intelDirty = true;
            // Quotes, through the same gateway and for the same reason. Well under a
            // kilobyte for a whole watchlist, so like the headlines there is nothing here
            // worth spreading over several passes; the step owns its own timing and returns
            // immediately when nothing is due, which is almost every pass.
#if !APPS_LAUNCH_ONE
            if (theme_style::apps().ticker && ticker_fetch_step()) g_tickerDirty = true;
#endif
            // Then the on-demand lookups for the selected aircraft. Their timeouts are kept
            // short (see photo_client / route_client) so a slow photo server can't freeze the
            // feed for long; the next loop iteration polls again as soon as they return.
            char wantCall[12];
            if (route_pending(wantCall, sizeof(wantCall))) {
                char from[40] = "", to[40] = "";
                if (route_cache_get(wantCall, from, sizeof(from), to, sizeof(to))) {
                    route_store(wantCall, from, to);                       // NVS hit, no network
                    Serial.printf("[route] %s (cache): '%s' -> '%s'\n", wantCall, from, to);
                } else if (route_fetch(wantCall, from, sizeof(from), to, sizeof(to))) {
                    route_store(wantCall, from, to);
                    route_cache_put(wantCall, from, to);                  // remember across reboots
                    Serial.printf("[route] %s (net): '%s' -> '%s'\n", wantCall, from, to);
                } else {
                    route_store(wantCall, from, to);   // empty -> don't refetch this session
                    Serial.printf("[route] %s: no route\n", wantCall);
                }
            }
            char wantHex[10];
            if (photo_pending(wantHex, sizeof(wantHex))) photo_fetch(wantHex);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

// Settings the ACTIVE THEME gets to override, applied after it has been read.
//
// These four lived at the bottom of loadSettings(), which runs at main.cpp's line ~1971 —
// three lines BEFORE theme_select::init() loads the theme. So every one of them tested a
// theme_style struct that was still all defaults and therefore never fired: a design could
// state range 100 km and 14 aircraft, have both written correctly into radar_style.json,
// have the device read that file at boot, and still draw 5 aircraft at 31 km from its own
// stored settings. Verified on the device with [acdbg]: "drawn=5 cap=5 rangeKm=31" against
// a theme file holding 14 and 100.
//
// Order is the whole fix. Nothing else about these rules changed.
static void applyThemeSettings() {
    // The mainspring belongs to the design, so it is replaced whole every time one is
    // applied. A theme without one can never leave the clock stopped.
    {
        const theme_style::Clock &cs = theme_style::clock();
        clock_wind::applyTheme(cs.windOn, cs.windSecs, cs.windTurns, cs.windSound, cs.windNotice);
        // Its sounds come with it, on the same path, so a theme can never be half applied:
        // wearing one design's clock while clicking in another's voice.
        theme_audio::load();
    }
    const theme_style::Radar &rs = theme_style::radar();
    // -1 (or 0 for range) means "no opinion", leaving the Orb's own stored setting alone.
    if (rs.rangeKm     > 0.0f) g_settings.rangeKm = rs.rangeKm;
    // Clamped on the way in, not just where it is drawn. loadSettings() clamps what NVS
    // held, but this runs afterwards, so a theme written against the old 20/40 dials could
    // put a larger number straight back into g_maxAc. setMaxOnScreen would still cap what
    // reaches the scope, leaving every other reader of g_maxAc (the web UI's selected
    // option, and whatever gets re-persisted on the next save) holding a count this
    // firmware will not draw.
    if (rs.maxAircraft > 0)    g_maxAc     = (rs.maxAircraft > ADSB_MAX_AIRCRAFT)
                                             ? ADSB_MAX_AIRCRAFT : rs.maxAircraft;
    if (rs.minAltFt   >= 0)    g_minAltFt  = rs.minAltFt;
    if (rs.hideGround >= 0)    g_hideGround = (rs.hideGround != 0);
    // Clamped again here even though theme_style clamped it on the way in: this is the
    // value deadZoneKm() divides the dial by, and it is the one operational setting with
    // no device-side control, so there is nowhere to correct it from if it lands wrong.
    if (rs.deadZonePx >= 0)    g_deadZonePx = (rs.deadZonePx > (int)RADAR_R_OUTER_PX)
                                              ? (int)RADAR_R_OUTER_PX : rs.deadZonePx;
    // The simulated badge went with the thing it warned about. It existed because the
    // device could be made to show invented aircraft and somebody had to be told; it
    // cannot any more, so there is nothing to say.
    Serial.printf("[theme] applied: rangeKm=%.0f maxAircraft=%d minAltFt=%d hideGround=%d deadZonePx=%d\n",
                  (double)g_settings.rangeKm, g_maxAc, g_minAltFt, (int)g_hideGround, g_deadZonePx);
}

static void loadSettings() {
    Preferences p;
    p.begin("capsuleradar", true);
    // The owner's, and nothing outranks it. This used to be followed by a
    // CUSTOM_HAS_RADAR_HOME block that overwrote both from whichever design was last
    // compiled in, on every boot, without persisting anything: every unit flashed from one
    // push sat on that push's coordinates, the setup page's lat/lon box accepted an address
    // and silently discarded it, and GPS re-centring was compiled out to stop it fighting
    // back. A theme is data about how the Orb LOOKS; where it is standing is the owner's
    // to say, from the network it joined or from Settings.
    g_settings.homeLat = p.getDouble("homeLat", HOME_LAT_DEFAULT);
    g_settings.homeLon = p.getDouble("homeLon", HOME_LON_DEFAULT);
    // Whether those two mean anything yet. The defaults are 0,0 and are never drawn: until
    // this is true the scope says so instead of guessing, and the feed is not polled.
    //
    // The fallback is isKey("homeLat"), not false, and that is the whole upgrade path. Every
    // Orb already in the world has a good homeLat in NVS and has never heard of locSet, so a
    // plain `false` would have told all of them they had no location, blanked their scope and
    // stopped their feed on the strength of a key this build invented. A stored coordinate IS
    // an established location; only a device that has never had one gets the new state.
    g_locationSet      = p.getBool("locSet", p.isKey("homeLat"));
    // Range, and below it max-aircraft, are read from the owner's saved settings here and
    // may then be overridden by the active theme in applyThemeSettings(), which runs after
    // this. The CUSTOM_RADAR_RANGE_KM / CUSTOM_RADAR_MAXAC blocks that used to sit in
    // between are gone: a value a theme does not state falls back to what this device has
    // saved, not to what somebody else's design happened to weld in.
    g_settings.rangeKm = p.getFloat("rangeKm", RANGE_KM_DEFAULT);
    g_brightnessDay    = p.getInt("bright", BRIGHTNESS_DEFAULT);
    g_volume           = p.getInt("vol", 60);
    g_tickVol          = p.getInt("tickVol", 20);
    g_chimeVol         = p.getInt("chimeVol", 30);
    audio_set_tick_level(g_tickVol);
    audio_set_chime_level(g_chimeVol);
    { Preferences tp; tp.begin("capsuleradar", true); chime_synth::setTone(tp.getInt("chimeTone", 0)); tp.end(); }
    g_muted            = p.getBool("mute", false);
    g_soundRadar       = p.getBool("sndRadar", false);
    g_soundChime       = p.getBool("sndChime", false);
    g_alertMode        = p.getInt("alertmode", 2);
    g_proximityKm      = p.getFloat("proxkm", 0.0f);
    g_trailLen         = p.getInt("traillen", 2);
    g_maxAc            = p.getInt("maxac", 12);
    // Clamp after both sources: an Orb that ran an earlier build has a larger number sitting
    // in NVS (20, 40, 60), and a theme built before the ceiling moved can still carry one.
    // Neither should be able to reintroduce a count the scope no longer supports.
    if (g_maxAc > ADSB_MAX_AIRCRAFT) g_maxAc = ADSB_MAX_AIRCRAFT;
    if (g_maxAc < 1)                 g_maxAc = 1;
    g_idleDimMs        = p.getUInt("idledim", IDLE_DIM_MS);
    g_units            = p.getInt("units", 0);
    g_wxUnits          = p.getInt("wxUnits", 0);
    g_wxZoomTier       = 0;   // lean redesign: weather map is a single fixed 50mi range now
                              // (tier 0). Zoom is gone (see weather_press_cycle), so this is
                              // pinned to 0 regardless of any old saved "wxZoom2" value.
    g_tz               = p.getString("tz", TZ_STR);
    // Migrate off the old forked-in Spain default so a device that has it saved (from
    // before the default changed) still lands on local time. Re-locating overwrites this.
    if (g_tz == "CET-1CEST,M3.5.0,M10.5.0/3") g_tz = TZ_STR;
    g_bigText          = p.getBool("bigtext", false);
    g_chimeIdx         = p.getInt("chimeIdx", 0);
    g_chimeQuarters    = p.getBool("chimeQtr", true);
    // The schedule. An Orb that only ever had the old Quarters switch keeps what it had: ON was
    // quarters and strikes, OFF was the hour alone.
    g_chimeCfg.mode       = (uint8_t)constrain(p.getInt("chimeMode", g_chimeQuarters ? chime_schedule::M_QUARTERS : chime_schedule::M_HOURLY), 0, chime_schedule::M_COUNT - 1);
    g_chimeCfg.playlist   = (uint8_t)constrain(p.getInt("chimeList", 0), 0, chime_schedule::P_COUNT - 1);
    g_chimeCfg.quietOn    = p.getBool("chimeQO", false);
    g_chimeCfg.quietStart = (uint8_t)constrain(p.getInt("chimeQS", 22), 0, 23);
    g_chimeCfg.quietEnd   = (uint8_t)constrain(p.getInt("chimeQE", 7), 0, 23);
    g_strikeVol           = p.getInt("strikeVol", g_chimeVol);
    g_chimeRot            = p.getInt("chimeRot", 0);
    audio_set_strike_level(g_strikeVol);
    tick_synth::set(p.getInt("tickSnd", 0));   // 0 = the theme's own, so nothing changes until chosen
    // What this place is CALLED. Every path that sets a location already learns a name:
    // the Settings search, a Studio setloc, and the IP lookup all hand one to
    // host_recents_add(). Until now it was thrown away the moment the position was saved,
    // and the flight tracker had nothing but coordinates to show. Kept as its own pref so
    // the scope can name the place without reverse-geocoding anything, which is the whole
    // reason the Orb needs no city database for this (Lerxtwood's request, 2026-09-25).
    g_locName          = p.getString("homeName", "");
    p.end();
    audio_set_chime(g_chimeIdx);   // no hardware dependency, safe before audio_begin()
    // fonts are baked into the widgets at creation time, so the large-text flag must be
    // in place before display::begin() builds the UI (loadSettings runs first in setup)
    ui_set_large_text(g_bigText);
    radar::setLargeText(g_bigText);
}

// Audio alerts. g_alertMode: 0 = off, 1 = emergencies only, 2 = new aircraft + emergencies.
// g_proximityKm > 0 also pings (once) when any aircraft crosses into that radius.
static void checkAudioEvents() {
    if (!audio_present() || !g_soundRadar) return;
    // Aircraft are still TRACKED when the Flight Tracker is not on screen, so coming back to it
    // does not announce every plane already overhead as new, but nothing sounds: a beep from a
    // screen you are not looking at is a beep with nothing to look at.
    const bool quiet = !g_radarViewActive;
    static std::set<std::string> seen, seenProx;
    static bool first = true;
    static uint32_t lastNew = 0;
    std::set<std::string> now, nowProx;
    for (const Aircraft &ac : g_snap) {
        const double d = geo::haversineKm(g_settings.homeLat, g_settings.homeLon, ac.lat, ac.lon);
        if (d > g_settings.rangeKm) continue;                 // in-range only
        const std::string hex = ac.hex.c_str();
        now.insert(hex);
        const bool isNew     = !first && !seen.count(hex);
        const bool emergency = acIsEmergency(ac.squawk) || ac.military;  // military: feed dbFlags

        // proximity: fire once, when an aircraft first crosses into the radius (any aircraft)
        if (g_proximityKm > 0.0f && d <= g_proximityKm) {
            nowProx.insert(hex);
            if (!first && !seenProx.count(hex)) { if (!quiet) audio_play(AUDIO_ALERT); }
        }

        // new-in-range pings (on entry), gated by the alert mode
        if (isNew) {
            if (emergency) { if (g_alertMode >= 1) { if (!quiet) audio_play(AUDIO_ALERT); } }   // emergencies only / +new
            else if (g_alertMode >= 2 && millis() - lastNew > 3000) {
                { if (!quiet) audio_play(AUDIO_NEW); }                                        // new contact (rate-limited)
                lastNew = millis();
            }
        }
    }
    seen.swap(now);
    seenProx.swap(nowProx);
    first = false;
}

// Feed query radius: wider than the display range (so off-range traffic shows as edge
// arrows) AND wide enough to cover the proximity-alert circle (else an alert radius larger
// than the query would never fire), clamped to keep busy-airspace downloads bounded.
static float queryRadiusKm() {
    float km = g_settings.rangeKm * ADSB_QUERY_MULT;
    if (g_proximityKm > 0.0f && g_proximityKm * 1.2f > km) km = g_proximityKm * 1.2f;
    return constrain(km, ADSB_QUERY_MIN_KM, ADSB_QUERY_MAX_KM);
}

// The center dead zone is authored in PIXELS (Launch Kit's Scope card) rather
// than km, because what it exists to clear is a fixed piece of on-screen
// artwork — a center hub, a gear, a hand pivot — that stays the same size on the
// glass whatever the range is. So it becomes a real distance only here, against
// whatever range is currently live, and has to be recomputed whenever the range
// changes. Launch Kit's preview does the identical conversion.
static float deadZoneKm() {
    if (g_deadZonePx <= 0) return 0.0f;
    const float px = (float)min(g_deadZonePx, (int)RADAR_R_OUTER_PX);
    return (px / (float)RADAR_R_OUTER_PX) * g_settings.rangeKm;
}

// Change the display range, persist it, and ask adsb_task to re-query at a matching
// radius (safely, on its own core). Re-render immediately. Reached from Settings >
// Range through host_set_range_km() below. This used to be driven by the on-screen
// zoom button, which was touch-only and went away when touch did.
static void onRangeChange(float km) {
    g_settings.rangeKm = km;
    Preferences p;
    p.begin("capsuleradar", false);
    p.putFloat("rangeKm", km);
    p.end();
    g_adsb.setMinDistKm(deadZoneKm());   // px-based zone, so a new range means a new km threshold
    g_requeryKm = queryRadiusKm();
    g_requery = true;
    radar::update(g_snap, g_settings);   // instant visual zoom from the last snapshot
    ui_on_data_updated();
}

// Settings > Range hooks (declared extern in settings_view.cpp).
float host_get_range_km() { return g_settings.rangeKm; }
void  host_set_range_km(float km) { onRangeChange(km); }

// Persist the visual theme in NVS (called when the user long-presses to switch).
static void saveTheme(int t) {
    Preferences p;
    p.begin("capsuleradar", false);
    p.putInt("theme", t);
    p.end();
    ui_apply_theme(t);   // keep the HUD chrome in sync with the scope's palette
    diag::log("theme -> %d", t);
}

// Convert a UTC broken-down time to time_t (mktime assumes local TZ, so flip to UTC0).
static time_t utc_to_time(struct tm *utc) {
    setenv("TZ", "UTC0", 1); tzset();
    const time_t t = mktime(utc);
    setenv("TZ", g_tz.c_str(), 1); tzset();   // restore the loaded/located local TZ for getLocalTime()
    return t;
}

// Seed the ESP system clock from the RTC so the clock/date are right before NTP.
static void rtc_seed_clock() {
    struct tm utc;
    if (!rtc_read(&utc)) { Serial.println("[rtc] no valid time stored"); return; }
    const time_t t = utc_to_time(&utc);
    struct timeval tv = { t, 0 };
    settimeofday(&tv, nullptr);
    Serial.println("[rtc] system clock seeded from RTC");
}

// Brightness combines idle auto-dim and face-down sleep (sleep wins -> screen off), and
// an update in progress wins over everything: a theme arriving, a firmware flash about to
// start or the bake after a restart all put the panel at full brightness, however dim the
// owner keeps it and however long it has sat idle. update_ui drives that flag.
static bool g_asleep = false;   // face-down
static bool g_idle   = false;   // no touch for a while
static bool g_updateBright = false;   // an update surface is up (update_ui)
static void applyBrightness() {
    int b = g_brightnessDay;
    if (g_idle  && BRIGHTNESS_IDLE  < b) b = BRIGHTNESS_IDLE;   // idle only dims down
    if (g_asleep) b = 0;                                         // face-down -> screen off
    if (g_updateBright) b = 255;                                 // an update outranks both
    display::setBrightness(b);
}

// update_ui's hook (declared extern there). The transfer counts as activity too, so the
// idle clock starts over when the notice comes down rather than dimming the very next tick
// because the install outlasted the idle time.
void host_update_bright(bool on) {
    g_updateBright = on;
    display::noteActivity();
    g_idle = false;
    applyBrightness();
}

// Shared with the Settings app (settings_view.cpp).
// App-shell onEnter hooks: flip the radar screen's tileview between the radar view
// and the original app's weather view (radar / clouds / forecast).
static void radar_show_home()    { ui_show_view(0); }
// Entering and leaving the weather app. Both only ASK: the network task owns the buffers
// and does the work, because it is the one that writes into them. See g_wxOpened above.
static void radar_show_weather() {
    g_wxClosed = false;
    g_wxOpened = true;
    // The map under the weather is built HERE, on the UI thread, because it reads road tiles
    // off the SD card and the driver cannot take that from two tasks at once. The network
    // task only ever blits the finished masks. Returns immediately if this centre is built.
    wx_phase_set(WX_PHASE_MAP);
    ui_weather_art_attach();
    wx_map_prepare(g_settings.homeLat, g_settings.homeLon, g_wxZoomTier);
    ui_show_view(1);   // tile 1 since list/stats went
}

static void radar_hide_weather() {
    ui_weather_art_release();   // UI thread, so the plate goes back here rather than by flag
    g_wxOpened = false;
    g_wxClosed = true;
    Serial.println("[wxradar] app closed; buffers will go back at the next idle moment");
}

// A Launch Kit push with a custom selection design changes what the knob does on
// Flight Tracker: turning cycles the selected aircraft (see selectNext()'s "none"
// stop — no more requires clearing needing a separate gesture) instead of opening
// the app switcher, so the shell captures the knob the same way Settings does.
// Push then means "leave selection mode" (back to the switcher) instead of
// cycling the built-in Orb/Military/Aviator skin, which a custom design overrides
// anyway. Stock behaviour (no custom push) is untouched either way.
// Flight Tracker knob wiring now lives in radar_view (knobEnter/knobPress/
// knobTurn/knobExit) so the device and simulator run one identical state machine:
// land in the default view (knob released, a turn opens the switcher), push to
// enter selection mode (turn cycles aircraft), push again or wait 5s to drop back.
// Flight Tracker's baked plate/overlay (~1.3MB of decoded PSRAM) is freed on exit
// via knobExit(), same discipline as clockview::onExit.
static void radar_show_home_custom() {
    radar_show_home();
    radar::knobEnter();   // re-attach style + land in the default view (knob released)
    g_radarViewActive = true;    // adsb_task may now poll; see g_radarViewActive above
}
// Ring one scheduled chime. The melody for a clock hour is chosen once, at the first chime of that
// hour, so :15 :30 :45 and the hour all belong to the same tune; a single-melody playlist just
// follows whatever is selected. Recordings can only mark the hour.
static void ring_scheduled(const struct tm &ti, int quarter, bool strikeOnly) {
    const int sel = chime_library::selectedStyle();
    if (sel < 0) {
        if (quarter == 0) chime_library::playAt(ti.tm_hour, 0);
        return;
    }
    static int hourKey = -1, hourStyle = 0;
    const int key = ti.tm_yday * 24 + ti.tm_hour;
    int style = sel;
    if (g_chimeCfg.playlist != chime_schedule::P_SINGLE) {
        if (key != hourKey) {
            hourKey = key;
            const int before = g_chimeRot;
            hourStyle = chime_schedule::pickMelody(g_chimeCfg, sel, ti.tm_mon + 1, ti.tm_mday, g_chimeRot, esp_random());
            if (g_chimeRot != before) { Preferences p; p.begin("capsuleradar", false); p.putInt("chimeRot", g_chimeRot); p.end(); }
            Serial.printf("[chime] %02d:00 -> \"%s\" (%s)\n", ti.tm_hour, chime_synth::styleName(hourStyle), chime_schedule::playlistName(g_chimeCfg.playlist));
        }
        style = hourStyle;
    }
    chime_library::playStyle(style, ti.tm_hour, quarter, strikeOnly, false);
}

// Push the knob on the clock: ring the chime for the quarter that last struck (:00 :15 :30
// :45), so you can hear it on demand. Honours mute like any real chime.
static void clock_press_chime() {
    struct tm ti;
    if (!orb_local_time(&ti) || !audio_present()) return;
    chime_library::playAt(ti.tm_hour, ti.tm_min / 15);
}
static void radar_turn_select(int delta) { radar::knobTurn(delta); }
static void radar_press_custom_or_theme() { radar::knobPress(); }
static void radar_exit_release_style() { radar::knobExit(); g_radarViewActive = false; }
void host_wx_zoom_set(int tier);   // defined below, near the other weather-units hosts
int  host_wx_zoom_tier();

// Knob push while on Weather: one cycle through everything the app shows, no touch
// needed — 50mi -> 100mi radar zoom, then the 3-day forecast, then back to 50mi.
// Satellite clouds isn't in this cycle (see ui_set_weather_forecast()'s comment).
static void weather_press_cycle() {
    // Lean redesign: one fixed 50mi radar range, no user-selectable zoom (see
    // docs/lean-weather-radar-redesign.md). The knob push just toggles forecast <-> radar
    // map; the old 100mi tier and the re-fetch it forced are gone. g_wxZoomTier is pinned
    // to 0 (50mi) in loadSettings, so the radar map is always the 50mi view.
    ui_set_weather_forecast(!ui_weather_is_forecast());
}

// Recovery-reboot warning: the knob's hold-to-reboot is meant for a genuinely stuck
// device, but a silent multi-second countdown means a thumb resting on the button
// during normal browsing can trigger it by accident with zero warning. This shows a
// big on-screen countdown starting partway into any hold, so you can just let go.
static constexpr uint32_t HOLD_WARNING_START_MS = 2500;   // when the countdown appears
static lv_obj_t *g_holdWarning    = nullptr;
static lv_obj_t *g_holdWarningLbl = nullptr;

static void build_hold_warning() {
    g_holdWarning = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(g_holdWarning);
    lv_obj_set_size(g_holdWarning, SCREEN_W, SCREEN_H);
    lv_obj_center(g_holdWarning);
    lv_obj_set_style_bg_color(g_holdWarning, lv_color_hex(0x3A0000), 0);
    lv_obj_set_style_bg_opa(g_holdWarning, LV_OPA_80, 0);
    lv_obj_clear_flag(g_holdWarning, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    g_holdWarningLbl = lv_label_create(g_holdWarning);
    lv_obj_set_style_text_color(g_holdWarningLbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(g_holdWarningLbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_align(g_holdWarningLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(g_holdWarningLbl);
    lv_obj_add_flag(g_holdWarning, LV_OBJ_FLAG_HIDDEN);
}

// Called every loop(): shows/updates the countdown while held past the warning
// threshold, hides it the instant the button is released (or once it actually reboots).
static void update_hold_warning() {
    if (!g_holdWarning) return;
    const uint32_t held = knob::heldMs();
    if (held < HOLD_WARNING_START_MS) {
        lv_obj_add_flag(g_holdWarning, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    const uint32_t total = knob::longPressMs();
    const uint32_t remainMs = (held >= total) ? 0 : (total - held);
    char buf[64];
    snprintf(buf, sizeof(buf), "RELEASE TO CANCEL\n\nREBOOTING IN %lus",
             (unsigned long)((remainMs + 999) / 1000));
    lv_label_set_text(g_holdWarningLbl, buf);
    lv_obj_clear_flag(g_holdWarning, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(g_holdWarning);
}

// Countries where everyday weather is reported in Fahrenheit/miles rather than
// Celsius/km: the US (+ territories), Liberia, Myanmar. Approximated with coarse
// bounding boxes — good enough for "Automatic" mode; Settings > Weather > Units always
// lets you override it manually regardless of what this returns.
static bool is_imperial_region(double lat, double lon) {
    if (lat >= 24.0 && lat <= 49.5 && lon >= -125.0 && lon <= -66.0)  return true;   // CONUS
    if (lat >= 51.0 && lat <= 72.0 && lon >= -170.0 && lon <= -129.0) return true;   // Alaska
    if (lat >= 18.5 && lat <= 22.5 && lon >= -161.0 && lon <= -154.0) return true;   // Hawaii
    if (lat >= 4.0  && lat <= 8.6  && lon >= -11.6  && lon <= -7.3)   return true;   // Liberia
    if (lat >= 9.5  && lat <= 28.6 && lon >= 92.0   && lon <= 101.2)  return true;   // Myanmar
    return false;
}

// Resolves the current Weather units mode (0=Auto 1=Metric 2=Imperial) against the home
// location to the actual imperial/metric flag the UI needs. Called at boot and whenever
// the mode changes from Settings; home location itself only ever changes via a reboot
// (host_set_location), so there's no need to re-resolve Auto mode outside of those.
bool host_wx_is_imperial() {
    if (g_wxUnits == 1) return false;
    if (g_wxUnits == 2) return true;
    return is_imperial_region(g_settings.homeLat, g_settings.homeLon);
}
int host_wx_units_mode() { return g_wxUnits; }
void host_wx_units_set(int mode) {
    g_wxUnits = constrain(mode, 0, 2);
    Preferences p;
    p.begin("capsuleradar", false);
    p.putInt("wxUnits", g_wxUnits);
    p.end();
    ui_set_wx_units(host_wx_is_imperial());
}

int host_wx_zoom_tier() { return g_wxZoomTier; }
void host_wx_zoom_set(int tier) {
    g_wxZoomTier = constrain(tier, 0, 1);
    Preferences p;
    p.begin("capsuleradar", false);
    p.putInt("wxZoom2", g_wxZoomTier);
    p.end();
    ui_set_wx_zoom(g_wxZoomTier);
    g_wxZoomChanged = true;   // adsb_task refetches with the new range on its next pass
}

// Remember what this place is called. Separate from persist_location() because a position
// can arrive without a name (?orb setloc with bare coordinates) and a name must never
// overwrite a good one with an empty string.
static void persist_location_name(const char *name) {
    if (!name || !name[0]) return;
    g_locName = name;
    Preferences p;
    p.begin("capsuleradar", false);
    p.putString("homeName", name);
    p.end();
}

// For the flight tracker's location line (theme_style Radar::locText) and anything else
// that wants to say where the scope is pointed. False when nothing has ever named it, so
// the caller can draw nothing rather than an empty plate.
bool host_location_name(char *out, size_t n) {
    if (!n) return false;
    snprintf(out, n, "%s", g_locName.c_str());
    return out[0] != 0;
}

// Write a location down. Split out of host_set_location() so the boot-time lookup can save
// a position WITHOUT the reboot below it: an Orb that restarted on its own because it
// worked out where it was would be the device reconfiguring itself, which UX-048 forbids.
static void persist_location(double lat, double lon) {
    Preferences p;
    p.begin("capsuleradar", false);
    p.putDouble("homeLat", lat);
    p.putDouble("homeLon", lon);
    // The device now knows where it is, and will not ask the network again on later boots.
    // Nothing else distinguishes "never located" from "located, and it happens to be here",
    // which is how a failed lookup used to present as a confident wrong position.
    p.putBool("locSet", true);
    // Also clears the post-Reset "needs setup" flag (see host_factory_reset()) — the
    // auto-locate path (host_locate_current()) lands here directly on success, without
    // going through host_wifi_connected_reboot(), so that was the one path that left
    // the flag stuck set and kept forcing WiFi setup open on every boot after.
    p.putBool("needsWifiSetup", false);
    p.end();
    g_locationSet = true;
}

// Move the scope to a new centre while the device is running. This is the body of the GPS
// re-centre block that used to live in loop(): GPS is gone as a location input (UX-025,
// UX-026) but the live-apply it did was the useful half, and the boot-time lookup needs
// exactly it. Everything downstream of the centre re-reads g_settings, and the aircraft
// feed has to be told explicitly or adsb_task keeps querying the old circle.
static void apply_location_live(double lat, double lon) {
    g_settings.homeLat = lat;
    g_settings.homeLon = lon;
    // Set the radius too (same formula as boot/zoom), or adsb_task re-begins with a
    // stale/zero g_requeryKm and fetches 0 aircraft.
    g_requeryKm = queryRadiusKm();
    g_requery = true;
}

// Forget that a location was ever established, and nothing else. Debug channel only
// (`?orb locreset`, see orb_link.cpp).
//
// This exists because the only other way to reach the "no location" state is a factory
// reset plus a network with no route to the internet. That is a bad test harness: it takes
// minutes, it wipes WiFi and the theme selection which have nothing to do with the thing
// under test, and it depends on arranging a broken network on purpose — which already cost
// an evening when a phone hotspot turned out to have working data and the failure path
// never ran at all.
//
// "Location not set" is the promise this firmware makes to a stranger whose lookup failed,
// and a promise nobody can re-check in seconds is one that quietly rots the next time this
// code is touched.
//
// The coordinates are deliberately left in NVS. locSet is the flag every reader consults,
// so clearing it alone reproduces exactly what a failed first-boot lookup leaves behind,
// and leaving the numbers means Settings > Location > Recent can put things back in two
// clicks. g_locateTried is set so the once-per-boot retry does not immediately undo this;
// a reboot with WiFi up is the intended way out, along with Settings > Location.
void host_location_reset() {
    Preferences p;
    p.begin("capsuleradar", false);
    p.putBool("locSet", false);
    p.end();
    g_locationSet = false;
    g_locateTried = true;   // do not re-locate until the next boot
    Serial.println("[locate] locSet cleared by ?orb locreset — the scope should now read "
                   "\"Location not set\" and stop polling. Reboot with WiFi up, or use "
                   "Settings > Location, to restore it.");
}

// Set home location from the Settings menu and reboot to re-center radar + weather
// (mirrors the web /save handler, which also restarts). Reuses the hold-warning overlay
// (built in build_hold_warning()) for a visible countdown first — a silent 250ms-later
// reboot was jarring with no explanation of what was happening or why.
//
// The reboot is fine HERE and only here: every caller is a person who just picked a place,
// and UX-049 wants a step that takes the device out of service to say so, which the
// countdown does. The boot-time lookup uses persist_location() + apply_location_live()
// instead, because nobody asked it for anything.
void host_set_location(double lat, double lon) {
    persist_location(lat, lon);

    if (g_holdWarning && g_holdWarningLbl) {
        lv_obj_clear_flag(g_holdWarning, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_holdWarning);
        for (int s = 3; s >= 1; s--) {
            char buf[48];
            snprintf(buf, sizeof(buf), "LOCATION SAVED\n\nRESTARTING IN %ds", s);
            lv_label_set_text(g_holdWarningLbl, buf);
            lv_refr_now(NULL);
            delay(1000);
        }
    } else {
        delay(250);
    }
    ESP.restart();
}

// Settings > Reset: wipes WiFi credentials and every saved device setting (home
// location, recent cities, theme, brightness, everything under the "capsuleradar"
// Preferences namespace), then reboots straight into WiFi setup — meant for handing
// the device to someone else. Same countdown-warning pattern as host_set_location(),
// and the same WiFi-namespace erase the web /wifi-reset endpoint (handleWifi()) uses.
void host_factory_reset() {
    if (g_holdWarning && g_holdWarningLbl) {
        lv_obj_clear_flag(g_holdWarning, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(g_holdWarning);
        for (int s = 3; s >= 1; s--) {
            char buf[48];
            snprintf(buf, sizeof(buf), "FACTORY RESET\n\nRESTARTING IN %ds", s);
            lv_label_set_text(g_holdWarningLbl, buf);
            lv_refr_now(NULL);
            delay(1000);
        }
    } else {
        delay(250);
    }

    Preferences p;
    p.begin("capsuleradar", false);
    p.clear();
    p.end();

    g_wm.resetSettings();           // best-effort driver-level erase first...
    WiFi.disconnect(false, true);   // ...keep WiFi up so the erase can actually run
    delay(100);
    nvs_handle_t h;                 // ...then the guaranteed path: wipe the driver's namespace
    if (nvs_open("nvs.net80211", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }

    // Written last, after the clear() above, so it survives it — the next boot reads
    // this and walks whoever's setting the device up straight into WiFi setup.
    Preferences p2;
    p2.begin("capsuleradar", false);
    p2.putBool("needsWifiSetup", true);
    p2.end();

    delay(200);
    ESP.restart();
}

int host_get_brightness() { return g_brightnessDay; }
void host_set_brightness(int v, bool save) {
    g_brightnessDay = constrain(v, 8, 255);
    display::setBrightness((uint8_t)g_brightnessDay);   // immediate preview, bypasses idle clamp
    if (save) {
        Preferences p;
        p.begin("capsuleradar", false);
        p.putInt("bright", g_brightnessDay);
        p.end();
    }
}

// Screen-dim idle timeout (Settings > Display). 0 = always on / never dim.
uint32_t host_get_idle_ms() { return g_idleDimMs; }
void host_set_idle_ms(uint32_t ms) {
    g_idleDimMs = ms;
    display::noteActivity();                             // reset the idle clock so it doesn't dim mid-change
    Preferences p;
    p.begin("capsuleradar", false);
    p.putUInt("idledim", g_idleDimMs);
    p.end();
}

// --- Sound settings (on-device menu) ---
int  host_get_volume() { return g_volume; }
void host_set_volume(int v, bool save) {
    g_volume = constrain(v, 0, 100);
    audio_set_volume(g_volume);
    if (save) {
        Preferences p; p.begin("capsuleradar", false);
        p.putInt("vol", g_volume);
        p.end();
    }
}
int  host_tick_volume() { return g_tickVol; }
void host_set_tick_volume(int v, bool save) {
    g_tickVol = constrain(v, 0, 100);
    audio_set_tick_level(g_tickVol);
    if (save) { Preferences p; p.begin("capsuleradar", false); p.putInt("tickVol", g_tickVol); p.end(); }
}
int  host_chime_volume() { return g_chimeVol; }
void host_set_chime_volume(int v, bool save) {
    g_chimeVol = constrain(v, 0, 100);
    audio_set_chime_level(g_chimeVol);
    if (save) { Preferences p; p.begin("capsuleradar", false); p.putInt("chimeVol", g_chimeVol); p.end(); }
}
// The clock's tick sound. Cycles through the styles rather than opening a picker: it is six
// short options and each one is heard the moment it is chosen, which is all a picker is for.
const char *host_tick_sound_name() { return tick_synth::styleName(tick_synth::get()); }
void host_tick_sound_next() {
    const int next = (tick_synth::get() + 1) % tick_synth::STYLE_COUNT;
    tick_synth::set(next);
    Preferences p; p.begin("capsuleradar", false); p.putInt("tickSnd", next); p.end();
    // A few seconds of it, six ticks half a second apart, so the choice can actually be judged.
    // Ignores mute, like every preview, and plays at no less than half level.
    static int16_t *pv = nullptr;
    const size_t SPACING = 16000 / tick_synth::beatsPerSecond(tick_synth::get()) , BEATS = 3 * tick_synth::beatsPerSecond(tick_synth::get()), FR = 16000 * 3;
    if (!pv) pv = (int16_t *)heap_caps_malloc(FR * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!pv) return;
    memset(pv, 0, FR * 2 * sizeof(int16_t));
    bool any = false;
    for (size_t b = 0; b < BEATS; ++b) {
        size_t n = 0;
        const uint8_t *pcm = tick_synth::next(n);
        if (!pcm) break;
        size_t fr = n / 4; if (fr > SPACING) fr = SPACING;
        memcpy(pv + b * SPACING * 2, pcm, fr * 4);
        any = true;
    }
    if (!any) return;
    const int lvl = audio_tick_level() > 50 ? audio_tick_level() : 50;
    audio_play_pcm((const uint8_t *)pv, FR * 4, true, lvl);
}
bool host_sound_radar() { return g_soundRadar; }
void host_sound_set_radar(bool on) {
    g_soundRadar = on;
    Preferences p; p.begin("capsuleradar", false); p.putBool("sndRadar", on); p.end();
}
bool host_sound_chime() { return g_soundChime; }
void host_sound_set_chime(bool on) {
    g_soundChime = on;
    Preferences p; p.begin("capsuleradar", false); p.putBool("sndChime", on); p.end();
}
void host_sound_preview_chime() {
    if (!audio_present()) return;
    // A synthesised tune previews as itself. The flash recording is what AUDIO_CHIME means, and
    // playing it when somebody has picked Whittington would be a preview of the wrong clock.
    if (chime_library::selectedIsQuarterChime()) chime_library::preview(chime_library::selected());
    else audio_play(AUDIO_CHIME);
}
// Quarter-hour chimes. Only the synthesised tunes can do them, because a recording is one fixed
// clip; with a recording selected this setting has nothing to act on, and Settings says so.
bool host_chime_quarters() { return g_chimeQuarters; }
bool host_chime_quarters_available() { return chime_library::selectedIsQuarterChime(); }
void host_chime_set_quarters(bool on) {
    g_chimeQuarters = on;
    Preferences p; p.begin("capsuleradar", false); p.putBool("chimeQtr", on); p.end();
}
// What the synthesised bells are struck on: Tube, Rod, Woodblock, Industrial Bells. One press
// in Settings moves to the next and plays it, the same as Tick sound.

// ---- the chime schedule, as Settings sees it ------------------------------------------------------
static void save_chime_cfg() {
    Preferences p; p.begin("capsuleradar", false);
    p.putInt("chimeMode", g_chimeCfg.mode); p.putInt("chimeList", g_chimeCfg.playlist);
    p.putBool("chimeQO", g_chimeCfg.quietOn); p.putInt("chimeQS", g_chimeCfg.quietStart); p.putInt("chimeQE", g_chimeCfg.quietEnd);
    p.end();
}
const char *host_chime_mode_name() { return chime_schedule::modeName(g_chimeCfg.mode); }
void host_chime_mode_next() {
    g_chimeCfg.mode = (g_chimeCfg.mode + 1) % chime_schedule::M_COUNT;
    g_chimeQuarters = g_chimeCfg.mode == chime_schedule::M_QUARTERS;
    save_chime_cfg();
    // Hear what the new setting does: the first thing it would ring.
    if (audio_present() && g_chimeCfg.mode != chime_schedule::M_SILENT) {
        const int st = chime_library::selectedStyle();
        if (st >= 0) chime_library::playStyle(st, 3, g_chimeCfg.mode == chime_schedule::M_STRIKE_ONLY ? 0 : 1, g_chimeCfg.mode == chime_schedule::M_STRIKE_ONLY, true);
    }
}
const char *host_chime_playlist_name() { return chime_schedule::playlistName(g_chimeCfg.playlist); }
void host_chime_playlist_next() { g_chimeCfg.playlist = (g_chimeCfg.playlist + 1) % chime_schedule::P_COUNT; save_chime_cfg(); }
bool host_chime_quiet() { return g_chimeCfg.quietOn; }
void host_chime_set_quiet(bool on) { g_chimeCfg.quietOn = on; save_chime_cfg(); }
int  host_chime_quiet_start() { return g_chimeCfg.quietStart; }
int  host_chime_quiet_end()   { return g_chimeCfg.quietEnd; }
void host_chime_set_quiet_hours(int a, int z) { g_chimeCfg.quietStart = (uint8_t)constrain(a, 0, 23); g_chimeCfg.quietEnd = (uint8_t)constrain(z, 0, 23); save_chime_cfg(); }
int  host_strike_volume() { return g_strikeVol; }
void host_set_strike_volume(int v, bool save) {
    g_strikeVol = constrain(v, 0, 100);
    audio_set_strike_level(g_strikeVol);
    if (save) { Preferences p; p.begin("capsuleradar", false); p.putInt("strikeVol", g_strikeVol); p.end(); }
}
const char *host_chime_filter_name() { return chime_library::filterName(); }
void host_chime_filter_next() { chime_library::nextFilter(); }
void host_chime_filter_to_selected() { chime_library::filterToSelected(); }
// The whole tune and three strikes, so both levels are heard. A recording just plays.
void host_chime_preview_selected() {
    if (!audio_present()) return;
    const int st = chime_library::selectedStyle();
    if (st >= 0) chime_library::playStyle(st, 3, 0, false, true);
    else chime_library::playSelected();
}
int host_chime_import() {
    chime_library::rescan();
    int n = 0;
    for (int i = 0; i < chime_synth::count(); ++i) if (chime_synth::styleCategory(i) == chime_synth::CAT_CUSTOM) ++n;
    return n;
}

const char *host_chime_tone_name() { return chime_synth::toneName(chime_synth::tone()); }
void host_chime_tone_next() {
    const int t = (chime_synth::tone() + 1) % chime_synth::TONE_COUNT;
    chime_synth::setTone(t);
    Preferences p; p.begin("capsuleradar", false); p.putInt("chimeTone", t); p.end();
    if (audio_present()) {   // the first phrase of the chosen melody, in the new instrument
        const int st = chime_library::selectedStyle();
        audio_play_synth_chime(st >= 0 ? st : chime_synth::WESTMINSTER, 12, 1, true);
    }
}
void host_sound_preview_beep()  { if (audio_present()) audio_play(AUDIO_NEW); }

// The chime picker (Settings > Sound > Chime sound), now spanning every theme on the card as
// well as the ones baked into flash. Settings drives the picker entirely through these five
// functions and needed no changes at all to gain them.
//
// The hour belongs to the DEVICE, not to the worn theme: somebody wearing Steam Punk can ring
// Modern's chime without changing what their clock looks like. A sound you hear once an hour
// and a dial you look at all day are not the same choice.
//
// chime_library persists WHICH chime rather than its position in the list, because installing
// or deleting a theme moves everything after it and a stored index would quietly start meaning
// something else.
int  host_chime_count()            { return chime_library::count(); }
const char *host_chime_name(int i) { return chime_library::name(i); }
int  host_chime_index()            { return chime_library::selected(); }
void host_chime_set(int i)         { chime_library::select(i); }
void host_chime_preview(int i)     { if (audio_present()) chime_library::preview(i); }

void host_recents_add(const char *name, double lat, double lon);   // defined below

// Approximate current location from the public IP (city-level; no GPS on this board).
// Reboots via host_set_location() on success and never returns; returns false quietly
// on failure so a caller that needs a location set either way (first-boot WiFi setup)
// can fall back to something else instead of getting stuck waiting for a reboot that
// isn't coming.
// Build a POSIX TZ string (fixed offset, no DST) from a UTC offset in seconds, as ip-api's
// "offset" field reports it. Correct year-round for zones that don't observe DST (Arizona,
// most of Asia); for DST zones it's correct as of when the device located and drifts an
// hour after the next DST change until it re-locates. Fixed-offset because deriving proper
// POSIX DST rules would need a full timezone database the device doesn't carry.
static void posix_tz_from_offset(long offsetSec, char *out, size_t n) {
    const long offMin  = offsetSec / 60;    // minutes east of UTC (Arizona: -420)
    const long westMin = -offMin;           // POSIX offset field is positive west of UTC
    const char sign = offMin < 0 ? '-' : '+';
    const int aH = (int)(labs(offMin) / 60), aM = (int)(labs(offMin) % 60);
    const int wh = (int)(westMin / 60),       wm = (int)(labs(westMin) % 60);
    if (aM == 0) snprintf(out, n, "<%c%02d>%d", sign, aH, wh);
    else         snprintf(out, n, "<%c%02d%02d>%d:%02d", sign, aH, aM, wh, wm);
}

// Ask the network where it is. ONE copy of the lookup, shared by the two callers below,
// because they differ only in what they do afterwards: the Settings item reboots to apply,
// and the boot-time retry must not. Fills lat/lon and records the city in recents and the
// timezone in NVS — both of those belong to the lookup rather than to either caller, since
// they are true the moment the answer arrives however it gets applied.
//
// Returns false on any failure, having changed nothing but possibly the timezone.
static bool ip_lookup_location(double &lat, double &lon) {
    if (WiFi.status() != WL_CONNECTED) return false;
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(4000);
    http.setTimeout(6000);
    // Ask for `offset` (UTC offset in seconds) alongside the position so the clock's
    // timezone follows the located region, not just the map centre.
    if (!http.begin(client, "http://ip-api.com/json/?fields=status,message,city,region,lat,lon,offset")) return false;
    const int code = http.GET();
    if (code != 200) { http.end(); return false; }
    String body = http.getString();
    http.end();
    JsonDocument doc;
    if (deserializeJson(doc, body)) return false;
    if (String((const char *)(doc["status"] | "")) != "success") return false;
    const double la = doc["lat"] | 1000.0;
    const double lo = doc["lon"] | 1000.0;
    if (!(la >= -90 && la <= 90 && lo >= -180 && lo <= 180)) return false;

    const char *city   = doc["city"]   | "";
    const char *region = doc["region"] | "";
    if (city[0]) {
        char nm[40];
        snprintf(nm, sizeof(nm), "%s%s%s", city, region[0] ? ", " : "", region);
        host_recents_add(nm, la, lo);            // remember where we landed
        persist_location_name(nm);               // and what it is called
    }
    // Derive + persist the timezone, so the clock reads local wherever this landed.
    const long off = doc["offset"] | 0x7FFFFFFFL;
    if (off != 0x7FFFFFFFL && off >= -50400 && off <= 50400) {
        char tz[24];
        posix_tz_from_offset(off, tz, sizeof(tz));
        g_tz = tz;
        Preferences p;
        p.begin("capsuleradar", false);
        p.putString("tz", tz);
        p.end();
        Serial.printf("[locate] tz offset %lds -> %s\n", off, tz);
    }
    lat = la; lon = lo;
    return true;
}

// A position from Orb Studio, over the cable. UX-025 says the Orb has two location inputs,
// the network it joins and a place the owner picks; this is the second one, picked on the
// computer that is already plugged in rather than typed a letter at a time on the dial.
//
// It exists because IP geolocation is only as good as the ISP. It put one builder fifty
// kilometres away in the wrong county, watching London's traffic from Herefordshire, and
// CanadianAvenger's old ISP would have put him in Montreal while he sat in Toronto. A
// browser can do far better: it has WiFi positioning, and it knows its own timezone, which
// the IP lookup only ever guessed at from the same wrong place.
//
// NO RESTART, unlike Settings > Location, and that is the point of doing it here. Somebody
// is standing in Studio with a cable in their hand; taking the device out of service would
// drop the serial session they are using and leave the page hunting for an Orb that is
// rebooting. persist_location() and apply_location_live() exist precisely so a location can
// be applied without a restart, and the boot-time lookup already uses them that way.
void host_set_location_from_studio(const char *name, double lat, double lon,
                                   long tzOffsetSec, bool haveTz) {
    if (name && name[0]) { host_recents_add(name, lat, lon); persist_location_name(name); }
    // The browser's own timezone, which beats the IP lookup's guess for the same reason the
    // position does. Stored the same way and in the same format; the clock reads local from
    // the next second, with no restart, because tzset() is all that stands behind it.
    if (haveTz && tzOffsetSec >= -50400 && tzOffsetSec <= 50400) {
        char tz[24];
        posix_tz_from_offset(tzOffsetSec, tz, sizeof(tz));
        g_tz = tz;
        Preferences p;
        p.begin("capsuleradar", false);
        p.putString("tz", tz);
        p.end();
        setenv("TZ", g_tz.c_str(), 1);
        tzset();
        Serial.printf("[studio] tz offset %lds -> %s\n", tzOffsetSec, tz);
    }
    persist_location(lat, lon);
    apply_location_live(lat, lon);
    Serial.printf("[studio] location set to %.5f,%.5f%s%s\n", lat, lon,
                  (name && name[0]) ? " " : "", (name && name[0]) ? name : "");
}

// Settings > Location > Current, and the tail of first-boot WiFi setup. Somebody asked for
// this, so applying it by restarting is honest and is announced by the countdown inside
// host_set_location(). Returns false only if the lookup failed, in which case it has not
// rebooted and the caller still has a screen to put a message on.
bool host_locate_current() {
    double lat = 0, lon = 0;
    if (!ip_lookup_location(lat, lon)) return false;
    host_set_location(lat, lon);   // saves + reboots — does not return
    return true;
}

// The same lookup, for a device that has never had a location established: one attempt per
// boot, applied WITHOUT a restart. Nobody asked for this one, so it may not take the device
// out of service to apply itself (UX-048) — persist_location() and apply_location_live()
// exist to make that possible.
//
// This is the path that stops a failed first-boot lookup from being permanent. Before it,
// a stranger whose network blocked the lookup during setup sat on the compiled default
// forever, with no retry and nothing on the dial admitting the position was a guess.
static void host_locate_if_unset() {
    if (g_locationSet) return;
    double lat = 0, lon = 0;
    if (!ip_lookup_location(lat, lon)) {
        Serial.println("[locate] no location set and the lookup failed; "
                       "the scope will say so until one is picked in Settings");
        return;
    }
    persist_location(lat, lon);
    apply_location_live(lat, lon);
    Serial.printf("[locate] located to %.4f, %.4f without a restart\n", lat, lon);
}

// Free city search (Open-Meteo geocoding, no key). Fills names/lats/lons with up to
// maxN matches for the query; returns the count. Runs synchronously (~1s).
int host_geocode(const char *query, char names[][40], double *lats, double *lons, int maxN) {
    if (WiFi.status() != WL_CONNECTED || !query || strlen(query) < 2) return 0;
    // Percent-encode anything that is not plainly safe in a query value. It used to encode
    // the space and pass everything else through, which was fine until the search keyboard
    // gained a comma (settings_view.cpp) and "Leeds, UT" started arriving here.
    String q;
    for (const char *p = query; *p; ++p) {
        const unsigned char c = (unsigned char)*p;
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') q += (char)c;
        else { char esc[4]; snprintf(esc, sizeof(esc), "%%%02X", c); q += esc; }
    }
    // Plain HTTP for the same memory reason as the ADS-B and weather feeds; see the
    // ADSB_PRIMARY_TLS notes in config.h. This is a place-name lookup with no credentials.
    String url = "http://geocoding-api.open-meteo.com/v1/search?name=" + q +
                 "&count=" + String(maxN) + "&language=en&format=json";
    WiFiClient client;
    HTTPClient http;
    http.setConnectTimeout(4000);
    http.setTimeout(6000);
    if (!http.begin(client, url)) return 0;
    if (http.GET() != 200) { http.end(); return 0; }
    String body = http.getString();
    http.end();
    JsonDocument doc;
    if (deserializeJson(doc, body)) return 0;
    JsonArrayConst results = doc["results"].as<JsonArrayConst>();
    int n = 0;
    for (JsonObjectConst r : results) {
        if (n >= maxN) break;
        const char *name   = r["name"]   | "";
        const char *admin1 = r["admin1"] | "";
        const char *cc     = r["country_code"] | "";
        const char *sub    = admin1[0] ? admin1 : cc;
        snprintf(names[n], 40, "%s%s%s", name, sub[0] ? ", " : "", sub);
        lats[n] = r["latitude"]  | 1000.0;
        lons[n] = r["longitude"] | 1000.0;
        if (lats[n] <= 90 && lats[n] >= -90) n++;
    }
    return n;
}

// ---- recent cities (small list persisted in NVS, survives the reboot on location change) ----
static const int RECENTS_MAX = 8;

int host_recents_get(char names[][40], double *lats, double *lons, int maxN) {
    Preferences p;
    p.begin("capsuleradar", true);
    String blob = p.getString("recents", "");
    p.end();
    if (blob.length() == 0) return 0;
    JsonDocument doc;
    if (deserializeJson(doc, blob)) return 0;
    JsonArrayConst arr = doc.as<JsonArrayConst>();
    int n = 0;
    for (JsonObjectConst r : arr) {
        if (n >= maxN) break;
        snprintf(names[n], 40, "%s", (const char *)(r["n"] | ""));
        lats[n] = r["la"] | 1000.0;
        lons[n] = r["lo"] | 1000.0;
        if (names[n][0] && lats[n] <= 90 && lats[n] >= -90) n++;
    }
    return n;
}

void host_recents_add(const char *name, double lat, double lon) {
    if (!name || !name[0]) return;
    char   names[RECENTS_MAX][40];
    double lats[RECENTS_MAX], lons[RECENTS_MAX];
    const int n = host_recents_get(names, lats, lons, RECENTS_MAX);
    JsonDocument doc;
    JsonArray arr = doc.to<JsonArray>();
    { JsonObject o = arr.add<JsonObject>(); o["n"] = name; o["la"] = lat; o["lo"] = lon; }
    int count = 1;
    for (int i = 0; i < n && count < RECENTS_MAX; ++i) {
        if (strcmp(names[i], name) == 0) continue;      // the new front entry already covers it
        JsonObject o = arr.add<JsonObject>();
        o["n"] = names[i]; o["la"] = lats[i]; o["lo"] = lons[i];
        count++;
    }
    String out;
    serializeJson(doc, out);
    Preferences p;
    p.begin("capsuleradar", false);
    p.putString("recents", out);
    p.end();
}

// Like host_set_location but records the named city in the recents list first (then reboots).
void host_set_location_named(const char *name, double lat, double lon) {
    host_recents_add(name, lat, lon);
    persist_location_name(name);
    host_set_location(lat, lon);
}

// --- On-device WiFi setup (Settings > WiFi) --------------------------------------
// Lets the user scan/select/enter-password entirely from the knob+touchscreen, no
// phone or captive portal needed. Scanning is async (WiFi.scanNetworks(true)) so it
// never blocks the UI thread; settings_view.cpp polls host_wifi_scan_result() from a
// timer. Connecting hands off cleanly from WiFiManager's non-blocking portal, then
// mirrors WiFiManager's own approach on success: reboot for a clean start, since this
// chip's WiFi/web/mDNS stack doesn't reliably hot-swap networks in place.
void host_wifi_scan_start() { WiFi.scanNetworks(true /*async*/); }

// Returns: -1 = scan still running, -2 = scan failed, >=0 = number of networks written.
// Deduplicates repeated SSIDs (multiple access points/bands) to the strongest signal.
int host_wifi_scan_result(char names[][33], int8_t *rssi, bool *isOpen, int maxN) {
    const int16_t n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return -1;
    if (n == WIFI_SCAN_FAILED || n < 0) return -2;
    int count = 0;
    for (int i = 0; i < n && count < maxN; ++i) {
        String ssid = WiFi.SSID(i);
        if (ssid.length() == 0) continue;
        int dupIdx = -1;
        for (int j = 0; j < count; ++j) if (strcmp(names[j], ssid.c_str()) == 0) { dupIdx = j; break; }
        const int8_t r = (int8_t)WiFi.RSSI(i);
        if (dupIdx >= 0) { if (r > rssi[dupIdx]) rssi[dupIdx] = r; continue; }   // keep the stronger AP
        snprintf(names[count], 33, "%s", ssid.c_str());
        rssi[count] = r;
        isOpen[count] = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
        count++;
    }
    return count;
}

// TRY a network without committing to it. The credentials are a candidate until the Orb has
// actually associated; host_wifi_commit_credentials() below is what makes them permanent.
//
// WiFi.persistent() is the whole fix. Its default on this core is TRUE, so WiFi.begin()
// writes the SSID and password into the driver's own NVS (nvs.net80211) AT THE CALL, before
// a single packet is exchanged — on intent, with no fact behind it. Pressing OK on a
// neighbour's network with a wrong password therefore destroyed the working network the
// owner already had, and a power cycle brought the Orb back asking to be set up again. That
// is UX-021: setup, once completed, stays completed, and a mistyped password is a weaker
// event than the power loss and firmware updates that requirement already survives.
//
// This is the SECOND time this exact fault has shipped. main.cpp's own comment dated
// 2026-08-15 records the first: a secrets.h fallback called WiFi.begin() at boot, "it
// overwrote the user's real saved network on EVERY boot... the device came up in the config
// portal with its good credentials already gone." That call site was fixed and the lesson
// written down. This one reintroduced it from Settings, because the lesson lived in a
// comment beside the old caller rather than in the function every caller goes through.
// Copy whatever network is currently stored into OUR namespace, before anything is allowed
// to disturb it. Restored by host_wifi_restore_credentials() if the attempt fails.
//
// This exists because the previous fix did not work and cost its owner a second setup. That
// one set WiFi.persistent(false) before WiFi.begin(), on the understanding that begin()
// would then leave the stored config alone. Whatever the driver actually does, it is not
// that: a failed attempt against a neighbour's network still destroyed a working one.
//
// So this does not reason about the driver at all. capsuleradar is our namespace and nothing
// in the WiFi stack touches it, so a copy kept there survives whatever begin() decides to do
// to nvs.net80211. The password is written alongside the SSID; it already lives in plain
// form in the driver's own namespace on the same flash, so this moves no secret anywhere it
// was not already, and it is never logged.
static void wifi_backup_credentials() {
    wifi_config_t cur = {};
    if (esp_wifi_get_config(WIFI_IF_STA, &cur) != ESP_OK) return;
    if (cur.sta.ssid[0] == '\0') return;          // nothing stored yet, nothing to protect
    Preferences p;
    p.begin("capsuleradar", false);
    p.putString("wifiBakSsid", (const char *)cur.sta.ssid);
    p.putString("wifiBakPass", (const char *)cur.sta.password);
    p.end();
    Serial.printf("[wifi] stored network '%s' backed up before the attempt\n",
                  (const char *)cur.sta.ssid);
}

// Put it back. Called when an attempt fails or times out, so a wrong password on somebody
// else's network can never cost the owner the network they had.
static void wifi_restore_credentials() {
    Preferences p;
    p.begin("capsuleradar", true);
    const String ssid = p.getString("wifiBakSsid", "");
    const String pass = p.getString("wifiBakPass", "");
    p.end();
    if (ssid.isEmpty()) return;
    WiFi.persistent(true);
    WiFi.begin(ssid.c_str(), pass.c_str());
    Serial.printf("[wifi] attempt failed; restored '%s'\n", ssid.c_str());
}

static void wifi_clear_backup() {
    Preferences p;
    p.begin("capsuleradar", false);
    p.remove("wifiBakSsid");
    p.remove("wifiBakPass");
    p.end();
}

// The stored network's NAME, for ?orb wifisaved. Never the password: the point of the
// command is to let a failed attempt be tested without a reboot and without anybody having
// to read a secret off a screen or a serial line.
void host_wifi_saved_ssid(char *out, size_t n) {
    wifi_config_t cur = {};
    out[0] = '\0';
    if (esp_wifi_get_config(WIFI_IF_STA, &cur) == ESP_OK)
        snprintf(out, n, "%s", (const char *)cur.sta.ssid);
}

void host_wifi_restore_saved() { wifi_restore_credentials(); }
void host_wifi_forget_backup() { wifi_clear_backup(); }

void host_wifi_connect(const char *ssid, const char *pass) {
    if (g_wm.getConfigPortalActive()) g_wm.stopConfigPortal();   // hand off cleanly
    wifi_backup_credentials();   // the actual protection; see above
    WiFi.persistent(false);      // belt as well as braces, on the chance it does help
    WiFi.begin(ssid, pass);
}

// Now it is true, so now it is written. Called only once the association has actually
// succeeded, which is the fact the write was missing before.
//
// Re-begins with persistence on rather than reaching into the driver's NVS directly: the
// device is already associated with this exact network, so this is cheap, and it is the one
// path the Arduino core documents. The short wait afterwards is because a re-begin can drop
// the link for a moment, and the caller's very next act is either an HTTP location lookup or
// a reboot — neither of which wants to run through a reconnect.
void host_wifi_commit_credentials(const char *ssid, const char *pass) {
    wifi_clear_backup();     // it took, so there is nothing left to fall back to
    WiFi.persistent(true);
    WiFi.begin(ssid, pass);
    const uint32_t until = millis() + 3000;
    while (WiFi.status() != WL_CONNECTED && millis() < until) delay(50);
    Serial.printf("[wifi] credentials committed for %s (link %s)\n",
                  ssid, WiFi.status() == WL_CONNECTED ? "up" : "still settling");
}

// 0 = still connecting, 1 = connected, 2 = failed/rejected.
int host_wifi_connect_status() {
    const wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) return 1;
    if (st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL) return 2;
    return 0;
}

// Called on a successful manual connect: reboot shortly after, mirroring
// g_wm.setSaveConfigCallback() — same reasoning (clean web/mDNS start). Also clears the
// post-Reset "needs setup" flag (see host_factory_reset()) so the next boot is normal.
void host_wifi_connected_reboot() {
    Preferences p;
    p.begin("capsuleradar", false);
    p.putBool("needsWifiSetup", false);
    p.end();
    g_rebootAtMs = millis() + 1500;
}

// ----------------------------- WiFi setup over the cable ------------------------
//
// The same join the Settings screen runs with the knob, driven from Orb Studio instead:
// the owner is sitting at a computer with the cable in, so the network name and password
// come off a keyboard. Same protection as the knob path: the candidate is tried with
// persistence off, the previous network is backed up first, and only an association that
// actually happened is written. On success the Orb finds its location and restarts, which
// is what the first-boot prompt does. Polled by orb_link's "wifi-join-status".
static bool     g_sjActive = false;
static uint32_t g_sjStartMs = 0;
static char     g_sjSsid[33] = "";
static char     g_sjPass[65] = "";
static int      g_sjResult = 0;   // 0 joining, 1 joined (restart coming), 2 failed
static char     g_sjWhy[48] = "";

static bool serial_wifi_join(const char *ssid, const char *pass) {
    if (!ssid || !*ssid || strlen(ssid) > 32 || (pass && strlen(pass) > 64)) return false;
    if (g_sjActive) return false;
    snprintf(g_sjSsid, sizeof(g_sjSsid), "%s", ssid);
    snprintf(g_sjPass, sizeof(g_sjPass), "%s", pass ? pass : "");
    g_sjActive = true; g_sjResult = 0; g_sjWhy[0] = '\0';
    g_sjStartMs = millis();
    host_wifi_connect(g_sjSsid, g_sjPass);
    Serial.printf("[wifi] joining '%s' by request over the cable\n", g_sjSsid);
    return true;
}
static int serial_wifi_join_status(const char **why) { *why = g_sjWhy; return g_sjActive ? 0 : g_sjResult; }

static void serial_wifi_join_tick() {
    if (!g_sjActive) return;
    int st = host_wifi_connect_status();
    if (st == 0 && millis() - g_sjStartMs > 20000) st = 2;   // the knob path's own bound
    if (st == 0) return;
    g_sjActive = false;
    if (st == 1) {
        host_wifi_commit_credentials(g_sjSsid, g_sjPass);
        g_sjResult = 1;
        Serial.printf("[wifi] joined '%s' over the cable; locating, then restarting\n", g_sjSsid);
        // Location first, the way the first-boot prompt does it; that call restarts the
        // Orb itself on success and only returns when the lookup failed.
        if (!host_locate_current()) host_wifi_connected_reboot();
    } else {
        host_wifi_restore_saved();
        g_sjResult = 2;
        snprintf(g_sjWhy, sizeof(g_sjWhy), "could not join, check the password");
        Serial.printf("[wifi] join of '%s' failed; previous network restored\n", g_sjSsid);
    }
    g_sjPass[0] = '\0';   // never kept longer than the attempt
}

// ----------------------------- configuration web --------------------------------
static WebServer g_web(80);

// The Orb's own front page at http://theorb.local/. What a person should find here: what
// this Orb is running and wearing, and the two things the browser can do for it that the
// knob cannot (install a downloaded theme file, update the firmware over WiFi). The page
// that used to be here was Capsule Radar's configuration form, renamed, with a map to
// drag, a palette picker and a dozen radar knobs that Orb Studio and the Settings screen
// now own; the first stranger to build one found it and asked, reasonably, whether it was
// meant to be there (CanadianAvenger, 2026-09-14). It is not gone, because its endpoints
// are still what the Settings screen calls and Zion still uses the form to poke at a
// device: it lives at /legacy, unadvertised.
//
// Streamed, not assembled. This built the whole page in an Arduino String with
// reserve(2600).
//
// The fault, as observed on 2.16.63: that String came out of the ~320 KB INTERNAL heap,
// which by the time a custom theme is up is fragmented into crumbs, and the page failed in
// SILENCE — Arduino String reports an exhausted heap by quietly truncating, and send() then
// posts the truncation as a 200. Confirmed by curl against a themed Orb: /health answered
// and / did not, the only difference between them being that /health builds into a
// 420-byte stack buffer and asks the heap for nothing. Measured at the time: 2.3 KB free
// internal with a 628-byte largest block.
//
// 2.16.65 lowered the extmem threshold to 512, so a 2.6 KB String now lands in PSRAM and
// the original would most likely survive. This stays, for two reasons that do not depend
// on that number: a page assembled in a heap buffer costs memory proportional to the page
// and this one costs none at all (the static halves stream straight out of flash, and the
// largest allocation is a 200-byte stack row), and silent truncation remains the failure
// mode if it ever is short. It is also how /install has always served its own page.
//
// The body now goes out in chunks straight from flash, so the largest internal block this
// page needs is the ~200-byte row below rather than the whole document. Nothing here
// allocates proportionally to the page any more.
static const char ROOT_HEAD[] PROGMEM =
    "<!DOCTYPE html><html><head><meta charset=utf-8>"
    "<meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>The Orb</title><style>"
    "body{background:#f5f5f4;color:#2a2622;font-family:system-ui,-apple-system,sans-serif;margin:0 auto;padding:28px 20px;max-width:520px}"
    "h1{font-size:26px;margin:0 0 4px;letter-spacing:-.02em}.sub{color:#7a7570;margin:0 0 22px}"
    ".card{background:#fff;border:1px solid #e0e0df;border-radius:14px;padding:16px 18px;margin-bottom:14px}"
    "dl{display:grid;grid-template-columns:auto 1fr;gap:6px 16px;margin:0;font-size:15px}dt{color:#7a7570}dd{margin:0}"
    "a.b{display:block;padding:12px 14px;border:1px solid #e0e0df;border-radius:10px;color:#2a2622;text-decoration:none;margin-top:8px;font-weight:500}"
    "a.b:hover{border-color:#a65e3f;color:#a65e3f}small{color:#7a7570;display:block;margin-top:14px;line-height:1.5}"
    "</style></head><body>"
    "<h1>The Orb</h1><p class=sub>This Orb, over your WiFi</p>"
    "<div class=card><dl>";

static const char ROOT_TAIL[] PROGMEM =
    "</dl></div>"
    "<div class=card>"
    "<a class=b href='/install'>Install a theme file</a>"
    // Upstream 2.16.64 guarded this link: with no OTA partition the page it points at
    // 404s, so advertising it is a lie. Preserved here because this function moved into a
    // PROGMEM literal in the same release — string-literal concatenation takes a #if
    // perfectly well, so the guard survives the move intact.
#if ORB_OTA_ENABLED
    "<a class=b href='/update'>Update the firmware over WiFi</a>"
#endif
    "<a class=b href='/health'>Health readout</a>"
    "</div>"
    "<small>Everything else is set on the Orb itself, with the knob, under Settings: location, "
    "units, range, brightness, when the screen dims, sound, WiFi. What the screens look like is "
    "designed in Orb Studio and installed from there over the cable, or as a file through the "
    "link above.</small>"
    "</body></html>";

static void handleRoot() {
    // CONTENT_LENGTH_UNKNOWN puts the reply in chunked transfer encoding, which is what
    // lets the body leave in pieces without knowing the total up front.
    g_web.setContentLength(CONTENT_LENGTH_UNKNOWN);
    g_web.send(200, "text/html", "");
    g_web.sendContent_P(ROOT_HEAD);
    char row[200];
    snprintf(row, sizeof(row), "<dt>Firmware</dt><dd>%s</dd><dt>Wearing</dt><dd>%s</dd><dt>Address</dt><dd>%s</dd>",
             FW_VERSION, theme_style::themeLabel(), WiFi.localIP().toString().c_str());
    // The (ptr, len) overloads throughout, never the String ones: sendContent(const char *)
    // converts through an Arduino String, which is an internal-heap allocation and exactly
    // what this page is being moved off.
    g_web.sendContent(row, strlen(row));
    g_web.sendContent_P(ROOT_TAIL);
    g_web.sendContent("", 0);    // the zero-length chunk that ends a chunked body
}

static void handleLegacyConfig() {
    const int th = radar::theme();
    const int ranges[] = {10, 15, 25, 30, 50, 100, 150, 250};
    // The value submitted stays in km (the device works in km); only the label is shown in
    // the user's chosen distance unit so the config page matches the screen.
    const float    ufac  = (g_units == 0) ? 0.539957f : (g_units == 2 ? 0.621371f : 1.0f);
    const char    *uname = (g_units == 0) ? "nm" : (g_units == 2 ? "mi" : "km");
    String ropts;
    for (int r : ranges) {
        char o[72];
        snprintf(o, sizeof(o), "<option value=%d%s>%.0f %s</option>",
                 r, (r == (int)(g_settings.rangeKm + 0.5f)) ? " selected" : "", r * ufac, uname);
        ropts += o;
    }
    String topts;
    for (int i = 0; i < THEME_COUNT; ++i) {
        char o[80];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == th ? " selected" : "", radar::themeName(i));
        topts += o;
    }
    const int idleSecs[] = {10, 20, 30, 60, 120, 300, 1800, 3600, 7200, 14400, 28800};
    const int curIdle = (int)(g_idleDimMs / 1000);
    String iopts;
    for (int sV : idleSecs) {
        char lbl[16];
        if      (sV < 60)   snprintf(lbl, sizeof(lbl), "%d s", sV);
        else if (sV < 3600) snprintf(lbl, sizeof(lbl), "%d min", sV / 60);
        else                snprintf(lbl, sizeof(lbl), "%d h", sV / 3600);
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", sV, sV == curIdle ? " selected" : "", lbl);
        iopts += o;
    }
    { char o[64]; snprintf(o, sizeof(o), "<option value=0%s>Never</option>", curIdle == 0 ? " selected" : ""); iopts += o; }
    const char *unames[] = {"Aviation (ft, kt, nm)", "Metric (m, km/h, km)", "Imperial (ft, mph, mi)"};
    String uopts;
    for (int i = 0; i < 3; ++i) {
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == g_units ? " selected" : "", unames[i]);
        uopts += o;
    }
    const char *tlnames[] = {"Off", "Short", "Medium", "Long"};
    String tlopts;
    for (int i = 0; i < 4; ++i) {
        char o[64];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == g_trailLen ? " selected" : "", tlnames[i]);
        tlopts += o;
    }
    const int mxvals[] = {4, 6, 8, 10, 12};          // max aircraft on the scope (<= feed cap)
    String mxopts;
    for (int mv : mxvals) {
        char o[64];
        snprintf(o, sizeof(o), "<option value=%d%s>%d</option>", mv, mv == g_maxAc ? " selected" : "", mv);
        mxopts += o;
    }
    // minimum-altitude filter options (stored in ft; labels show ft + km for clarity)
    const struct { int ft; const char *lbl; } mavals[] = {
        {0, "Off"}, {5000, "&gt; 5,000 ft (1.5 km)"}, {10000, "&gt; 10,000 ft (3 km)"},
        {20000, "&gt; 20,000 ft (6 km)"}, {33000, "&gt; 33,000 ft (10 km)"},
    };
    String maopts;
    for (auto &mv : mavals) {
        char o[96];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", mv.ft, mv.ft == g_minAltFt ? " selected" : "", mv.lbl);
        maopts += o;
    }
    const char *anames[] = {"Off", "Emergencies only", "New aircraft + emergencies"};
    String aopts;
    for (int i = 0; i < 3; ++i) {
        char o[80];
        snprintf(o, sizeof(o), "<option value=%d%s>%s</option>", i, i == g_alertMode ? " selected" : "", anames[i]);
        aopts += o;
    }
    const int proxUnit[] = {0, 2, 5, 10, 25};   // 0 = off; rest in the user's distance unit
    String popts;
    for (int pv : proxUnit) {
        const float pkm = (pv == 0) ? 0.0f : (pv / ufac);   // user unit -> km (value submitted)
        const bool  sel = (pv == 0) ? (g_proximityKm <= 0.0f) : (fabsf(g_proximityKm - pkm) < 0.4f);
        char lbl[24];
        if (pv == 0) snprintf(lbl, sizeof(lbl), "Off");
        else         snprintf(lbl, sizeof(lbl), "%d %s", pv, uname);
        char o[80];
        snprintf(o, sizeof(o), "<option value=%.3f%s>%s</option>", pkm, sel ? " selected" : "", lbl);
        popts += o;
    }
    String tzopts;   // time-zone dropdown (value = index into TZOPTS; mapped to POSIX TZ on save)
    for (int i = 0; i < TZOPTS_N; ++i) {
        char o[128];
        snprintf(o, sizeof(o), "<option value=%d data-off=%d data-dst=%d%s>%s</option>",
                 i, TZOPTS[i].offMin, TZOPTS[i].dst, g_tz == TZOPTS[i].tz ? " selected" : "", TZOPTS[i].label);
        tzopts += o;
    }
    static const size_t BUFSZ = 10240;
    // PSRAM: keep this big page buffer off the scarce internal heap (the contiguous RAM
    // mbedTLS needs).
    //
    // Retried, and loud when it fails. This was `static char *buf = ps_malloc(BUFSZ)`
    // followed by `if (!buf) return;`, which is two faults in two lines. The bare return
    // sent NO HTTP RESPONSE, so the browser sat there until its own timeout and the device
    // looked wedged rather than short of memory. And `static` cached the failure: one
    // unlucky allocation — a themed Orb mid-app-switch is the easy way to get one — meant
    // this page never worked again until a reboot, however much PSRAM freed up afterwards.
    // Allocate on each attempt until one succeeds, and otherwise SAY what was missing.
    static char *buf = nullptr;
    if (!buf) buf = (char *)ps_malloc(BUFSZ);
    if (!buf) {
        char why[192];
        snprintf(why, sizeof(why),
                 "out of memory for this page: wanted %u B of PSRAM, %u KB free, "
                 "largest block %u KB", (unsigned)BUFSZ,
                 (unsigned)(ESP.getFreePsram() / 1024),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024));
        Serial.printf("[web] /legacy: %s\n", why);
        g_web.send(503, "text/plain", why);
        return;
    }
    snprintf(buf, BUFSZ,
        "<!DOCTYPE html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>The Orb OS</title>"
        "<link rel=stylesheet href='https://unpkg.com/leaflet@1.9.4/dist/leaflet.css'>"
        "<script src='https://unpkg.com/leaflet@1.9.4/dist/leaflet.js'></script>"
        "<style>"
        "*{box-sizing:border-box}"
        "body{background:radial-gradient(circle at 50%% -10%%,#0a1f15,#04100a 70%%);color:#cdd6d1;"
        "font-family:system-ui,-apple-system,sans-serif;margin:0 auto;padding:20px;max-width:480px;min-height:100vh}"
        ".hd{display:flex;align-items:center;gap:12px;margin-bottom:16px}"
        ".dot{width:44px;height:44px;border-radius:50%%;border:2px solid #1dff86;position:relative;"
        "overflow:hidden;flex:0 0 auto;box-shadow:0 0 16px rgba(29,255,134,.4)}"
        ".dot::before{content:'';position:absolute;inset:0;animation:sw 3s linear infinite;"
        "background:conic-gradient(from 0deg,rgba(29,255,134,.65),transparent 55%%)}"
        "@keyframes sw{to{transform:rotate(360deg)}}"
        "h1{color:#1dff86;font-size:20px;margin:0}.sub{color:#6f8c7d;font-size:12px;margin:2px 0 0}"
        ".t{color:#1dff86;font-size:11px;letter-spacing:1.5px;text-transform:uppercase;margin-bottom:10px;opacity:.85}"
        "label{display:block;margin:12px 0 4px;color:#9affc8;font-size:13px}"
        "input,select{width:100%%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #2a4a39;"
        "background:#0c1a12;color:#eafff3;font-size:16px}"
        "input:focus,select:focus{outline:none;border-color:#1dff86;box-shadow:0 0 0 2px rgba(29,255,134,.18)}"
        "button{margin-top:16px;width:100%%;padding:12px;border:0;border-radius:8px;background:#1dff86;"
        "color:#04140b;font-weight:700;font-size:16px}button:active{opacity:.85}"
        ".w{background:#ffb23c}.card{background:rgba(10,20,14,.85);border:1px solid #1f3a2b;border-radius:14px;padding:16px;margin-bottom:14px}"
        ".ft{color:#5f7a6c;font-size:12px;text-align:center;margin-top:6px}.ft code{color:#9affc8}"
        ".ck{width:auto;display:inline;margin-right:8px;vertical-align:middle}"
        ".sec{background:#0c1a12!important;color:#1dff86!important;border:1px solid #2a4a39!important}"
        "#map{height:220px;border-radius:10px;margin:6px 0 8px;border:1px solid #2a4a39;z-index:0}"
        "</style></head><body>"
        "<div class=hd><div class=dot></div><div><h1>The Orb OS</h1><p class=sub>Live ADS-B radar &middot; configuration</p></div></div>"
        "<div class=card><div class=t>Location &amp; range</div><form method=POST action=/save>"
        "<label>Center point &mdash; tap the map or drag the pin</label>"
        "<div id=map></div>"
        "<label>Center latitude</label><input id=lat name=lat value='%.5f'>"
        "<label>Center longitude</label><input id=lon name=lon value='%.5f'>"
        // A "Use GPS for location" checkbox sat here on the -G board. Gone with the input
        // itself: the device has two location sources and no more (UX-025), and a fix that
        // quietly moved a location the owner had typed in was the manual one not winning.
        "<label>Display range</label><select name=range>%s</select>"
        "<label>Theme</label><select name=theme>%s</select>"
        "<label>Time zone</label><select name=tz>%s</select>"
        "<button>Save &amp; restart</button></form></div>"
        "<div class=card><div class=t>Display</div>"
        "<label>Brightness</label>"
        "<input type=range min=5 max=255 value='%d' oninput='b(this.value,0)' onchange='b(this.value,1)'>"
        "<label>Dim screen after</label><select onchange='d(this.value)'>%s</select>"
        "<label><input type=checkbox class=ck %s onchange='sw(this.checked)'>Show radar sweep</label>"
        "<label><input type=checkbox class=ck %s onchange='ap(this.checked)'>Show airports</label>"
        "<label><input type=checkbox class=ck %s onchange='hg(this.checked)'>Hide aircraft on the ground</label>"
        "<label>Minimum altitude</label><select onchange='ma(this.value)'>%s</select>"
        "<label><input type=checkbox class=ck %s onchange='mo(this.checked)'>Military aircraft only</label>"
        "<label>Aircraft trails</label><select onchange='tl(this.value)'>%s</select>"
        "<label>Max aircraft on screen</label><select onchange='mx(this.value)'>%s</select>"
        "<label><input type=checkbox class=ck %s onchange='bt(this.checked)'>Large text (restarts the device)</label>"
        "<label>Screen rotation (degrees clockwise)</label>"
        "<input type=number min=0 max=359 step=1 value='%d' onchange='ro(this.value)'>"
        "<label>Units</label><select onchange='u(this.value)'>%s</select></div>"
        "<div class=card><div class=t>Sound</div>"
        "<label>Volume</label>"
        "<input type=range min=0 max=100 value='%d' oninput='v(this.value,0)' onchange='v(this.value,1)'>"
        "<label><input type=checkbox class=ck %s onchange='m(this.checked)'>Mute alerts</label>"
        "<label>Alert on</label><select onchange='al(this.value)'>%s</select>"
        "<label>Proximity alert</label><select onchange='px(this.value)'>%s</select>"
        "<button type=button class=sec onclick='t()'>Test ping</button></div>"
        "<div class=card><div class=t>Network</div>"
        "<p style='color:#9affc8;font-size:13px;margin:0 0 4px'>Forget the saved WiFi and reopen the setup portal.</p>"
        "<form method=POST action=/wifi><button class=w>Reset WiFi</button></form></div>"
        // The "Firmware update" link only exists when there is an OTA partition to write
        // into; otherwise it would advertise a page that 404s.
#if ORB_OTA_ENABLED
        "<p class=ft>Reach me at <code>" ORB_MDNS_ADDR "</code> &middot; <a href=/update style='color:#9affc8'>Firmware update</a> &middot; v" FW_VERSION "</p>"
#else
        "<p class=ft>Reach me at <code>" ORB_MDNS_ADDR "</code> &middot; Update over USB &middot; v" FW_VERSION "</p>"
#endif
        "<script>"
        "var C=[%.5f,%.5f];var MAP=L.map('map').setView(C,10);"
        "L.tileLayer('https://tile.openstreetmap.org/{z}/{x}/{y}.png',{maxZoom:19,attribution:'(c) OpenStreetMap'}).addTo(MAP);"
        "var MK=L.marker(C,{draggable:true}).addTo(MAP);"
        "function S(p){document.getElementById('lat').value=p.lat.toFixed(5);document.getElementById('lon').value=p.lng.toFixed(5);}"
        "MK.on('dragend',function(){S(MK.getLatLng());});"
        "MAP.on('click',function(e){MK.setLatLng(e.latlng);S(e.latlng);});"
        "setTimeout(function(){MAP.invalidateSize();},300);"
        "function b(v,s){fetch('/bright?v='+v+(s?'&save=1':''))}"
        "function v(x,s){fetch('/vol?v='+x+(s?'&save=1':''))}"
        "function m(c){fetch('/vol?mute='+(c?1:0)+'&save=1')}"
        "function t(){fetch('/vol?test=1')}"
        "function d(v){fetch('/idle?v='+v+'&save=1')}"
        "function sw(c){fetch('/sweep?v='+(c?1:0)+'&save=1')}"
        "function ap(c){fetch('/airports?v='+(c?1:0)+'&save=1')}"
        "function hg(c){fetch('/ground?v='+(c?1:0)+'&save=1')}"
        "function ma(v){fetch('/altmin?v='+v+'&save=1')}"
        "function mo(c){fetch('/milonly?v='+(c?1:0)+'&save=1')}"
        "function tl(v){fetch('/trail?v='+v+'&save=1')}"
        "function mx(v){fetch('/maxac?v='+v+'&save=1')}"
        "function bt(c){fetch('/bigtext?v='+(c?1:0)+'&save=1')}"
        "function ro(v){fetch('/rotate?v='+v+'&save=1')}"
        "function u(v){fetch('/units?v='+v+'&save=1')}"
        "function al(v){fetch('/alerts?mode='+v+'&save=1')}"
        "function px(v){fetch('/alerts?prox='+v+'&save=1')}"
        // auto-pick the visitor's time zone from their browser clock (only if they haven't set one)
        "var TZSET=%d;(function(){if(TZSET)return;"
        "var d=new Date(),j=new Date(d.getFullYear(),0,1).getTimezoneOffset(),"
        "u=new Date(d.getFullYear(),6,1).getTimezoneOffset(),o=-Math.max(j,u),s=(j!=u)?1:0,"
        "e=document.querySelector('select[name=tz]'),b=-1,i;"
        "for(i=0;i<e.options.length;i++){if(+e.options[i].dataset.off===o&&+e.options[i].dataset.dst===s){b=i;break;}}"
        "if(b<0)for(i=0;i<e.options.length;i++){if(+e.options[i].dataset.off===o){b=i;break;}}"
        "if(b>=0)e.selectedIndex=b;})();</script></body></html>",
        g_settings.homeLat, g_settings.homeLon, ropts.c_str(), topts.c_str(),
        tzopts.c_str(),
        g_brightnessDay, iopts.c_str(), g_showSweep ? "checked" : "",
        g_showAirports ? "checked" : "", g_hideGround ? "checked" : "", maopts.c_str(), g_milOnly ? "checked" : "",
        tlopts.c_str(), mxopts.c_str(), g_bigText ? "checked" : "", g_rotation, uopts.c_str(),
        g_volume, g_muted ? "checked" : "", aopts.c_str(), popts.c_str(),
        g_settings.homeLat, g_settings.homeLon, (g_tz == TZ_STR ? 0 : 1));
    g_web.send(200, "text/html", buf);
}

// Nothing here used to say anything, in either direction. The page answered "Saved.
// Restarting..." and restarted whether or not a single value had been written, so a save
// that silently did nothing was indistinguishable from one that worked, and the only clue
// was the setting still being on its old value afterwards.
//
// Every branch reports itself now, and putDouble's return is actually read: it is a byte
// count, and zero means the store refused the write.
static void handleSave() {
    Preferences p;
    if (!p.begin("capsuleradar", false)) {
        Serial.println("[web] save: the settings store would not open; nothing written");
        g_web.send(500, "text/plain", "settings store unavailable");
        return;
    }
    Serial.printf("[web] save: %d argument(s)\n", g_web.args());
    for (int i = 0; i < g_web.args(); ++i)
        Serial.printf("[web]   %s = %s\n", g_web.argName(i).c_str(), g_web.arg(i).c_str());
    // Reject out-of-range coordinates so a typo can't leave the radar unusable.
    if (g_web.hasArg("lat")) {
        const double lat = g_web.arg("lat").toDouble();
        if (lat >= -90.0 && lat <= 90.0) {
            const size_t n = p.putDouble("homeLat", lat);
            Serial.printf("[web] save: homeLat=%.5f -> %u bytes\n", lat, (unsigned)n);
        } else {
            Serial.printf("[web] save: homeLat=%.5f out of range, ignored\n", lat);
        }
    }
    if (g_web.hasArg("lon")) {
        const double lon = g_web.arg("lon").toDouble();
        if (lon >= -180.0 && lon <= 180.0) {
            const size_t n = p.putDouble("homeLon", lon);
            Serial.printf("[web] save: homeLon=%.5f -> %u bytes\n", lon, (unsigned)n);
        } else {
            Serial.printf("[web] save: homeLon=%.5f out of range, ignored\n", lon);
        }
    }
    if (g_web.hasArg("range")) p.putFloat("rangeKm", g_web.arg("range").toFloat());
    if (g_web.hasArg("theme")) p.putInt("theme", g_web.arg("theme").toInt());
    if (g_web.hasArg("tz")) {
        const int i = g_web.arg("tz").toInt();
        if (i >= 0 && i < TZOPTS_N) p.putString("tz", TZOPTS[i].tz);
    }
    p.end();
    // The warning that used to be built here is gone with the thing it warned about. A
    // design could PIN the location, loadSettings() re-applied the pin on every boot, and
    // the coordinates typed into this box were written and immediately outranked — so this
    // page had to say "Saved" and then take it back in the next paragraph. Location is the
    // owner's now, no installed design can outrank it, and "Saved" is simply true.
    g_web.send(200, "text/html",
               "<meta http-equiv=refresh content='6;url=/'><body style='background:#06100a;"
               "color:#1dff86;font-family:sans-serif;padding:24px'>Saved. Restarting&hellip;</body>");
    delay(400);
    ESP.restart();
}

static void handleWifi() {
    g_web.send(200, "text/html",
        "<body style='background:#06100a;color:#ffb23c;font-family:sans-serif;padding:24px'>"
        "WiFi reset. Connect to the <b>The Orb Setup</b> network to reconfigure.</body>");
    delay(400);                     // let the response reach the browser
    // The driver stores the saved AP in its own NVS namespace ("nvs.net80211"). On Arduino
    // core 3.x both wm.resetSettings() and WiFi.disconnect(true,true) can silently no-op
    // (they fail once the driver is off), so v1.3.19's reset still reconnected. Erasing that
    // namespace directly is unconditional — it works whatever state the WiFi driver is in.
    g_wm.resetSettings();           // best-effort driver-level erase first...
    WiFi.disconnect(false, true);   // ...keep WiFi up so the erase can actually run
    delay(100);
    nvs_handle_t h;                 // ...then the guaranteed path: wipe the driver's namespace
    if (nvs_open("nvs.net80211", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    delay(300);                     // let NVS finish committing before the reboot
    ESP.restart();
}

static void handleBright() {
    if (g_web.hasArg("v")) {
        g_brightnessDay = constrain((int)g_web.arg("v").toInt(), 0, 255);
        applyBrightness();
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("bright", g_brightnessDay);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleVol() {
    if (g_web.hasArg("v"))    { g_volume = constrain((int)g_web.arg("v").toInt(), 0, 100); audio_set_volume(g_volume); }
    if (g_web.hasArg("mute")) { g_muted = g_web.arg("mute").toInt() != 0; audio_set_muted(g_muted); }
    if (g_web.hasArg("save")) {
        Preferences p;
        p.begin("capsuleradar", false);
        p.putInt("vol", g_volume);
        p.putBool("mute", g_muted);
        p.end();
    }
    if (g_web.hasArg("test")) {
        if (g_web.arg("test").toInt() == 2) audio_selftest();   // long tone, ignores mute
        else audio_play(AUDIO_NEW);
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleAlerts() {   // what triggers the alert sound (live)
    if (g_web.hasArg("mode")) g_alertMode   = constrain((int)g_web.arg("mode").toInt(), 0, 2);
    if (g_web.hasArg("prox")) {
        g_proximityKm = g_web.arg("prox").toFloat();   // km (0 = off)
        g_requeryKm = queryRadiusKm();                 // the query must cover the new alert circle
        g_requery = true;
    }
    if (g_web.hasArg("save")) {
        Preferences p;
        p.begin("capsuleradar", false);
        p.putInt("alertmode", g_alertMode);
        p.putFloat("proxkm", g_proximityKm);
        p.end();
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleIdle() {   // idle auto-dim timeout (seconds; 0 = never)
    if (g_web.hasArg("v")) {
        const long s = g_web.arg("v").toInt();
        g_idleDimMs = (s <= 0) ? 0 : (uint32_t)s * 1000;
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putUInt("idledim", g_idleDimMs);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleUnits() {   // measurement units preset (live re-render)
    if (g_web.hasArg("v")) {
        g_units = constrain((int)g_web.arg("v").toInt(), 0, 2);
        ui_set_units(g_units);
        ui_on_data_updated();                  // re-render card/list/stats in the new units
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("units", g_units);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleSweep() {   // show/hide the rotating sweep line (live)
    if (g_web.hasArg("v")) {
        g_showSweep = g_web.arg("v").toInt() != 0;
        radar::setSweepEnabled(g_showSweep);          // loop()/core 1: safe to touch LVGL
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("sweep", g_showSweep);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleTrail() {   // aircraft trail length 0/1/2/3 (live)
    if (g_web.hasArg("v")) {
        g_trailLen = constrain((int)g_web.arg("v").toInt(), 0, 3);
        radar::setTrailLength(g_trailLen);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("traillen", g_trailLen);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleAltMin() {   // minimum-altitude feed filter, ft (applies from the next poll)
    if (g_web.hasArg("v")) {
        g_minAltFt = constrain((int)g_web.arg("v").toInt(), 0, 60000);
        g_adsb.setMinAltFt((float)g_minAltFt);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("minalt", g_minAltFt);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleMilOnly() {   // military-only feed filter (applies from the next poll)
    if (g_web.hasArg("v")) {
        g_milOnly = g_web.arg("v").toInt() != 0;
        g_adsb.setMilitaryOnly(g_milOnly);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("milonly", g_milOnly);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleBigText() {   // accessibility: large fonts. Fonts are baked at UI creation,
    if (g_web.hasArg("v")) {    // so persist the flag and reboot cleanly to apply it.
        g_bigText = g_web.arg("v").toInt() != 0;
        Preferences p;
        p.begin("capsuleradar", false);
        p.putBool("bigtext", g_bigText);
        p.end();
        g_rebootAtMs = millis() + 1200;   // let this response reach the browser first
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleMaxAc() {   // max aircraft drawn on the scope (live)
    if (g_web.hasArg("v")) {
        g_maxAc = constrain((int)g_web.arg("v").toInt(), 1, ADSB_MAX_AIRCRAFT);
        radar::setMaxOnScreen(g_maxAc);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("maxac", g_maxAc);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleAirports() {   // show/hide airport markers (live)
    if (g_web.hasArg("v")) {
        g_showAirports = g_web.arg("v").toInt() != 0;
        radar::setAirportsEnabled(g_showAirports);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("airports", g_showAirports);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleGround() {   // hide/show on-ground aircraft (applies from the next feed poll)
    if (g_web.hasArg("v")) {
        g_hideGround = g_web.arg("v").toInt() != 0;
        g_adsb.setHideGround(g_hideGround);
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("hideground", g_hideGround);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

static void handleRotate() {   // arbitrary clockwise display rotation, applied live
    if (g_web.hasArg("v")) {
        g_rotation = constrain((int)g_web.arg("v").toInt(), 0, 359);
        display::setRotation((uint16_t)g_rotation);
        g_rotation = display::rotation();
        if (g_web.hasArg("save")) {
            Preferences p;
            p.begin("capsuleradar", false);
            p.putInt("rotDeg", g_rotation);
            p.end();
        }
    }
    g_web.send(200, "text/plain", "ok");
}

#if ORB_OTA_ENABLED
// ---- browser OTA: upload an app .bin over WiFi and self-flash ----
static void handleUpdatePage() {
    g_web.send(200, "text/html",
        "<!DOCTYPE html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>The Orb OS - Update</title><style>"
        "body{background:radial-gradient(circle at 50% -10%,#0a1f15,#04100a 70%);color:#cdd6d1;"
        "font-family:system-ui,sans-serif;margin:0 auto;padding:20px;max-width:480px;min-height:100vh}"
        "h1{color:#1dff86;font-size:20px}.card{background:rgba(10,20,14,.85);border:1px solid #1f3a2b;border-radius:14px;padding:16px}"
        "input,button{width:100%;box-sizing:border-box;padding:11px;border-radius:8px;margin-top:8px;font-size:16px}"
        "input{background:#0c1a12;color:#eafff3;border:1px solid #2a4a39}"
        "button{border:0;background:#1dff86;color:#04140b;font-weight:700}"
        "#bar{height:12px;background:#0c1a12;border-radius:6px;overflow:hidden;margin-top:14px;display:none}"
        "#fill{height:100%;width:0;background:#1dff86;transition:width .2s}#msg{margin-top:10px;color:#9affc8;font-size:13px}"
        "a{color:#1dff86}p{color:#9affc8;font-size:13px}"
        "</style></head><body><h1>Firmware update (OTA)</h1><div class=card>"
        "<p>Upload the <b>app firmware</b> <code>TheOrbOS-ota.bin</code> from the GitHub release. "
        "Do NOT use the merged flash image here.</p>"
        "<input type=file id=f accept='.bin'>"
        "<button onclick=u()>Update over WiFi</button>"
        "<div id=bar><div id=fill></div></div><div id=msg></div></div>"
        "<p style='text-align:center;margin-top:14px'><a href=/>&larr; Back to settings</a></p>"
        "<script>function u(){var f=document.getElementById('f').files[0];if(!f){return}"
        "var x=new XMLHttpRequest(),fd=new FormData();fd.append('f',f);"
        "document.getElementById('bar').style.display='block';"
        "x.upload.onprogress=function(e){if(e.lengthComputable)document.getElementById('fill').style.width=(e.loaded/e.total*100)+'%'};"
        "x.onload=function(){document.getElementById('msg').innerText=x.responseText+' - rebooting...'};"
        "x.onerror=function(){document.getElementById('msg').innerText='Upload failed'};"
        "x.open('POST','/update');x.send(fd);}</script></body></html>");
}

static void handleUpdateUpload() {
    HTTPUpload &up = g_web.upload();
    if (up.status == UPLOAD_FILE_START) {
        Serial.printf("[update] start: %s\n", up.filename.c_str());
        if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (Update.write(up.buf, up.currentSize) != up.currentSize) Update.printError(Serial);
    } else if (up.status == UPLOAD_FILE_END) {
        if (Update.end(true)) Serial.printf("[update] done: %u bytes\n", (unsigned)up.totalSize);
        else Update.printError(Serial);
    }
}
#endif  // ORB_OTA_ENABLED

// ---- theme file upload over WiFi -----------------------------------------
// POST /sdput?path=/themes/<slug>/<file>, multipart body, streamed to the microSD in
// chunks. Theme art no longer lives in the firmware binary (it stopped fitting: a
// detailed design needs several MB against a ~944 KB flash budget), so it has to reach
// the card some other way. The alternative was pulling the card out and using a reader
// on every push. The Orb is already on WiFi with a web server running, so Launch Kit
// POSTs the files here instead.
//
// No concurrency guard needed: g_web.handleClient() and every screen's SD decode both
// run inside loop() on core 1, so card access is serialised by construction. adsb_task
// (core 0) never touches SD.
static File   g_sdUpFile;
static bool   g_sdUpOk = false;
static String g_sdUpPath;

// Confined to /themes/. A malformed or hostile request must not be able to scribble
// over Spy Cam clips, road tiles, or anything else living on the card.
static bool sd_put_path_ok(const String &p) {
    return p.startsWith("/themes/") && p.indexOf("..") < 0 && p.length() > 8 && p.length() < 96;
}

// The Orb's own install page: pick a .orb file, watch it land on the card.
//
// This exists because Studio CANNOT push over the network. Studio is served over HTTPS, the
// Orb can only ever speak HTTP (there is not enough contiguous memory here for TLS), and a
// browser refuses to let a secure page call an insecure address. Turning the direction round
// solves it completely: an HTTP page on the Orb, talking to the Orb, upsets nobody. It also
// means an iPad or a phone can install a theme, which the USB cable can never do.
//
// The unpacking happens HERE, in the browser, not in C++. The file is a trivial container
// (see orb-bundle.ts) and the page POSTs its contents one at a time to /sdput, which already
// streams to the card. So a device with 320 KB of RAM never parses an archive, never holds a
// theme in memory, and this whole feature costs one static page and no new upload code.
static const char INSTALL_PAGE[] PROGMEM = R"HTML(<!doctype html><meta name=viewport content="width=device-width,initial-scale=1">
<title>My Orb</title><style>
*{box-sizing:border-box}
body{font:16px system-ui;margin:0;padding:22px 18px 60px;background:#101418;color:#e8edf2}
h1{font-size:20px;margin:0 0 2px}h2{font-size:12px;letter-spacing:.14em;text-transform:uppercase;color:#6a7480;margin:26px 0 10px}
p{color:#98a2ad;margin:4px 0 16px;line-height:1.5}
.row{display:flex;align-items:center;gap:10px;padding:12px 14px;border:1px solid #29323b;border-radius:12px;margin-bottom:8px;background:#161c22}
.row.on{border-color:#3c6338;background:#16211a}
.nm{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.tag{font-size:11px;padding:2px 8px;border-radius:999px;background:#22303a;color:#8fb98a;white-space:nowrap}
button,label.btn{font:14px system-ui;padding:7px 12px;border:1px solid #3a444f;border-radius:9px;background:none;color:#c7ced6;cursor:pointer}
button:hover,label.btn:hover{border-color:#e05a3a;color:#fff}
button:disabled{opacity:.4;cursor:default}
label.btn{display:inline-block}input[type=file]{display:none}
#log{margin-top:14px;font:13px ui-monospace,monospace;white-space:pre-wrap;color:#98a2ad}
.ok{color:#7ddb8a}.bad{color:#ff8a6a}
</style>
<h1>My Orb</h1>
<p id=sub>Loading…</p>

<h2>Install a theme</h2>
<p>Download a theme from Orb Studio, then choose the file here.</p>
<label class=btn>Choose a .orb file<input type=file accept=".orb" id=f></label>
<div id=log></div>

<h2>On this Orb</h2>
<div id=list></div>

<script>
const $=s=>document.querySelector(s), log=$('#log');
const say=(m,c)=>{const d=document.createElement('div');if(c)d.className=c;d.textContent=m;log.appendChild(d)};

async function refresh(){
 const r=await fetch('/themes.json',{cache:'no-store'}); const d=await r.json();
 const box=$('#list'); box.textContent='';
 for(const t of d.themes){
  const worn = t.slug===d.active;
  const row=document.createElement('div'); row.className='row'+(worn?' on':'');
  const nm=document.createElement('span'); nm.className='nm'; nm.textContent=t.name; row.appendChild(nm);
  if(worn){ const g=document.createElement('span'); g.className='tag'; g.textContent='Wearing this'; row.appendChild(g); }
  else{
   const w=document.createElement('button'); w.textContent='Wear'; w.onclick=async()=>{
    w.disabled=true; await fetch('/theme?slug='+encodeURIComponent(t.slug));
    // The Orb reboots into the theme, so there is nothing useful to wait for here.
    nm.textContent=t.name+' — switching, the Orb is restarting';
   }; row.appendChild(w);
   const x=document.createElement('button'); x.textContent='Delete'; x.onclick=async()=>{
    if(x.textContent==='Delete'){ x.textContent='Really delete?'; return; }
    x.disabled=true;
    const rr=await fetch('/themedel?slug='+encodeURIComponent(t.slug),{method:'POST'});
    if(rr.ok) refresh(); else { x.textContent=await rr.text(); }
   }; row.appendChild(x);
  }
  box.appendChild(row);
 }
 $('#sub').textContent=d.themes.length+(d.themes.length===1?' theme':' themes')+' on the card. It cannot delete the one it is wearing — switch first.';
}
refresh();

$('#f').onchange=async e=>{
 const file=e.target.files[0]; if(!file) return; log.textContent='';
 try{
  const buf=new Uint8Array(await file.arrayBuffer());
  const v=new DataView(buf.buffer),dec=new TextDecoder();
  if(dec.decode(buf.subarray(0,8))!=='ORBTHM01') throw new Error('That is not an Orb theme file.');
  let at=8;
  const sl=v.getUint16(at,true);at+=2;
  const slug=dec.decode(buf.subarray(at,at+sl));at+=sl;
  const n=v.getUint16(at,true);at+=2;
  const items=[];
  for(let i=0;i<n;i++){
   const nl=v.getUint16(at,true);at+=2;
   const name=dec.decode(buf.subarray(at,at+nl));at+=nl;
   const dl=v.getUint32(at,true);at+=4;
   items.push({name,data:buf.subarray(at,at+dl)});at+=dl;
  }
  // _installed LAST, always. The Orb only counts a folder that has it, so a transfer that
  // dies halfway leaves an invisible folder rather than a half-broken theme in the picker.
  items.sort((a,b)=>(a.name==='_installed')-(b.name==='_installed'));
  say('Installing '+items.length+' files');
  for(let i=0;i<items.length;i++){
   const it=items[i];
   const fd=new FormData();
   fd.append('f',new Blob([it.data]),it.name);
   const r=await fetch('/sdput?path=/themes/'+encodeURIComponent(slug)+'/'+encodeURIComponent(it.name),{method:'POST',body:fd});
   if(!r.ok) throw new Error(it.name+' failed to write ('+r.status+')');
   say((i+1)+'/'+items.length+'  '+it.name);
  }
  // Tell the Orb the send is over. It cannot work this out for itself: a finished
  // transfer and an abandoned one both end with files simply stopping, and without this
  // the device sat for twelve seconds and then announced "Update interrupted" over an
  // install that had completely succeeded.
  try { await fetch('/installed',{method:'POST'}); } catch(e) {}
  say('Done.','ok'); refresh();
 }catch(err){ say(String(err.message||err),'bad'); }
};
</script>)HTML";

static void handleSdPutUpload() {
    HTTPUpload &up = g_web.upload();
    if (up.status == UPLOAD_FILE_START) {
        g_sdUpOk = false;
        g_sdUpPath = g_web.arg("path");
        if (!sdcard::mounted()) { Serial.println("[sdput] no card mounted"); return; }
        if (!sd_put_path_ok(g_sdUpPath)) { Serial.printf("[sdput] rejected path '%s'\n", g_sdUpPath.c_str()); return; }
        // Create every missing level, not just the last one. SD.mkdir() does not create
        // intermediate directories, so on a card that has never held a theme the whole
        // path fails at "/themes" and every upload dies with a bare open failure.
        for (int i = 1; i < (int)g_sdUpPath.length(); ++i) {
            if (g_sdUpPath[i] != '/') continue;
            String part = g_sdUpPath.substring(0, i);
            if (!SD.exists(part) && !SD.mkdir(part)) {
                Serial.printf("[sdput] mkdir failed: %s\n", part.c_str());
                return;
            }
        }
        g_sdUpFile = SD.open(g_sdUpPath.c_str(), FILE_WRITE);   // truncates any existing file
        if (!g_sdUpFile) {
            Serial.printf("[sdput] open failed: %s (card %llu MB, writable?)\n",
                          g_sdUpPath.c_str(), (unsigned long long)(sdcard::sizeBytes() / (1024ULL * 1024ULL)));
            return;
        }
        g_sdUpOk = true;
        Serial.printf("[sdput] start %s\n", g_sdUpPath.c_str());
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (g_sdUpOk && g_sdUpFile.write(up.buf, up.currentSize) != up.currentSize) {
            g_sdUpOk = false;
            Serial.println("[sdput] short write (card full or removed?)");
        }
    } else if (up.status == UPLOAD_FILE_END) {
        if (g_sdUpFile) g_sdUpFile.close();
        if (g_sdUpOk) {
            Serial.printf("[sdput] done %s (%u bytes)\n", g_sdUpPath.c_str(), (unsigned)up.totalSize);
            // Tell the user the device is mid-update. Without this, files arrived in
            // silence and the reboot that follows read as a crash or a stale load.
            const int slash = g_sdUpPath.lastIndexOf('/');
            update_ui::file_received(g_sdUpPath.c_str() + (slash >= 0 ? slash + 1 : 0), ++g_sdUpCount);
        }
    }
}

static void handleSdPutDone() {
    g_web.send(g_sdUpOk ? 200 : 500, "text/plain", g_sdUpOk ? "ok" : "failed");
}


// PSRAM ledger. Free memory went from 592 KB (before disabling two unused apps) to
// 105 KB (after), which means something else absorbed the ~3.5 MB that was freed and
// then some. Printing the balance at each stage of boot shows WHERE it goes, instead of
// inferring it from whatever fails to allocate first. Cheap: a handful of prints, once.
static void psram_mark(const char *stage) {
    static uint32_t s_prev = 0;
    const uint32_t now = (uint32_t)ESP.getFreePsram();
    const int32_t delta = s_prev ? (int32_t)((now - s_prev) / 1024) : 0;
    Serial.printf("[psram] %-26s free %6u KB", stage, (unsigned)(now / 1024));
    if (s_prev) Serial.printf("   (%+ld KB)", (long)delta);
    Serial.println();
    s_prev = now;

    // INTERNAL RAM at the same milestones, which is the memory that actually runs out.
    //
    // Every boot marker in this file has reported PSRAM, of which there are megabytes spare,
    // while the resource the networking stack starves for went unmeasured. Measured
    // 2026-08-23 on a clean power-on: 9,480 bytes free with a largest block of 3,316 — and
    // that is the HEALTHY state, before anything goes wrong. A TCP connect plus an HTTP
    // request needs more than that at peak, so ordinary dips take the feed down. It was
    // never a leak; the ceiling is simply too low, and nobody could see it because nobody
    // was printing this number.
    multi_heap_info_t hi;
    heap_caps_get_info(&hi, MALLOC_CAP_INTERNAL);
    static uint32_t s_prevInt = 0;
    const uint32_t nowInt = (uint32_t)hi.total_free_bytes;
    Serial.printf("[intram] %-25s free %6u B  largest %5u B  blocks %u",
                  stage, (unsigned)nowInt, (unsigned)hi.largest_free_block,
                  (unsigned)hi.allocated_blocks);
    if (s_prevInt) Serial.printf("   (%+ld B)", (long)((int32_t)nowInt - (int32_t)s_prevInt));
    Serial.println();
    s_prevInt = nowInt;

#if ORB_LV_STATS
    // ...and how much of that internal RAM is the LVGL allocator's, which is the half the
    // [intram] line above cannot answer. `held` against `free` says whether LVGL IS the
    // problem; the histogram says what a different ORB_LV_BIG_ALLOC would actually move,
    // since everything in the bands below the current threshold is what a lower one sends
    // to PSRAM. See the note over the threshold in lv_psram_alloc.h.
    // ONE line per milestone, not three. This printed a total, a size histogram and a
    // fallback count at each of the thirteen boot marks — thirty-nine lines of diagnostics
    // for a question (is LVGL holding internal RAM?) that has been answered. The histogram
    // is what sized ORB_LV_BIG_ALLOC and it still exists, on the runtime line below and in
    // ?orb mem, where it can be asked for rather than being printed at everyone.
    Serial.printf("[lvmem] %-25s held %6u B in %4u allocs (peak %6u B)  psram %u B%s\n",
                  stage, (unsigned)orb_lv_live_int_bytes, (unsigned)orb_lv_live_int_count,
                  (unsigned)orb_lv_peak_int_bytes, (unsigned)orb_lv_live_ext_bytes,
                  (orb_lv_fallback_to_int || orb_lv_fallback_to_ext) ? "  (FALLBACKS)" : "");
#endif
}


// Rendered frames per second, sampled between /health calls. The sweep advances a fixed
// step per timer tick rather than by elapsed time, so it visibly runs slow whenever the
// render loop cannot keep its 30 ms cadence — Zion spotted exactly that by comparing the
// device against Launch Kit's preview. This turns that observation into a number.
// Milliseconds of CPU spent per wall-clock second, sampled between /health calls.
// lvgl_ms_per_s near 1000 means the render loop is saturated; flush_ms_per_s says how
// much of that was the QSPI push rather than compositing.
static unsigned host_lvgl_load() {
    static uint32_t last = 0, lastMs = 0;
    const uint32_t us = display_lvgl_us(), now = millis();
    unsigned v = 0;
    if (lastMs && now > lastMs) v = (unsigned)(((us - last) / 1000UL) * 1000UL / (now - lastMs));
    last = us; lastMs = now;
    return v;
}
// How many of the theme's declared background frames are actually baked into themeart.
// Read-only: theme_art::has() is an index lookup, it decodes and allocates nothing.
static int host_bg_frames_baked() {
    const int want = theme_style::clock().bgAnim.frames;
    const char *slug = theme_select::activeSlug();
    int got = 0;
    for (int i = 1; i <= want; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "clock_plate_%02d.png", i);
        if (theme_art::has(slug, name)) ++got;
    }
    return got;
}

// Internal-heap block counts, for the leak hunt. A rising allocated-block count with a
// falling free total is a leak; a steady count with a falling total is fragmentation.
// They are different faults with different fixes, and "free KB" cannot tell them apart.
static unsigned host_internal_alloc_blocks() {
    multi_heap_info_t hi;
    heap_caps_get_info(&hi, MALLOC_CAP_INTERNAL);
    return (unsigned)hi.allocated_blocks;
}
static unsigned host_internal_free_blocks() {
    multi_heap_info_t hi;
    heap_caps_get_info(&hi, MALLOC_CAP_INTERNAL);
    return (unsigned)hi.free_blocks;
}
// ---- where the second goes outside LVGL -----------------------------------------------
// Measured 2026-10-06: LVGL owned ~640 ms of every second on the Flight Tracker while the frame
// rate sat well below what the per-frame cost implied, and the missing ~360 ms was neither the
// web server nor the ADS-B fetch -- both ruled out by suppressing each and watching the figure
// refuse to move. This splits the rest of loop() by name rather than guessing again.
//
// It found the delay() at the bottom of this function: CONFIG_FREERTOS_HZ is 1000, so delay(5)
// is a real five-millisecond vTaskDelay every pass. Cutting it to 1 ms raised passes from 53 to
// 128 a second and changed the frame rate not at all, which is how we know frames were never
// what the loop was short of. Left at 5 for that reason -- spending the CPU buys nothing.
static uint32_t g_loopDelayMs = 5;
enum { LP_INPUT = 0, LP_LVGL, LP_NET, LP_WORK, LP_DELAY, LP_N };
static const char *LP_NAME[LP_N] = { "input", "lvgl", "net", "work", "delay" };
static uint32_t g_lp[LP_N] = { 0 };
static uint32_t g_lpPasses = 0, g_lpAt = 0;
static volatile uint32_t g_lpPerS = 0;

static inline void loop_phase_report(const uint32_t *t) {
    for (int i = 0; i < LP_N; ++i) g_lp[i] += t[i + 1] - t[i];
    ++g_lpPasses;
    const uint32_t now = millis();
    if (now - g_lpAt <= 10000) return;
    if (g_lpAt && g_lpPasses) {
        const uint32_t span = now - g_lpAt;
        g_lpPerS = g_lpPasses * 1000UL / span;
        // ms per SECOND, not per pass: a 40 us phase run 200 times a second is not a small cost.
        Serial.printf("[loop] %lu passes/s:", (unsigned long)g_lpPerS);
        for (int i = 0; i < LP_N; ++i)
            Serial.printf(" %s %lu ms/s", LP_NAME[i], (unsigned long)(g_lp[i] / 1000UL * 1000UL / span));
        Serial.printf(" (delay=%lu ms)\n", (unsigned long)g_loopDelayMs);
    }
    g_lpAt = now; g_lpPasses = 0;
    for (int i = 0; i < LP_N; ++i) g_lp[i] = 0;
}
static unsigned host_loop_per_s() { return (unsigned)g_lpPerS; }

// Time per second parked in the panel's vertical blanking. Real latency, so it belongs in the
// same ledger as render and transfer cost.
static unsigned host_te_load() {
    static uint32_t last = 0, lastMs = 0;
    const uint32_t us = display_te_wait_us(), now = millis();
    unsigned v = 0;
    if (lastMs && now > lastMs) v = (unsigned)(((us - last) / 1000UL) * 1000UL / (now - lastMs));
    last = us; lastMs = now;
    return v;
}
// Hundredths of a screen per second ACTUALLY sent to the panel. Paired with screens_per_s
// (what LVGL rendered) this says whether the box being pushed is bigger than the area that
// changed -- the mistake a full-width band made before the box was tightened.
static unsigned host_pushed_load() {
    static uint32_t last = 0, lastMs = 0;
    const uint32_t px = display_pushed_px(), now = millis();
    unsigned v = 0;
    const uint32_t perScreen = (uint32_t)SCREEN_W * SCREEN_H;
    if (lastMs && now > lastMs) v = (unsigned)(((px - last) * 100UL / perScreen) * 1000UL / (now - lastMs));
    last = px; lastMs = now;
    return v;
}
static unsigned host_flush_load() {
    static uint32_t last = 0, lastMs = 0;
    const uint32_t us = display_flush_us(), now = millis();
    unsigned v = 0;
    if (lastMs && now > lastMs) v = (unsigned)(((us - last) / 1000UL) * 1000UL / (now - lastMs));
    last = us; lastMs = now;
    return v;
}

// Full screens' worth of pixels repainted per second (466x466 = 1 screen). A value near
// the frame rate means every frame repaints essentially the whole display; a value far
// below it means LVGL really is honouring small dirty rectangles. This distinguishes
// "too much area" from "too many layers" — halving the sweep's redraw rate moved the
// frame cost by 0.2%, so one of those two assumptions is wrong.
static unsigned host_screens_per_s() {
    static uint32_t last = 0, lastMs = 0;
    const uint32_t px = display_flushed_px(), now = millis();
    unsigned v = 0;
    const uint32_t perScreen = (uint32_t)SCREEN_W * SCREEN_H;
    if (lastMs && now > lastMs) v = (unsigned)(((px - last) * 100UL / perScreen) * 1000UL / (now - lastMs));
    last = px; lastMs = now;
    return v;   // hundredths of a screen per second
}

static unsigned host_fps() {
    static uint32_t lastFrames = 0, lastMs = 0;
    const uint32_t frames = display_frames();
    const uint32_t now = millis();
    unsigned fps = 0;
    if (lastMs && now > lastMs) fps = (unsigned)((frames - lastFrames) * 1000UL / (now - lastMs));
    lastFrames = frames; lastMs = now;
    return fps;
}

// Theme switching asked for over the USB cable. Same two rules as the /theme endpoint it
// mirrors: only ever switch to a slug that is genuinely installed (a typo would otherwise
// leave the device pointed at an empty folder, drawing stock art and looking broken), and
// defer the actual switch, because theme_select::set() reboots and the caller needs its
// answer first. Shared with orb_link rather than duplicated so the two front doors cannot
// drift apart.
static bool request_theme_switch(const char *slug) {
    if (!slug || !*slug) return false;
    static char slugs[theme_select::MAX_THEMES][theme_select::MAX_SLUG_LEN];
    const int n = theme_select::listInstalled(slugs);
    for (int i = 0; i < n; ++i) {
        if (!strcmp(slug, slugs[i])) {
            g_pendingSlug   = slug;
            g_applySlugAtMs = millis() + 400;
            return true;
        }
    }
    return false;
}

void setup() {
    // Room for one full orb_link put-data line (~400 bytes) to ARRIVE IN ONE USB burst
    // while loop() is busy rendering a frame. The default RX ring is 256 bytes, so a
    // long line overflowed it, the tail was dropped, and the half-line was discarded by
    // the overflow guard — which read as "put-data never gets a reply" while short
    // commands worked perfectly. Must be set before begin().
    Serial.setRxBufferSize(4096);
    Serial.begin(115200);
    delay(200);
    Serial.println("\nThe Orb OS boot");
    orb_link::begin();
    orb_link::setThemeRequestHook(request_theme_switch);
    orb_link::setWifiJoinHooks(serial_wifi_join, serial_wifi_join_status);
    theme_pull::begin();
    theme_pull::setSwitchHook(request_theme_switch);
    diag::boot();   // print + continue the RTC-memory event history across this reboot

    // RTC_NOINIT holds whatever was in it, including rubbish after a real power cycle, so it
    // is only trusted when the companion magic says we wrote it. Same guard diag_log uses.

    // Ordinary malloc/new allocations >=512 bytes go to PSRAM. The stock
    // mbedTLS allocator explicitly requests internal RAM, so TLS needs the
    // separate runtime callbacks installed below as well.
    //
    // 512, NOT 4096, SINCE 2.16.65. Everything under 4 KB still landed on the internal heap:
    // HTTP and socket buffers, JSON documents, Strings, the aircraft vector. None of them are
    // large, all of them are allocated and freed constantly, and over a long uptime that churn
    // cuts the internal heap into pieces even while plenty of it is free. That is the state
    // everything else fails from. Greg Takacs named it in #fix-requests on 2026-10-06, "a
    // memory starvation problem across the board", and Techtobi83 had already measured it in
    // their fork: a soak test ended in a task-watchdog reset with the WiFi driver unable to
    // get a transmit buffer, largest internal block around 5 KB. At 512 they measured the
    // largest block back at 18.4 KB.
    //
    // Nothing that must be internal is affected, because nothing that must be internal relies
    // on this. Checked rather than assumed: the LVGL draw buffer asks for
    // MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA, the audio scratch and the rotation and frame
    // buffers ask for MALLOC_CAP_SPIRAM, task stacks and the WiFi driver's own allocations ask
    // by capability, and LVGL routes its heap through orb_lv_malloc with its own threshold.
    // This moves the ordinary malloc/new/String traffic and nothing else.
    //
    // What it trades is speed for room: that traffic now sits behind the slower external bus.
    // None of it is in the render loop. If the Orb feels slower rather than steadier, this is
    // the line to put back.
    heap_caps_malloc_extmem_enable(512);
    tls_memory_begin();  // before WiFi/tasks: TLS allocations explicitly use PSRAM

    psram_mark("boot start");
    sdcard::begin();
    psram_mark("after sdcard");

    if (PIN_LCD_SCLK < 0 || PIN_I2C_SDA < 0) {
        Serial.println("[!] Pins in config.h are still -1. Copy them from the Waveshare demo.");
    }
    Serial.printf("PSRAM: %u bytes free\n", (unsigned)ESP.getFreePsram());

    // Reserve the roads projection buffers now, while PSRAM is fresh — by the time
    // the Flight Tracker first runs, the custom design's plate/overlay (~1MB) plus
    // weather/spycam churn have fragmented the pool and a mid-session grab fails.
    roads_sd::init();

    loadSettings();
    route_cache_begin();   // clear stale route cache if the label format changed
    app_theme::init();     // load the saved app skin (Default/Office) before any view reads it
    theme_select::init();  // load the saved Launch Kit theme slug before any screen reads it
    applyThemeSettings();  // ...and only NOW can the theme's own range/count/altitude win
    psram_mark("after theme_select");

    // Map the pre-baked art partition. Must come after theme_select::init() (it needs
    // the active slug) and before any view asks for artwork. The BAKE, though, now runs
    // after display::begin(): it used to run here, before the panel was initialised, so
    // the ~15 s conversion after a theme push happened over a dead screen and looked
    // exactly like a hang. Deferred so the user can watch it instead.
    theme_art::begin();
    psram_mark("after theme_art");

    // --- Display + LVGL (M0) ----------------------------------------------
    // CO5300 AMOLED over QSPI + LVGL draw buffers in PSRAM, then a hello screen.
    // The panel is powered from the always-on DC1 rail, so it lights without the
    // PMIC. Touch (CST9217 indev) + AXP2101 come in later milestones.
    if (!display::begin()) {
        Serial.println("[!] display::begin() failed — check QSPI pins / power.");
    }
    // The owner's own brightness, from here on. display::begin() lights the panel at
    // BRIGHTNESS_DEFAULT and nothing used to correct that until the first idle or wake,
    // so a level set in Settings > Display came back only after the screen had dimmed
    // once. loadSettings() ran above, so the saved value is already in g_brightnessDay.
    applyBrightness();
    // The bake, now that there is a screen to narrate it on. Only does real work on the
    // first boot after a theme push; the progress callback puts "Preparing theme, k of n"
    // on update_ui's plain panel while it grinds, which is the second-restart leg of an
    // update the user was previously left to guess about.
    //
    // The panel is still dark here: ui_create() no longer raises the splash, so nothing has
    // painted yet. The order below is the one Zion asked for after watching an install:
    // the title card must not appear until the theme is installed, and then it holds for
    // three seconds and gives way to the clock. It used to go up first and carry the bake
    // progress in small type along its bottom edge, which read as "finished, but not".
    // So: bake behind the plain panel, THEN the splash, THEN the panel comes down under
    // it (bake_done repaints, and with the splash already over everything that repaint
    // never shows the Flight Tracker for a frame).
    theme_art::set_progress([](const char *name, int done, int total) {
        if (done == 0 && !name) update_ui::bake_begin(total);
        else update_ui::bake_progress(name, done, total);
    });
    {
        // A /rebake asked for from the web page, carried across the restart. Cleared before
        // the bake rather than after, so a bake that panics cannot wedge the device in a
        // re-bake loop.
        Preferences rp;
        rp.begin("capsuleradar", false);
        const bool forced = rp.getBool("rebake", false);
        if (forced) rp.putBool("rebake", false);
        rp.end();
        if (forced) Serial.println("[theme_art] /rebake: honouring the request from before the restart");
        theme_art::bake_active_theme(forced);
    }
    ui_splash_show();          // the theme's title card, clean, with the install behind it
    update_ui::bake_done();    // no-op on an ordinary boot
    // After the bake and after lv_init(): the font loader reads the freshly baked fonts,
    // and every view built below gets the theme's typography on its first label.
    theme_font::begin();
    build_hold_warning();   // hold-to-reboot countdown, sits above every app

    // restore the saved theme, then persist any future change
    {
        Preferences p;
        p.begin("capsuleradar", true);
        // One-time migration: Phosphor and Amber CRT were retired, leaving Orb/Military/
        // Aviator renumbered 0/1/2. Remap whatever's stored (old numbering: 0=Phosphor
        // 1=Orb 2=Amber 3=Military 4=Aviator) once; after that it's already in the new
        // scheme and this is a no-op. Default (no "theme" key at all) reads as old-scheme
        // Aviator so it lands on new Aviator too, same as everything else.
        const bool migratedV2 = p.getBool("themeMigV2", false);
        int t = p.getInt("theme", 4);
        g_showSweep = p.getBool("sweep", true);
        g_showAirports = p.getBool("airports", true);
        // Read only when the active theme has no opinion, and nothing follows this that
        // reads them again. Three CUSTOM_RADAR_{HIDEGROUND,MINALT,DEADZONE} blocks used to
        // sit immediately below and assign unconditionally, which made the guard above
        // ornamental: applyThemeSettings() applied the theme's altitude floor and ground
        // filter, and sixty lines later the macros put the last-pushed design's values back
        // over the top of them. A theme could state both, have both parsed correctly off
        // the card, see them logged as applied, and still fly neither.
        {
            const theme_style::Radar &rs = theme_style::radar();
            if (rs.hideGround < 0) g_hideGround = p.getBool("hideground", false);
            if (rs.minAltFt   < 0) g_minAltFt   = p.getInt("minalt", 0);
        }
        g_milOnly = p.getBool("milonly", false);
        // Migrate the old quarter-turn setting (rot=0..3) without changing existing
        // installations' orientation. New firmware stores actual degrees separately.
        g_rotation = p.isKey("rotDeg") ? p.getInt("rotDeg", 0) : p.getInt("rot", 0) * 90;
        g_rotation = constrain(g_rotation, 0, 359);
        p.end();
        if (!migratedV2) {
            switch (t) {                     // old numbering -> new (see comment above)
                case 1:  t = THEME_ORB;      break;
                case 3:  t = THEME_MILITARY; break;
                case 4:  t = THEME_AVIATOR;  break;
                default: t = THEME_AVIATOR;  break;   // old Phosphor(0)/Amber(2)/anything else
            }
            Preferences pw;
            pw.begin("capsuleradar", false);
            pw.putInt("theme", t);
            pw.putBool("themeMigV2", true);
            pw.end();
        }
        radar::setTheme(t);
        ui_apply_theme(t);   // setThemeChangedCb isn't registered yet — paint the HUD explicitly
        radar::setSweepEnabled(g_showSweep);
        radar::setAirportsEnabled(g_showAirports);
        g_adsb.setHideGround(g_hideGround);
        g_adsb.setMinAltFt((float)g_minAltFt);
        g_adsb.setMinDistKm(deadZoneKm());
        g_adsb.setMilitaryOnly(g_milOnly);
        radar::setTrailLength(g_trailLen);
        radar::setMaxOnScreen(g_maxAc);
        display::setRotation((uint16_t)g_rotation);
        g_rotation = display::rotation();
    }
    radar::setThemeChangedCb(saveTheme);
    ui_set_units(g_units);                       // apply saved unit preset
    ui_set_wx_units(host_wx_is_imperial());      // apply saved (or auto-resolved) weather units
    ui_set_wx_zoom(g_wxZoomTier);                 // apply saved weather map zoom tier

    knob::begin();     // rotary encoder on GPIO16/17/18

    // --- App shell: the knob flips between full-screen apps ------------------
    // Clock goes first (app index 0, the boot app) on purpose: it's the only app that
    // needs no network data to be fully correct (RTC-seeded time), so it's what should
    // be sitting there the instant the splash clears, while WiFi/ADS-B/weather are still
    // connecting in the background. See the UI-pump loop below, right before the
    // blocking WiFi connect call, for the other half of that plan.
    // display::begin() already built the radar UI onto the active screen; Flight Tracker
    // and Weather Radar share that screen: "Weather" just jumps its tileview to the
    // original app's weather tile (view 3). List/Stats stay touch-swipe-only (swipe
    // right from Radar) — they don't get their own knob-menu entry. Push while on Radar
    // cycles the visual theme (Phosphor/Orb/Amber/Military/Aviator).
    // App lineup, in app_shell::Slot order. Every app is always registered (so indices never
    // shift), but the ones a Launch Kit theme flash turns off (custom_apps.h) are
    // marked hidden — still built, just skipped when the knob cycles the menu. The
    // default custom_apps.h has all apps on, so a stock build / single-screen push
    // is unchanged.
    lv_obj_t *radarScreen = lv_scr_act();
    psram_mark("after display+radar");
    clockview::init();
    psram_mark("after clockview");
    // onEnter takes the canvas, onExit gives it back. It answers neither a turn nor a press.
    // The Clock stays built for ever. It is registered eagerly, which app_shell treats as
    // pinned: it is the screen people come back to, and a rebuild would be felt there more
    // than anywhere else. See the residency note in app_shell.h.
    app_shell::add(clockview::screen(), theme_style::names().clock, clock_press_chime, nullptr, false, clockview::onEnter, clockview::onExit, !theme_style::apps().clock);
    app_shell::add(radarScreen, theme_style::names().flight, radar_press_custom_or_theme, radar_turn_select, false, radar_show_home_custom, radar_exit_release_style, !theme_style::apps().flight);
#if !APPS_LAUNCH_ONE
    app_shell::add(radarScreen, theme_style::names().weather,  weather_press_cycle, nullptr, false, radar_show_weather, radar_hide_weather, !theme_style::apps().weather);
    spycamview::init();
    psram_mark("after spycamview");
#endif
#if !APPS_LAUNCH_ONE
    app_shell::add(spycamview::screen(), theme_style::names().surveillance, spycamview::onPress, spycamview::onTurn, false, nullptr, nullptr, !theme_style::apps().surveillance);  // push cycles cams; clip loads lazily on commit
#endif
    // Intel before Settings. It used to be appended after, purely because the jumps below
    // were written as bare integers and moving anything would have pointed the jumps at
    // the wrong screen. They name app_shell::Slot now, so the menu can be ordered the way it
    // should read: Settings last, after everything it configures.
    // Built the first time it is opened, like Settings. ~303 LVGL allocations and ~7.4 KB
    // of internal RAM. Its network step keeps running while the screen is unbuilt, so the
    // headlines are current when you do open it — see the note in intel_view.h.
    app_shell::addLazy(theme_style::names().headlines,
                       intelview::build, intelview::destroy,
                       intelview::onPress, intelview::onTurn, false,
                       intelview::onEnter, intelview::onExit, !theme_style::apps().headlines);  // push fetches now, or toggles scroll mode when the type size overflows; onEnter resets to the top
    psram_mark("after intelview (lazy)");
#if !APPS_LAUNCH_ONE
    tickerview::init();
    psram_mark("after tickerview");
    app_shell::add(tickerview::screen(), theme_style::names().ticker,
                   tickerview::onPress, tickerview::onTurn, false,
                   tickerview::onEnter, tickerview::onExit, !theme_style::apps().ticker);  // turn steps the watchlist; onEnter takes the strip canvas only when the design curves it
#endif
    // Settings is built the first time somebody opens it, not here. It was the single
    // largest holder of internal RAM on the device — 909 LVGL allocations and ~24 KB,
    // measured 2026-10-06 — for the screen reached least often, and internal RAM is the
    // pool that runs out (docs/memory.md). app_shell keeps it resident afterwards under
    // RESIDENT_CACHE, so coming straight back to it costs no rebuild.
    app_shell::addLazy(theme_style::names().settings,
                       settingsview::build, settingsview::destroy,
                       settingsview::onPress, settingsview::onTurn,
                       true, settingsview::onEnter, settingsview::onExit, false);  // captures the knob on entry; onEnter resets to the menu and takes the text canvas, onExit gives it back
    psram_mark("after settingsview (lazy)");
    // Before anything jumps to a slot by name. See app_shell::verifySlots(): the enum and
    // the registration order above have drifted apart twice, and both times the only
    // symptom was the wrong screen appearing with nothing said about it.
#if APPS_LAUNCH_ONE
    // A theme is allowed to ask for an app this build does not carry — theme.json's roster
    // is the design's opinion about a finished product, and TC-008 keeps those keys alive
    // whether or not this firmware acts on them. But asking and silently getting nothing is
    // the shape of every fault this week, so it is said out loud once, here, naming the app.
    {
        const theme_style::Apps &ta = theme_style::apps();
        const struct { bool want; const char *name; } cut[] = {
            { ta.weather,      "Weather Radar" },
            { ta.surveillance, "Surveillance"  },
            { ta.ticker,       "Stock Ticker"  },
        };
        for (const auto &c : cut)
            if (c.want)
                Serial.printf("[shell] theme asks for \"%s\" but this build does not carry it "
                              "(CUT-01, APPS_LAUNCH_ONE in config.h). Its settings are still "
                              "read and kept; nothing draws them.\n", c.name);
    }
#endif
    // By build function, not screen: a lazy Settings has no screen yet. Still a pointer
    // comparison, so the check that caught two silent slot reorders is undiminished.
    app_shell::verifySlots(nullptr, settingsview::build);
    app_shell::begin();                // start on the clock (index 0 — see comment above)
    psram_mark("after app_shell::begin");

    // Fresh out of the box, or right after Settings > Reset: skip the clock and walk
    // straight into WiFi setup instead — see host_factory_reset().
    bool wantWifiSetup = false;
    {
        Preferences p;
        p.begin("capsuleradar", true);
        // Set by Settings > Reset. NOT set on a factory-fresh board: an erased NVS reads
        // the default, false, which is why a brand-new Orb never got this prompt and sat
        // on a clock instead. The real answer comes from autoConnect below, which is the
        // only thing that actually knows whether there is a network to join.
        wantWifiSetup = p.getBool("needsWifiSetup", false);
        p.end();
#if CUSTOM_BOOT_TARGET == 1
        // Set only by the splash push (the clock push clears it, even if a custom
        // splash is still baked in) — so this is genuinely "you just pushed the
        // splash," not "a custom splash happens to exist." Lands on the About page,
        // which holds the same splash art up indefinitely (push the knob to leave)
        // instead of the ordinary 2s-hold-then-fade, so it stays put to look at.
        else {
            app_shell::selectApp(app_shell::APP_SETTINGS);
            app_shell::setCaptured(true);
            settingsview::openAboutPage();
        }
#elif CUSTOM_BOOT_TARGET == 2
        // Set only by a Flight Tracker push — boots straight into it instead of
        // landing on the clock and making you swipe/switch over, since a radar
        // push is almost always "I just changed this one screen, go look at it."
        // Selecting APP_FLIGHT runs Flight Tracker's onEnter, which captures the knob for
        // aircraft selection when a custom design is active (see
        // radar_show_home_custom) — left captured on purpose: turning the knob
        // should select an aircraft immediately, not open the switcher, since
        // that's the whole point of landing here. Press the knob to leave
        // selection mode and reach the switcher/menu (Settings -> WiFi etc.) —
        // same gesture Settings itself already uses to back out.
        else {
            app_shell::selectApp(app_shell::APP_FLIGHT);
        }
#endif
    }

    imu_begin();       // face-down sleep (no-op if the IMU isn't detected)
    battery_begin();   // AXP2101 (no-op if not detected / no battery)
    battery_enable_codec_rail();   // power the ES8311 analog rail before audio init

    setenv("TZ", g_tz.c_str(), 1); tzset();   // local time for display even before NTP (loadSettings ran above)
    rtc_begin();
    rtc_seed_clock();                   // offline clock/date from the PCF85063
    clock_wind::begin();            // the stored wind, before any screen asks about it
    chime_library::begin();         // every chime on the card, and which one was chosen
    if (audio_begin()) {                // ES8311 alert pings (no-op if codec absent)
        audio_set_volume(g_volume);
        audio_set_muted(g_muted);
    }

    // --- Radar UI ----------------------------------------------------------
    // radar::init() runs inside display::begin() (LVGL must be up first).

    // The splash stays up, frozen, through everything below. Its hold-then-fade timer only
    // advances while lv_timer_handler() runs, and the pump that drives it now sits at the
    // very END of setup(), after WiFi. It used to sit here, which revealed the clock early
    // and then drew a black "connecting" notice over it, and a "Ready" card after that:
    // the clock appeared, so it looked finished, and then it visibly was not. The order
    // Zion asked for is finish everything, then the splash for three seconds, then the
    // clock, and nothing after. The next call blocks for up to twenty seconds, so the
    // splash says what is happening on its own status line meanwhile.
    update_ui::booting("Connecting to your network");

    // --- WiFi (captive portal, non-blocking) ------------------------------
    // First boot opens the "The Orb Setup" AP to enter WiFi creds. Non-blocking
    // so the radar keeps animating while you configure WiFi from your phone.
    g_wm.setConfigPortalBlocking(false);
    g_wm.setTitle("The Orb OS");
    // light phosphor-green theme for the captive portal (small CSS, injected into <head>)
    g_wm.setCustomHeadElement(
        "<style>"
        "body{background:#06100a;color:#cdd6d1;font-family:system-ui,sans-serif}"
        "h1,h2,h3{color:#1dff86}"
        "button,input[type=submit],.btn{background:#1dff86!important;color:#04140b!important;"
        "border:0!important;border-radius:8px!important;font-weight:700}"
        "input,select{background:#0c1a12!important;color:#eafff3!important;"
        "border:1px solid #2a4a39!important;border-radius:8px!important}"
        "a{color:#1dff86}.q{filter:hue-rotate(90deg)}"
        "</style>");
    // After the portal saves new credentials, reboot for a clean start: WiFiManager's
    // own port-80 server (and mDNS) don't cleanly hand over to our web server / STA
    // interface in non-blocking mode, so the config page is flaky until a fresh boot.
    g_wm.setSaveConfigCallback([]() {
        Serial.println("[wifi] new credentials saved -> rebooting for a clean web/mDNS start");
        g_rebootAtMs = millis() + 2500;   // let the portal deliver its 'saved' page first
    });
    // DISABLED on purpose (2026-08-15). A secrets.h fallback used to run here and it was
    // destructive: WiFi.SSID() is empty this early because the WiFi driver has not loaded
    // the stored credentials yet, so the guard was always true, and the WiFi.begin() below
    // it overwrote the user's real saved network on EVERY boot. When the fallback
    // credentials then failed to associate, the device came up in the config portal with
    // its good credentials already gone.
    //
    // If this comes back, it must (a) determine "no stored network" properly, which means
    // after WiFi.mode(WIFI_STA) or via WiFiManager's own getWiFiSSID(), and (b) never call
    // WiFi.begin() with fallback credentials before autoConnect() has had its turn.
    psram_mark("before wifi connect");
    // Belt as well as braces: ask the SDK to keep the link up on its own, in addition to the
    // explicit retry in adsb_task. This alone is not enough — it gives up after repeated
    // failures, which is exactly the case that stranded the device — but it recovers the
    // common brief blip without waiting for the 20 s retry.
    WiFi.setAutoReconnect(true);
    // WHAT IS STORED, read properly, before anything tries to use it. The driver has to be
    // up for esp_wifi_get_config() to answer (it loads the saved network from NVS as part
    // of coming up), and the return code has to be checked, because an unchecked call
    // leaves the buffer holding whatever the stack held. That unchecked read is what
    // WiFiManager's getWiFiSSID() does, and below it used to run AFTER a failed autoConnect
    // had opened the portal and switched the station side off, which is exactly when the
    // call fails. So a slow first association on a cold boot read back as "no network
    // stored" on some boots and as the right name on others, purely by what the stack
    // happened to hold: CanadianAvenger's 2.16.17 report, "WiFi not remembered" on one
    // power cycle and remembered on the next.
    WiFi.mode(WIFI_STA);
    char storedSsid[33] = {0};
    {
        wifi_config_t cur = {};
        if (esp_wifi_get_config(WIFI_IF_STA, &cur) == ESP_OK)
            snprintf(storedSsid, sizeof(storedSsid), "%s", (const char *)cur.sta.ssid);
    }
    const bool haveStoredNetwork = storedSsid[0] != '\0';
    Serial.printf("[wifi] stored network: %s\n", haveStoredNetwork ? storedSsid : "(none)");
    // NEVER OPEN THE PORTAL OVER A STORED NETWORK. When autoConnect fails it starts the
    // "The Orb Setup" access point, and WiFiManager turns the station side OFF to do it
    // (_disableSTAConn). Nothing ever turned it back on: the SDK's own reconnect has
    // nothing to reconnect, and WiFi.reconnect() from the network task is a no-op with the
    // station disabled. So "reconnecting in the background", which the log promised, was
    // never happening; the Orb sat in AP mode until somebody pulled the plug, and the
    // second power cycle was the one that "brought the WiFi back". With a network stored
    // the portal stays shut, the station side stays up, and a slow router costs a few
    // seconds of "No WiFi" instead of a night of it. The portal still opens when there is
    // nothing stored, or after Settings > Reset, which are the two times it is the answer.
    g_wm.setEnableConfigPortal(wantWifiSetup || !haveStoredNetwork);
    // BOUNDED. There was no connect timeout at all, so autoConnect blocked for the library
    // default while the screen above promised "up to twenty seconds" — measured at about
    // forty-five on the bench. Twelve is comfortably more than a healthy association needs
    // and is the number the boot screen can honestly stand behind. Missing it is no longer
    // costly (see above), so it is not worth stretching for a slow router.
    g_wm.setConnectTimeout(12);
    const bool wifiUp = g_wm.autoConnect("The Orb Setup");
    if (wifiUp)                          Serial.println("[wifi] connected");
    else if (g_wm.getConfigPortalActive()) Serial.println("[wifi] config portal open - join 'The Orb Setup' to set WiFi; UI stays live");
    else                                 Serial.printf("[wifi] '%s' did not come up in time; the station side stays on and keeps trying\n", storedSsid);

    // No network means the first thing anyone should see is how to give it one, not a
    // clock that cannot tell the time. Both routes are open from here: the knob walks
    // through scan/pick/password on the screen itself, and the same moment the portal is
    // up on "The Orb Setup" for anyone who would rather type on a phone.
    // "Did not connect just now" and "was never configured" are different things. An Orb
    // with a good saved network that was merely slow, or whose router was still waking up,
    // must not be sent to the setup screen and asked to configure something it already
    // knows. With a network stored and simply not up, the Flight Tracker's "No WiFi" banner
    // says so, the clock shows its face at twelve until the time arrives, and the SDK plus
    // the network task's 20 s retry keep working on it: report the state, keep trying, and
    // do not demand setup for something already set up.
    if (!wifiUp && !haveStoredNetwork) wantWifiSetup = true;
    // UX-024, and it comes before the WiFi choice on purpose. Both are things the Orb is
    // missing, and the card is the one that needs somebody to go and find a physical
    // object, so it is the one worth saying while they are still standing at the desk.
    //
    // The notice is dismissible and the boot continues either way: the device really does
    // run without a card, on the flash-baked artwork, so refusing to start would break a
    // working Orb in order to report a degraded one. What it must not do is stay silent,
    // which is what it did until now — sdcard::begin() returned false, printed one line to
    // a serial port nobody was watching, and the owner was left to work out for themselves
    // why no design would install.
    if (!sdcard::mounted()) {
        app_shell::selectApp(app_shell::APP_SETTINGS);
        app_shell::setCaptured(true);
        settingsview::openNoSdCardNotice(wantWifiSetup);   // chains into WiFi setup if that is owed too
    } else if (wantWifiSetup) {
        app_shell::selectApp(app_shell::APP_SETTINGS);
        app_shell::setCaptured(true);   // Settings captures the knob on entry; match that
        settingsview::openWifiSetupPrompt();
    }

    // --- OTA ---------------------------------------------------------------
    // ArduinoOTA is started from loop() once WiFi connects (see otaUp there).

    // --- ADS-B client + task ----------------------------------------------
    float queryKm = queryRadiusKm();
    g_adsb.begin(g_settings.homeLat, g_settings.homeLon, queryKm);
    // Four 360x360 RGB565 frame buffers, ~1 MB, and until now allocated even when the
    // active theme has Weather Radar switched off. Same reasoning as the Surveillance
    // clip buffer: an app you cannot reach should not be holding a quarter of the memory
    // the visible screens are competing for.
    // NOT here, for either branch. The weather app takes its buffers when it is opened,
    // from the network task that owns them (see radar_show_weather), and an app the theme
    // has switched off can never be opened, so it never asks. The skip is implicit.

    // cloud_image_begin() intentionally not called: the satellite-cloud view was dropped
    // from the Weather app's knob cycle, so its two full-frame PSRAM buffers (~0.5MB) would
    // just sit unused. That memory goes to the Weather Radar animation frames instead.
    g_ac_mutex = xSemaphoreCreateMutex();
    psram_mark("before adsb task");
    xTaskCreatePinnedToCore(adsb_task, "adsb", 7168, nullptr, 1, &g_adsbTaskHandle, 0);
    // 7168, not 6144. 6144 was tried and MEASURED: under a real fetch the high-water mark
    // fell to 1,012 bytes of headroom, which is not a margin, it is a fuse. A FreeRTOS stack
    // overflow is a hard crash and this task runs unattended for weeks. So the saving here is
    // 1 KB rather than 2; the real memory came from audio (reserving 4 KB to use 0.8) and
    // from keeping allocations off internal RAM in the first place.
    //
    // Measured on the device (uxTaskGetStackHighWaterMark over multi-minute soaks, the feed
    // both succeeding and failing): peak usage ~5.3 KB. Was 16 KB, then 8 KB, now 6 KB.
    //
    // A task stack is INTERNAL RAM, which is the resource this device actually runs out of:
    // a clean boot leaves about 9.5 KB free, and a TCP connect plus an HTTP request needs
    // more than that at peak. Every kilobyte reserved and never touched here is a kilobyte
    // the network cannot have. 6144 keeps ~800 B over the observed peak, and the high-water
    // mark is printed every 15 s in [memdbg] so the margin is watched rather than assumed.
    // The old comment here said "TLS needs a big stack"; that stopped being true when the
    // TLS fallback was disabled above, and even the plain-HTTP path never came close to
    // justifying the size. 8 KB keeps roughly double the observed peak as margin and returns
    // 8 KB of internal RAM, which is the exact resource the feed is starved for.

    // configuration web page (http://theorb.local/)
    g_web.on("/diag", []{ g_web.send(200, "text/plain", diag::text()); });
    // Does the hand-layer cache draw the same picture as a full compose? In pixels.
    //
    // Over HTTP because the answer takes two full composes (about a second on a heavy
    // design) and because "it looks right" is not a measurement — a layer that came out
    // empty and a layer that is simply mostly transparent produce the same phase timing.
    g_web.on("/layercheck", []{
        int worst = -1, wx = -1, wy = -1;
        const long differ = clockview::layerDiffersBy(&worst, &wx, &wy);
        char b[220];
        if (differ == -2)
            snprintf(b, sizeof(b), "{\"ok\":false,\"why\":\"layers not in use\"}");
        else if (differ < 0)
            snprintf(b, sizeof(b), "{\"ok\":false,\"why\":\"not a custom face, or no memory\"}");
        else
            snprintf(b, sizeof(b),
                     "{\"ok\":true,\"pixels_differing\":%ld,\"of\":%ld,\"worst_levels\":%d,"
                     "\"worst_at\":[%d,%d]}",
                     differ, (long)(466L * 466L), worst, wx, wy);
        g_web.send(200, "application/json", b);
    });
    // Per-task and heap-fragmentation detail, added for the 2026-08-22 investigation into
    // why ADS-B reads start timing out a minute or two into Flight Tracker. /health already
    // gives one internal-heap number; this is who is holding the rest of it, and how broken
    // up what remains actually is (a device can report 8 KB free and still be unable to
    // satisfy a 2 KB request if that 8 KB is forty scattered 200-byte crumbs).
    g_web.on("/taskmem", []{
        multi_heap_info_t hi;
        heap_caps_get_info(&hi, MALLOC_CAP_INTERNAL);
        char b[900];   // the theme-config fields pushed it past 640
        snprintf(b, sizeof(b),
            "{\"internal\":{\"free_bytes\":%u,\"largest_free_block\":%u,"
            "\"free_blocks\":%u,\"allocated_blocks\":%u,\"total_blocks\":%u},"
            "\"stack_free_bytes\":{\"adsb\":%u,\"audio\":%u,\"loop\":%u},"
            "\"radar_active\":%s}",
            (unsigned)hi.total_free_bytes, (unsigned)hi.largest_free_block,
            (unsigned)hi.free_blocks, (unsigned)hi.allocated_blocks,
            (unsigned)(hi.free_blocks + hi.allocated_blocks),
            (unsigned)(g_adsbTaskHandle ? uxTaskGetStackHighWaterMark(g_adsbTaskHandle) : 0),
            (unsigned)audio_stack_free_bytes(),
            (unsigned)uxTaskGetStackHighWaterMark(nullptr),   // nullptr = the calling (loop) task
            g_radarViewActive ? "true" : "false");
        g_web.send(200, "application/json", b);
    });
    // Reboot on request. Added because capturing the boot log (the only place the PSRAM
    // ledger prints) otherwise means physically unplugging the device, and the serial
    // port cannot be held open during a flash anyway. Deliberately delayed so the HTTP
    // response reaches the caller first, same pattern as the settings handlers above.
    // Force a clean re-bake of the active theme's art, then restart into it.
    //
    // Why this has to exist: baked art is only ever dropped for the slug being re-baked, so
    // a theme the owner deleted from the card keeps its flash for ever, and the automatic
    // clean slate in install_begin() only fires once the remainder is already under 4 MB.
    // A rich theme arriving next to a stale one therefore loses whatever bakes LAST — and
    // what bakes last is the background animation frames, which have no SD fallback at all.
    // Measured on Steam Punk, 2026-10-06: partition 97.4% full, 252 KB free against 424 KB
    // per frame, the hand shadows falling back to SD and the frames simply absent.
    //
    // POST, not GET: it erases every baked asset on the device and takes a minute of
    // decoding, so a link preview or a crawler must not be able to set it off.
    g_web.on("/rebake", HTTP_POST, []{
        Serial.println("[theme_art] /rebake: requested; will run at the next boot");
        {   // Remembered, not done now. See the note in loop().
            Preferences p;
            p.begin("capsuleradar", false);
            p.putBool("rebake", true);
            p.end();
        }
        g_web.send(200, "text/plain",
                   "the Orb will restart and re-bake the active theme during boot; "
                   "give it a minute, then check bg_frames_baked in /health");
        g_rebootAtMs = millis() + 400;
    });
    // What the active theme actually HAS, declares, and got baked — the three-way comparison
    // that tools/read-orb-bundle.py does for a .orb file, for a theme already on the card.
    //
    // Needed because a theme pushed straight from Orb Studio over the cable leaves no bundle
    // behind to inspect, and the bake skips a declared asset in SILENCE when the file is not
    // readable. "frames: 8 declared, 0 baked, 8.5 MB free" is not explicable from the device
    // without this: it could be a missing file, an undeclared one, or a decode that failed.
    //
    // declared = theme.json's asset list said so (nothing undeclared is ever baked).
    // baked    = it is in themeart now, which is the only place frames are read from.
    g_web.on("/themefiles", []{
        const char *slug = theme_select::activeSlug();
        char dir[64];
        snprintf(dir, sizeof(dir), "/themes/%s", slug);
        g_web.setContentLength(CONTENT_LENGTH_UNKNOWN);
        g_web.send(200, "text/plain", "");
        char line[160];
        snprintf(line, sizeof(line), "slug %s\n%-28s %9s  declared  baked\n", slug, "file", "bytes");
        g_web.sendContent(line, strlen(line));
        File d = SD.open(dir);
        if (!d || !d.isDirectory()) {
            const char *err = "(cannot open the theme directory)\n";
            g_web.sendContent(err, strlen(err));
            g_web.sendContent("", 0);
            return;
        }
        int n = 0;
        for (File f = d.openNextFile(); f; f = d.openNextFile()) {
            const char *nm = f.name();
            const int slash = (int)strlen(nm);
            const char *leaf = nm;
            for (int i = slash - 1; i >= 0; --i) if (nm[i] == '/') { leaf = nm + i + 1; break; }
            snprintf(line, sizeof(line), "%-28s %9lu  %-8s  %s\n", leaf,
                     (unsigned long)f.size(),
                     theme_style::hasAsset(leaf) ? "yes" : "NO",
                     theme_art::has(slug, leaf)  ? "yes" : "NO");
            g_web.sendContent(line, strlen(line));
            f.close();
            ++n;
        }
        d.close();
        snprintf(line, sizeof(line), "%d file(s)\n", n);
        g_web.sendContent(line, strlen(line));
        g_web.sendContent("", 0);
    });
    g_web.on("/reboot", []{
        g_web.send(200, "text/plain", "rebooting");
        update_ui::rebooting();     // no-op unless the update overlay is up
        g_rebootAtMs = millis() + 400;
    });
    // Switch the active theme, e.g. /theme?slug=modern. Until this existed, pushing a
    // theme from Launch Kit copied its files onto the card but left the device running
    // whichever theme it was already on, so "push Modern to the Orb" produced the old
    // theme's artwork wearing the new theme's compiled fonts. Settings > Design was the
    // only way to actually select one, which is a menu dive for something the push
    // already knows. theme_select::set() persists to NVS and reboots by itself.
    g_web.on("/theme", []{
        const String slug = g_web.arg("slug");
        if (!slug.length()) { g_web.send(400, "text/plain", "missing slug"); return; }
        // Only switch to a theme that is genuinely on the card; a typo would otherwise
        // leave the device pointing at an empty folder and drawing stock art.
        static char slugs[theme_select::MAX_THEMES][theme_select::MAX_SLUG_LEN];
        const int n = theme_select::listInstalled(slugs);
        bool found = false;
        for (int i = 0; i < n && !found; ++i) found = (slug == slugs[i]);
        if (!found) { g_web.send(404, "text/plain", "no such theme on the card"); return; }

        g_web.send(200, "text/plain", "switching");
        Serial.printf("[theme] switching to '%s' by request\n", slug.c_str());
        // Applied from loop(), not here: theme_select::set() reboots, which would cut the
        // HTTP response off before the client ever saw it.
        g_pendingSlug   = slug;
        g_applySlugAtMs = millis() + 400;
    });
    // Diagnostic: hide/show one radar layer live, so each layer's per-frame cost can be
    // priced by watching fps change instead of reflashing once per hypothesis. Nothing
    // persists it; a reboot or re-entering the app puts every layer back.
    g_web.on("/rdbg", []{
        if (g_web.hasArg("poll")) {
            g_pollOverrideMs = (uint32_t)g_web.arg("poll").toInt();
            Serial.printf("[adsb] poll interval override -> %lu ms\n", (unsigned long)g_pollOverrideMs);
            g_web.send(200, "text/plain", "poll set");
            return;
        }
        // Tear-free flush on/off, and the staged flush itself. These are the two that address
        // what can actually be SEEN; everything else on this endpoint prices a layer.
        if (g_web.hasArg("te")) {
            display_set_te(g_web.arg("te") != "0");
            g_web.send(200, "text/plain", display_te() ? "te on" : "te off");
            return;
        }
        if (g_web.hasArg("stage")) {
            display_set_stage(g_web.arg("stage") != "0");
            g_web.send(200, "text/plain", display_stage() ? "staged" : "per-strip");
            return;
        }
        // The fan's line count, mirrored from the cable's `?orb trailsteps`, because the cable is
        // exactly what is unavailable when the Orb is diagnosed from a machine with no COM port.
        // Measured the biggest single lever on the Flight Tracker's frame rate.
        if (g_web.hasArg("trailsteps")) {
            const int n = (int)g_web.arg("trailsteps").toInt();
            radar::setTrailSteps(n);
            g_web.send(200, "text/plain", n ? String("trailSteps=") + n : String("trailSteps=design"));
            return;
        }
        if (g_web.hasArg("blipaa")) {
            const bool on = (g_web.arg("blipaa") != "0");
            radar::setBlipAA(on ? 1 : 0);
            g_web.send(200, "text/plain", on ? "blip aa on" : "blip aa off");
            return;
        }
        if (g_web.hasArg("pace")) {
            radar::setPacePct((int)g_web.arg("pace").toInt());
            g_web.send(200, "text/plain", String("pace=") + g_web.arg("pace") + "%");
            return;
        }
        if (g_web.hasArg("loopdelay")) {
            g_loopDelayMs = (uint32_t)constrain(g_web.arg("loopdelay").toInt(), 1L, 20L);
            Serial.printf("[loop] delay -> %lu ms\n", (unsigned long)g_loopDelayMs);
            g_web.send(200, "text/plain", String("loopdelay=") + g_loopDelayMs);
            return;
        }
        const int  kind = g_web.arg("layer").toInt();
        const bool hide = (g_web.arg("hide") != "0");
        radar::debugHideLayer(kind, hide);
        g_web.send(200, "text/plain", hide ? "hidden" : "shown");
    });
    // Machine-readable device state, so diagnosis starts from facts instead of from a
    // photograph of the screen (workflow rule R2). largest_block matters as much as
    // free: an allocation can fail with plenty of total free PSRAM if churn has
    // fragmented it below the requested size.
    g_web.on("/health", []{
        // 1024, not 640, and the return value is CHECKED rather than trusted.
        //
        // A bigger buffer was never the fix. The note that raised this to 640 said exactly
        // what happens when the field list outgrows it -- "snprintf would have silently
        // truncated the JSON into something no client could parse" -- and on 2026-10-06 it
        // did, at 639 bytes, the moment a handful of display fields were added. A reading off
        // Zion's Orb on 2026-10-07 was 587 bytes, so 640 had 53 to spare against five compose
        // fields that are 70: it would have truncated on the first device to report them.
        //
        // Raising the number only moves the cliff. snprintf returns what it WOULD have
        // written and nothing looked, so the next field added breaks every reader in silence
        // -- including the readers diagnosing something else entirely, which is what makes a
        // truncated /health so expensive. So the length is tested below.
        char b[1024];
        float cFace = 0, cPlate = 0, cText = 0, cHands = 0;
        clockview::composeCost(cFace, cPlate, cText, cHands);
        // The CADENCE of the sweeping hand, as measured between wakes rather than as the
        // timer intended them. Added with 2.16.72's fix because the four diagnoses that
        // preceded it were all argued from what the code said rather than from what the
        // hand did, and this is what tells them apart next time: sweep_early must be 0
        // (a wake before its boundary — the freeze-and-snap signature), and the jitter
        // pair separates an even slow beat from an uneven fast one, which fps cannot.
        clockview::Cadence cad; clockview::cadence(cad);
        const int n = snprintf(b, sizeof(b),
                 // slug is the permanent folder id, theme is the display name. Reporting
                 // only the slug is what made "Modern" and "the-office" look unrelated.
                 // `assets` is the fingerprint of the theme data this device is actually
                 // running. Launch Kit compares it with the staged theme to decide whether
                 // anything needs sending at all, which is what turns a no-op push into a
                 // few seconds instead of shipping twenty unchanged files.
                 "{\"fw\":\"%s\",\"slug\":\"%s\",\"theme\":\"%s\",\"weld\":%lu,\"assets\":%lu,\"uptime_s\":%lu,"
                 "\"psram_free_kb\":%u,\"psram_largest_kb\":%u,"
                 "\"heap_free_kb\":%u,\"heap_largest_kb\":%u,"
                 "\"fps\":%u,\"lvgl_ms_per_s\":%u,\"flush_ms_per_s\":%u,"
                 "\"te\":%d,\"stage\":%d,\"te_ms_per_s\":%u,\"pushed_per_s\":%u,"
                 "\"loop_per_s\":%u,\"loop_delay_ms\":%u,"
                 "\"screens_per_s\":%u,"
                 // The allocation CENSUS, not just the free total. Added 2026-10-06 after
                 // /health showed internal free falling 59 KB -> 11 KB over a 30-minute
                 // uptime and the device then rebooting: a leak, which "free" alone can
                 // report but cannot attribute. alloc_blocks climbing is the signature;
                 // lv_int/lv_allocs say whether LVGL is the one doing it, which is the
                 // single most useful split because it separates the UI from the network
                 // stack. The same numbers print to serial as [lvmem]/[memdbg], but a leak
                 // takes half an hour to show and a cable cannot be left attached that
                 // long without ESP_RST_USB rebooting the thing being measured.
                 // Whether the animated background CAN play, which until now was only
                 // answerable with a cable and a lucky boot. bg_frames is what the theme
                 // declares, bg_frames_baked is how many of them are actually in themeart.
                 // Unequal means the partition filled before the frames were reached and
                 // the dial is stuck on frame 0 — see custom_plate_frame().
                 // The theme's own answers, because three separate diagnoses in one session
                 // went wrong through assuming them. Whether the dial sweeps decides which
                 // compose path runs at all, and loop/fps/everySec decide how often a
                 // background frame is asked for. All four are in clock_style.json, which
                 // nothing on the device could report until now.
                 "\"sweep\":%s,\"railway\":%s,\"beat_per_s\":%d,\"bph\":%d,"
                 // NAMED SO THEY CANNOT BE MISREAD, which the first version was.
                 //
                 // bgAnim.frames counts the EXTRA, numbered files; the rotation is
                 // `% (frames + 1)` and index 0 is the unnumbered clock_plate.png. So a
                 // theme shipping twelve pictures declares eleven, and reporting the raw
                 // field as "bg_frames" reads as one of them having gone missing. Report
                 // what someone actually wants to know: how many pictures are in the loop
                 // and how long the loop lasts.
                 "\"bg_extra_frames\":%d,\"bg_extra_baked\":%d,"
                 "\"bg_cycle_frames\":%d,\"bg_cycle_s\":%.2f,"
                 "\"bg_fps\":%d,\"bg_loop\":%s,\"bg_every_s\":%d,"
                 "\"alloc_blocks\":%u,\"free_blocks\":%u,"
                 "\"lv_int\":%u,\"lv_allocs\":%u,\"lv_peak_int\":%u,"
                 "\"compose_ms\":%d,\"plate_ms\":%d,\"text_ms\":%d,\"hands_ms\":%d,\"rest_ms\":%d,\""
                 "sweep_wakes\":%u,\"sweep_jitter_ms\":%u,\"sweep_jitter_max_ms\":%u,"
                 "\"sweep_early\":%u,\"sweep_late\":%u,\"sweep_dup\":%u,\"sweep_skip\":%u,"
                 "\"sweep_beat\":%d,\"sweep_frame_ms\":%d,"
                 "\"wifi_rssi\":%d,\"boot_reason\":\"%s\"}",
                 FW_VERSION, theme_select::activeSlug(), theme_style::themeLabel(),
                 (unsigned long)CUSTOM_WELD_HASH,
                 (unsigned long)theme_style::assetsFingerprint(),
                 (unsigned long)(millis() / 1000UL),
                 (unsigned)(ESP.getFreePsram() / 1024),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) / 1024),
                 (unsigned)(ESP.getFreeHeap() / 1024),
                 (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
                 host_fps(), host_lvgl_load(), host_flush_load(),
                 display_te() ? 1 : 0, display_stage() ? 1 : 0, host_te_load(), host_pushed_load(),
                 host_loop_per_s(), (unsigned)g_loopDelayMs,
                 host_screens_per_s(),
                 theme_style::clock().secondSweep   ? "true" : "false",
                 theme_style::clock().secondRailway ? "true" : "false",
                 clockview::sweepBeat(), clockview::sweepBeat() * 3600,
                 theme_style::clock().bgAnim.frames, host_bg_frames_baked(),
                 theme_style::clock().bgAnim.frames + 1,
                 (double)(theme_style::clock().bgAnim.frames + 1) /
                     (double)(theme_style::clock().bgAnim.fps < 1 ? 1 : theme_style::clock().bgAnim.fps),
                 theme_style::clock().bgAnim.fps,
                 theme_style::clock().bgAnim.loop ? "true" : "false",
                 theme_style::clock().bgAnim.everySec,
                 host_internal_alloc_blocks(), host_internal_free_blocks(),
                 (unsigned)orb_lv_live_int_bytes, (unsigned)orb_lv_live_int_count,
                 (unsigned)orb_lv_peak_int_bytes,
                 (int)(cFace + 0.5f), (int)(cPlate + 0.5f), (int)(cText + 0.5f),
                 (int)(cHands + 0.5f), (int)(cFace - cPlate - cText - cHands + 0.5f),
                 cad.wakes, cad.jitAvgMs, cad.jitMaxMs,
                 cad.early, cad.late, cad.dup, cad.skip,
                 cad.beat, (int)(cad.frameMs + 0.5f),
                 (int)WiFi.RSSI(),
                 // Was three cases and "other", which reported a USB-triggered reset
                 // and a panic as the same word. diag_log.cpp owns the full mapping; use
                 // it rather than keeping a second, shorter copy here that can disagree.
                 diag::resetReasonText());
        // snprintf reports what it WOULD have written, so this is the only way to notice.
        if (n < 0 || (size_t)n >= sizeof(b))
            Serial.printf("[health] JSON truncated: needed %d bytes, buffer is %u\n",
                          n, (unsigned)sizeof(b));
        g_web.send(200, "application/json", b);
    });
    g_web.on("/sdput", HTTP_POST, handleSdPutDone, handleSdPutUpload);   // Launch Kit pushes theme files here
    // "I am done sending." Without it the install overlay has no way to tell the end of a
    // transfer from the death of one — see update_ui::installed().
    g_web.on("/installed", HTTP_POST, []{
        update_ui::installed(g_sdUpCount);
        g_sdUpCount = 0;
        g_web.send(200, "text/plain", "ok");
    });
    // The page that drives /sdput from a browser, so a theme can arrive over WiFi from any
    // device on the network rather than only down a USB cable from a Chromium desktop.
    g_web.on("/install", []{ g_web.send_P(200, "text/html", INSTALL_PAGE); });
    // What is on the card, for the page above. The same answer the serial link gives, which
    // matters now that a cable is optional: Studio is served over HTTPS and can never call
    // this, so the device's own page is the only place the card's contents can be seen.
    g_web.on("/themes.json", []{
        static char slugs[theme_select::MAX_THEMES][theme_select::MAX_SLUG_LEN];
        const int n = theme_select::listInstalled(slugs);
        String out = "{\"active\":\"";
        out += theme_select::activeSlug();
        out += "\",\"themes\":[";
        for (int i = 0; i < n; ++i) {
            char label[64];
            theme_style::labelFor(slugs[i], label, sizeof(label));
            // Quotes are the only character that can appear in a theme name and break this;
            // a name is 40 characters of the user's own typing, not arbitrary bytes.
            String name(label);
            name.replace("\"", "'");
            if (i) out += ',';
            out += "{\"slug\":\""; out += slugs[i];
            out += "\",\"name\":\""; out += name; out += "\"}";
        }
        out += "]}";
        g_web.send(200, "application/json", out);
    });
    g_web.on("/themedel", HTTP_POST, []{
        const String slug = g_web.arg("slug");
        if (!slug.length()) { g_web.send(400, "text/plain", "missing slug"); return; }
        // removeInstalled refuses the theme being worn: every screen is drawing from that
        // folder right now. Switch first, then delete.
        if (!theme_select::removeInstalled(slug.c_str())) {
            g_web.send(409, "text/plain", "cannot delete the theme the Orb is wearing");
            return;
        }
        Serial.printf("[theme] deleted '%s' by request\n", slug.c_str());
        g_web.send(200, "text/plain", "ok");
    });
    g_web.on("/", handleRoot);
    g_web.on("/legacy", handleLegacyConfig);   // the old configuration form, unadvertised
    g_web.on("/save", HTTP_POST, handleSave);
    g_web.on("/wifi", HTTP_POST, handleWifi);
    g_web.on("/bright", handleBright);
    g_web.on("/vol", handleVol);
    g_web.on("/alerts", handleAlerts);
    g_web.on("/idle", handleIdle);
    g_web.on("/sweep", handleSweep);
    g_web.on("/airports", handleAirports);
    g_web.on("/ground", handleGround);
    g_web.on("/altmin", handleAltMin);
    g_web.on("/milonly", handleMilOnly);
    g_web.on("/trail", handleTrail);
    g_web.on("/maxac", handleMaxAc);
    g_web.on("/bigtext", handleBigText);
    g_web.on("/rotate", handleRotate);
    g_web.on("/units", handleUnits);
#if ORB_OTA_ENABLED
    g_web.on("/update", HTTP_GET, handleUpdatePage);
    g_web.on("/update", HTTP_POST,
        []() {
            const bool ok = !Update.hasError();
            g_web.send(200, "text/plain", ok ? "OK" : "FAIL");
            delay(800);
            if (ok) ESP.restart();
        },
        handleUpdateUpload);
#endif
    g_web.begin();

    // Everything is up. Noted for the log only: the "Ready, turn the knob" card that used
    // to gate a first boot after a firmware update is gone. It answered "is it finished?"
    // by interrupting a clock that was already showing, which is the one thing the
    // update_ui contract says must never happen. The answer now is the clock itself,
    // arriving once, after the splash, with nothing behind it.
    bool freshFirmware = false;
    {
        Preferences p;
        if (p.begin("orb", false)) {
            freshFirmware = p.getString("fwseen", "") != FW_VERSION;
            if (freshFirmware) p.putString("fwseen", FW_VERSION);
            p.end();
        }
    }
    update_ui::booted();

    // Now, and only now, the splash gets its three clean seconds and its fade. The clock
    // is already built underneath it (app_shell::begin() above, app index 0), seeded from
    // the RTC, so what the fade reveals is a live, correct clock and the boot is over.
    {
        const uint32_t pumpUntil = millis() + 3000 + 600 + 150;   // hold + fade + margin
        while (millis() < pumpUntil) {
            lv_timer_handler();
            delay(5);
        }
    }

    Serial.printf("setup done (firmware %s, %s)\n", FW_VERSION,
                  freshFirmware ? "first boot after an update" : "already seen this build");
}

void loop() {
    uint32_t lpT[LP_N + 1];
    lpT[0] = micros();
    // INPUT FIRST. The encoder is interrupt-driven, so no detent is ever lost — but this
    // used to run at the BOTTOM of the loop, after a full LVGL render and after the web
    // server. A detent arriving while the screen was drawing therefore waited for that
    // draw to finish, then the network work, then a SECOND full draw before anything
    // moved: two frames of latency on every turn, which is what made the knob feel
    // sluggish. Handling it first means a turn is acted on by the very next render.
    knob::poll();                   // drain detents/presses accumulated by the ISR
    // Before the input is routed, so a clock that ran out one second ago is already asking
    // by the time the next detent arrives rather than one frame later. Cheap: it compares
    // two integers unless the answer has actually changed.
    wind_notice::tick();
    // And step the crank toward the knob, on the loop's clock rather than on a timer of its
    // own. Returns immediately unless the wind screen is up.
    wind_notice::animate();
    update_hold_warning();          // countdown while the button is held (see build_hold_warning)
    if (knob::takeLongPress()) {    // held ~8 s -> manual recovery reboot
        Serial.println("[main] knob long-press -> reboot");
        diag::log("knob long-press -> reboot (app %s)", app_shell::name());
        delay(50);
        ESP.restart();
    }
    {
        int32_t kd = knob::takeDelta();
        bool pressed = knob::takePress();
        if (kd != 0 || pressed) {
            display::noteActivity();    // knob use keeps the screen awake
            // And brings it back NOW. The idle check below runs on the IMU's 400 ms tick,
            // and the first stranger to build one reported that a twist or a press did not
            // wake the dimmed screen while a rock did; whatever the panel was doing with the
            // deferred write, the knob is the one thing that must never fail to wake it, so
            // the brightness goes back on the same loop as the detent.
            if (g_idle) { g_idle = false; applyBrightness(); }
        }
        if (pressed) diag::log("push (app %s, browsing=%d, captured=%d)",
                               app_shell::name(), app_shell::browsing(), app_shell::captured());
        input_router::dispatch((int)kd, pressed);           // same 3-mode routing the sim uses
    }
    input_router::tick();                                    // a settling rock, resolved without new input

    lpT[1] = micros();
    display::loop();                // drive LVGL (render dirty areas + run timers)

    // Network and sensors last: they are throughput work, not interactive. handleClient()
    // in particular can spend real time on an /sdput chunk, and nothing about it should
    // sit between a knob turn and the frame that answers it.
    lpT[2] = micros();
    g_wm.process();                 // service the WiFi config portal (non-blocking)
    g_web.handleClient();           // serve the configuration web page
    orb_link::poll();               // answer Orb Studio over the USB cable (bounded, non-blocking)
    lpT[3] = micros();
    // Mid-install, lean into the port instead of the screen. Every chunk needs a round
    // trip through this loop, so at the radar's ~77 ms frame the transfer crawled at one
    // chunk per frame: 5 KB/s, against 18 KB/s with the loop free. The display is showing
    // the update overlay throughout, so the frames being skipped here are frames of a
    // screen nobody is looking at. Bounded so the knob and the watchdog still get their
    // turn even if the host stalls mid-file.
    if (orb_link::transferActive()) {
        const uint32_t until = millis() + 40;
        while (orb_link::transferActive() && (int32_t)(millis() - until) < 0) orb_link::poll();
    }

    // Themes arriving over WiFi: one file per pass, from here because the card is only
    // ever touched from this task. The update panel is up throughout, so the frames this
    // costs are frames of a screen nobody is looking at.
    if (theme_pull::active()) theme_pull::step();
    serial_wifi_join_tick();   // a join asked for over the cable; a no-op otherwise

    // THE FORCED RE-BAKE IS NOT DONE HERE, and the first version of it was.
    //
    // Baking decodes PNGs, and decode_png wants 424-651 KB of PSRAM for its output on top of
    // the ~355 KB it takes to read the file. At boot there is 7902 KB free and every asset
    // fits. From loop() the live screen is holding its art — canvas, rotation cache, hand
    // layers — and the measurement that caught this was 545 KB free: the fonts baked, being
    // raw copies that decode nothing, and every plate and every animation frame either
    // failed to decode or could not even be read. The endpoint "succeeded" and left the
    // device with FEWER frames baked than before it ran.
    //
    // So /rebake records the request and restarts, and setup() does the work where the
    // memory is. See the Preferences flag read there.

    // scheduled reboot after a fresh WiFi config (see setSaveConfigCallback)
    if (g_rebootAtMs && (int32_t)(millis() - g_rebootAtMs) >= 0) { delay(50); ESP.restart(); }

    // deferred theme switch from /theme (set() persists to NVS and reboots by itself)
    if (g_applySlugAtMs && (int32_t)(millis() - g_applySlugAtMs) >= 0) {
        g_applySlugAtMs = 0;
        // Say so BEFORE going down. theme_select::set() holds a 700 ms delay for exactly
        // this notice ("hold the 'restarting...' notice on screen long enough to actually
        // read"), but nothing on this path ever put one up: an install over the cable
        // showed "receiving files", then the screen died mid-count with no explanation,
        // which reads as a crash rather than as the middle of an update. Both the cable
        // and the WiFi push land here, so one call covers both.
        update_ui::rebooting();
        theme_select::set(g_pendingSlug.c_str());
    }

    // mDNS (and OTA, when it is compiled in): set up once WiFi is up.
    // ArduinoOTA::setHostname() used to be what registered the .local name, because it
    // calls MDNS.begin() internally. Compiling OTA out therefore took the device's whole
    // .local name with it and broke Launch Kit's pushes, which address it by name.
    // MDNS.begin() is now called here explicitly and does not depend on OTA at all.
    static bool mdnsUp = false;
    if (!mdnsUp && WiFi.status() == WL_CONNECTED) {
        if (!MDNS.begin(ORB_MDNS_HOST)) Serial.println("[mdns] begin failed");
        MDNS.addService("http", "tcp", 80);            // advertise the config web page
#if ORB_OTA_ENABLED
        ArduinoOTA.setHostname(ORB_MDNS_HOST);
        ArduinoOTA.begin();
        Serial.println("[ota] ready: pio run -e esp32-s3-amoled-175-ota -t upload");
#endif
        mdnsUp = true;
        Serial.println("[mdns] http://" ORB_MDNS_ADDR "/");
    }
#if ORB_OTA_ENABLED
    if (mdnsUp) ArduinoOTA.handle();
#endif

    // Push a fresh ADS-B snapshot to the radar (copy under the mutex, render outside).
    //
    // The swap itself always runs: it costs a pointer exchange under a 5ms lock, nothing
    // more, and is what lets g_snap hold real data even while nobody is looking at it.
    // radar::update() is the expensive half (coastline reprojection, glyph rebuilding, the
    // LVGL compositing tonight's whole sweep-smoothness investigation was about), and it
    // has no reason to run against a screen that is not the one on the glass right now, so
    // it is gated on g_radarViewActive below. checkAudioEvents() stays unconditional on
    // purpose: an emergency squawk is worth a ping whichever screen someone is looking at.
    if (g_acDirty) {
        if (xSemaphoreTake(g_ac_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            g_snap.swap(g_aircraft);   // O(1) handoff under the lock; render on g_snap outside it.
            g_acDirty = false;         // g_aircraft now holds the previous snapshot (overwritten next poll)
            xSemaphoreGive(g_ac_mutex);
            checkAudioEvents();                // ping new-in-range / emergency / military, any screen
            if (g_radarViewActive) {
                // Timed because this is the one chunk of per-poll work that lands on the
                // RENDER thread: everything else about a poll happens on core 0. If a poll
                // costs a visible stutter, this is where it is spent.
                const uint32_t upd0 = micros();
                radar::update(g_snap, g_settings); // rebuild the glyph/trail layer
                const uint32_t upd1 = micros();
                ui_on_data_updated();              // refresh card/list/stats
                const uint32_t upd2 = micros();
                // Only when it actually costs a frame. This ran on every poll while the
                // sweep stutter was being hunted, which is the right instrument but the
                // wrong volume once it is fixed: a healthy snapshot is ~25 ms and saying so
                // twice a second buries everything else on the console. 40 ms is half a
                // frame at the radar's ~13 fps, so anything printed here is a real regression.
                const uint32_t total = upd2 - upd0;
                if (total > 40000UL) {
                    Serial.printf("[perf] SLOW snapshot %u ac: update %lu us, ui %lu us, total %lu us\n",
                                  (unsigned)g_snap.size(),
                                  (unsigned long)(upd1 - upd0), (unsigned long)(upd2 - upd1),
                                  (unsigned long)total);
                }
            }
        }
    }
    // The catch-up render. A poll that landed while Flight Tracker was NOT on screen set
    // g_acDirty, which the block above deliberately ignored for the drawing half, so
    // g_snap can be sitting on real, current traffic the moment someone actually switches
    // over, with s_acs (radar_view's own render state) never told about any of it. This
    // fires exactly once, on the rising edge of g_radarViewActive, and draws from whatever
    // g_snap already holds, background-warmed data or not, so a scope that was already
    // being watched needs no catch-up (nothing to add) and a scope someone just switched
    // to shows what is actually out there instead of an empty dial waiting on the next
    // poll interval.
    {
        static bool s_wasRadarVisible = false;
        if (g_radarViewActive && !s_wasRadarVisible) {
            radar::update(g_snap, g_settings);
            ui_on_data_updated();
        }
        s_wasRadarVisible = g_radarViewActive;
    }
    if (g_weatherDirty) {
        g_weatherDirty = false;
        ui_on_data_updated();
    }
    // Headlines arrived on core 0; the labels are LVGL objects and may only be written
    // here. Cheap enough to do whether or not the screen is showing: it is five short
    // label writes, and doing it now means the screen is already right when someone
    // turns the knob to it rather than blank for a moment.
    if (g_intelDirty) {
        g_intelDirty = false;
        intelview::onHeadlinesReady();
    }
    if (g_tickerDirty) {
        g_tickerDirty = false;
        tickerview::onQuotesReady();
    }
    // The curved strip is advanced from here rather than from a timer of its own, so it
    // moves on the same clock as everything else the display does and cannot drift against
    // it. tick() returns immediately unless the theme actually curves its strip.
    tickerview::tick();
    if (g_wxRadarDirty) {
        g_wxRadarDirty = false;
        ui_on_data_updated();
    }
    if (g_cloudImageDirty) {
        g_cloudImageDirty = false;
        ui_on_data_updated();
    }

    // periodic: HUD clock + wifi/battery indicators
    static uint32_t lastStatus = 0;
    if (millis() - lastStatus > 5000) {
        lastStatus = millis();
        static int diagTick = 0;
        if (++diagTick >= 3) {   // every ~15s — a heap trend without flooding the ring buffer
            diagTick = 0;
            diag::log("heap %u min %u app %s", (unsigned)ESP.getFreeHeap(),
                      (unsigned)ESP.getMinFreeHeap(), app_shell::name());
            // Direct to Serial, not the diag ring buffer: this is instrumentation for the
            // 2026-08-22 memory investigation, wanted live over the cable rather than
            // competing for room in the compact RTC history. Fragmentation is the thing
            // "heap %u" above cannot show — a device can report 8 KB free and still be
            // unable to satisfy a 2 KB request if that 8 KB is forty scattered crumbs, which
            // is exactly the gap between free_bytes and largest_free_block below.
            {
                multi_heap_info_t hi;
                heap_caps_get_info(&hi, MALLOC_CAP_INTERNAL);
                // Frames since the previous [memdbg], i.e. a real fps over a known 15 s
                // window. host_fps() cannot serve this: it measures frames since ITS last
                // call and is only called by /health, so a single request always reads 0 —
                // which is exactly why this looked like a dead renderer earlier today.
                static uint32_t s_dbgFrames = 0, s_dbgMs = 0;
                const uint32_t nowFr = display_frames(), nowMsFr = millis();
                unsigned realFps = 0;
                if (s_dbgMs && nowMsFr > s_dbgMs)
                    realFps = (unsigned)((nowFr - s_dbgFrames) * 1000UL / (nowMsFr - s_dbgMs));
                s_dbgFrames = nowFr; s_dbgMs = nowMsFr;
                Serial.printf("[memdbg] internal free=%u largest=%u blocks(free/alloc)=%u/%u "
                              "stacks(adsb/audio/loop)=%u/%u/%u radar=%d fps=%u\n",
                              (unsigned)hi.total_free_bytes, (unsigned)hi.largest_free_block,
                              (unsigned)hi.free_blocks, (unsigned)hi.allocated_blocks,
                              (unsigned)(g_adsbTaskHandle ? uxTaskGetStackHighWaterMark(g_adsbTaskHandle) : 0),
                              (unsigned)audio_stack_free_bytes(),
                              (unsigned)uxTaskGetStackHighWaterMark(nullptr),
                              (int)g_radarViewActive, realFps);
#if ORB_LV_STATS
                // Every FOURTH [memdbg], i.e. once a minute, and only when a number has
                // actually moved.
                //
                // At 115200 baud these three lines are about 300 bytes, and Serial.printf
                // blocks the render loop while they go out: measured at roughly 50 ms of
                // every second in the windows they landed in, which showed up as a real fps
                // dip and briefly looked like the animation burst I was hunting. A
                // diagnostic that perturbs the thing it measures has to be rare.
                static int      s_lvEvery = 0;
                static uint32_t s_lvPrevInt = 0;
                static uint32_t s_lvPrevCount = 0;
                const bool lvMoved = (orb_lv_live_int_bytes != s_lvPrevInt) ||
                                     (orb_lv_live_int_count != s_lvPrevCount);
                s_lvPrevInt   = orb_lv_live_int_bytes;
                s_lvPrevCount = orb_lv_live_int_count;
                if (++s_lvEvery >= 4 && lvMoved) {
                    s_lvEvery = 0;
                    // The interesting state is the one AFTER a theme is up and apps have been
                    // switched, which no boot mark can reach.
                    Serial.printf("[lvmem] runtime: held %u B internal in %u allocs (peak %u), "
                                  "psram %u B in %u; bands <64:%u <128:%u <256:%u <512:%u "
                                  "<1k:%u <2k:%u <4k:%u 4k+:%u\n",
                                  (unsigned)orb_lv_live_int_bytes, (unsigned)orb_lv_live_int_count,
                                  (unsigned)orb_lv_peak_int_bytes,
                                  (unsigned)orb_lv_live_ext_bytes, (unsigned)orb_lv_live_ext_count,
                                  (unsigned)orb_lv_hist_count[0], (unsigned)orb_lv_hist_count[1],
                                  (unsigned)orb_lv_hist_count[2], (unsigned)orb_lv_hist_count[3],
                                  (unsigned)orb_lv_hist_count[4], (unsigned)orb_lv_hist_count[5],
                                  (unsigned)orb_lv_hist_count[6], (unsigned)orb_lv_hist_count[7]);
                    // BYTES per band as well as counts. The first capture printed only counts,
                    // and a count cannot answer "how much would a lower threshold move?" — 1612
                    // allocations under 64 bytes could be 30 KB or 60 KB and the two lead to
                    // different decisions. This is the line that settles it.
                    Serial.printf("[lvmem] runtime bytes: <64:%u <128:%u <256:%u <512:%u "
                                  "<1k:%u <2k:%u <4k:%u 4k+:%u\n",
                                  (unsigned)orb_lv_hist_bytes[0], (unsigned)orb_lv_hist_bytes[1],
                                  (unsigned)orb_lv_hist_bytes[2], (unsigned)orb_lv_hist_bytes[3],
                                  (unsigned)orb_lv_hist_bytes[4], (unsigned)orb_lv_hist_bytes[5],
                                  (unsigned)orb_lv_hist_bytes[6], (unsigned)orb_lv_hist_bytes[7]);
                }
#endif
            }
        }
#if DEBUG_MEM
        static uint32_t lastFrames = 0;
        const uint32_t fr = display_frames();
        const unsigned fps = (fr - lastFrames) / 5;
        lastFrames = fr;
        Serial.printf("[mem] heap %u (min %u, biggest %u) | psram %u free | up %lus | aircraft %d | fps %u\n",
                      (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMinFreeHeap(),
                      (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
                      (unsigned)ESP.getFreePsram(), (unsigned long)(millis() / 1000),
                      (int)g_snap.size(), fps);
#endif
        char clk[8] = "--:--";
        struct tm ti;
        // orb_local_time, not getLocalTime(&ti, 0): that one can answer false without
        // reading the clock at all (orb_time.h). Here it made the header time blink to
        // --:-- and could hand the hourly chime a bogus hour.
        const bool haveTime = orb_local_time(&ti);
        if (haveTime) {
            snprintf(clk, sizeof(clk), "%02d:%02d", ti.tm_hour, ti.tm_min);
            char date[20];
            strftime(date, sizeof(date), "%d %b %Y", &ti);   // e.g. "08 Jun 2026"
            ui_set_date(date);
            // Clock chime: once per quarter-hour change, not at boot. `slot` counts quarters
            // since midnight, so a change of slot is a quarter having struck and the low two
            // bits say which: 0 is the top of the hour, 1/2/3 are :15 :30 :45. Quarters only
            // sound for the synthesised tunes and only when the toggle is on; the hour is what
            // this branch always did.
            static int lastChimeSlot = -1;
            const int slot = ti.tm_hour * 4 + ti.tm_min / 15;
            if (lastChimeSlot < 0) lastChimeSlot = slot;
            else if (slot != lastChimeSlot) {
                lastChimeSlot = slot;
                const int quarter = slot & 3;
                // Whatever is selected in Settings, from flash or from any theme on the
                // card. Not the worn theme's own chime: see the note on host_chime_count().
                //
                // ONLY ON THE CLOCK, which is Zion's call and a better rule than the one it
                // replaces. A chime is a clock's feature. Ringing it over the flight tracker
                // talks across the aircraft alerts that screen exists to give you, and over
                // the camera or the news it is an interruption from an app you are not in.
                //
                // It also shrinks the thing I was uneasy about. Chimes stream off the SD card,
                // and the card is only safe for one reader at a time; requiring the clock to
                // be on screen means the camera cannot be open and the map is not fetching
                // roads while a chime plays, which is most of the overlap that worried me.
                // A limitation, deliberately taken, rather than a lock hoping to be enough.
                const bool onClock = !app_shell::browsing()
                                  && app_shell::index() == app_shell::APP_CLOCK;
                const chime_schedule::Plan plan = chime_schedule::planFor(g_chimeCfg, ti.tm_hour, quarter);
                if (g_soundChime && onClock && plan.play && audio_present())
                    ring_scheduled(ti, quarter, plan.strikeOnly);
            }
        }
        const bool wifiUp = (WiFi.status() == WL_CONNECTED);
        const int  rssi   = wifiUp ? (int)WiFi.RSSI() : -127;
        // "fresh" = we got aircraft data recently. Catches a stalled feed (weak WiFi dropping
        // polls intermittently) that never trips the consecutive-fail counter -> aircraft
        // freeze but the icon would otherwise stay white.
        const bool feedFresh = wifiUp && (millis() - g_lastFeedOkMs < 18000UL);
        ui_set_status(wifiUp, feedFresh, rssi, clk);
        // First time WiFi is seen up on a device with no location, ask the network where it
        // is. Here rather than in setup() because WiFi associates seconds after boot, and
        // once per boot rather than on a timer because a network that refuses the lookup
        // will keep refusing it and the owner can always pick a place in Settings instead.
        if (!g_locateTried && wifiUp && !g_locationSet) {
            g_locateTried = true;
            host_locate_if_unset();
        }
        // Same two facts, said in words on the scope itself. The HUD's amber bars already
        // encode this, but a colour change on a signal icon is not something anyone reads as
        // "somebody else's server is down" — which is what it almost always means.
        radar::setFeedStatus(wifiUp, (uint32_t)((millis() - g_lastFeedOkMs) / 1000UL),
                             g_locationSet);
        char net[112];
        if (WiFi.status() == WL_CONNECTED)
            // Two lines, and NO coordinates. UX-028 says what the splash must carry - the
            // firmware version, the theme's name, its author and the data credits - and the
            // config address is not on that list at all; it arrived here from the old
            // touch-only Stats screen and stayed. The centre point was diagnostic rather
            // than an address, it was the longest string on the screen, and it now lives on
            // Settings > Location where somebody checking their location will look for it.
            snprintf(net, sizeof(net), "Configure at " ORB_MDNS_ADDR "\n%s",
                     WiFi.localIP().toString().c_str());
        else if (g_wm.getConfigPortalActive())
            snprintf(net, sizeof(net), "WiFi setup:\njoin \"The Orb Setup\"");
        else {
            // The portal is not up, so "join The Orb Setup" would send somebody looking for
            // an access point that does not exist. What is true instead: a network is
            // stored and the Orb is still trying to reach it (see the boot block).
            char ssid[33];
            host_wifi_saved_ssid(ssid, sizeof(ssid));
            if (ssid[0]) snprintf(net, sizeof(net), "Reconnecting to\n%s", ssid);
            else         snprintf(net, sizeof(net), "No WiFi:\nSettings > WiFi");
        }
        settingsview::setNetInfo(net);   // shown on Settings > About (was the Stats screen)
        // The centre point the scope is actually using, shown on Settings > Location. Same
        // contract as setNetInfo: safe every loop, only redraws while that page is open.
        settingsview::setHomeCoords(g_settings.homeLat, g_settings.homeLon, g_locationSet);
        const bool bpresent = battery_present();
        ui_set_battery(battery_percent(), battery_charging(), bpresent);
        g_onBattery = bpresent && !battery_charging();
        // once NTP has a real fix, persist it to the RTC (core 1 only)
        if (!g_rtcSynced && time(nullptr) > 1700000000L) {
            time_t now = time(nullptr);
            struct tm utc;
            gmtime_r(&now, &utc);
            if (rtc_write(&utc)) { g_rtcSynced = true; Serial.println("[rtc] saved NTP time"); }
        }
        // GPS used to re-centre the radar from here whenever a fix moved more than a
        // kilometre. It is gone. UX-025 gives the device two location inputs — the network
        // it joins, and a location the owner picks in Settings — and says the manual one
        // always wins; a third input that moved the centre on its own could not be
        // reconciled with that. UX-026 is blunter still: GPS is never read, on any board,
        // ever. The LC76G driver stays in the tree (src/gps.cpp) and nothing calls it.
        //
        // The live re-centre this block performed was worth keeping, and it did not go: it
        // is apply_location_live() below, which is what the boot-time lookup uses to move
        // the scope without a reboot.
    }

    // Movement wakes the screen. Read fast, because a knock is short; only while the
    // screen is up (face-down sleep is deliberate and flipping the Orb back is what ends
    // it). Motion also counts as activity while awake, so a desk that is being used does
    // not dim the Orb sitting on it.
    static uint32_t lastMotion = 0;
    if (!g_asleep && millis() - lastMotion > 50) {
        lastMotion = millis();
        if (imu_motion() > 0) {
            display::noteActivity();
            if (g_idle) {
                g_idle = false;
                applyBrightness();
                Serial.println("[imu] motion woke the screen");
            }
        }
    }

    // face-down -> screen off (IMU); flip face-up to wake
    static uint32_t lastImu = 0;
    static int fdCount = 0;
    if (millis() - lastImu > 400) {
        lastImu = millis();
        const int fd = imu_facedown();              // 1 down, 0 not, -1 read error
        if (fd > 0)       { if (fdCount < 8) fdCount++; }
        else if (fd == 0) fdCount = 0;              // -1 (I2C hiccup): leave the counter as-is
        const bool sleep = (fdCount >= 4);   // ~1.6 s face-down
        const bool idle  = g_idleDimMs > 0 && display::inactiveMs() > g_idleDimMs;
        if (sleep != g_asleep || idle != g_idle) {
            g_asleep = sleep;
            g_idle = idle;
            applyBrightness();
        }
    }

    lpT[4] = micros();
    // Tunable so the trade between pass rate and leaving other tasks room can be measured on a
    // running Orb. Clamped at 1: zero stops yielding to this core's idle task.
    delay(g_loopDelayMs);
    lpT[5] = micros();
    loop_phase_report(lpT);
}
