#include "radio.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

namespace radio {

namespace {
struct Station { char name[40]; char genre[28]; char url[200]; };

constexpr int MAX_STATIONS = 24;
Station s_st[MAX_STATIONS];
int     s_n = 0;

void add(const char *n, const char *g, const char *u) {
    if (s_n >= MAX_STATIONS) return;
    snprintf(s_st[s_n].name, sizeof(s_st[s_n].name), "%s", n);
    snprintf(s_st[s_n].genre, sizeof(s_st[s_n].genre), "%s", g);
    snprintf(s_st[s_n].url, sizeof(s_st[s_n].url), "%s", u);
    ++s_n;
}
void defaults() {
    s_n = 0;
    add("Radio Paradise",     "Eclectic rock",   "http://stream.radioparadise.com/mp3-128");
    add("Radio Swiss Jazz",   "Jazz",            "http://stream.srg-ssr.ch/srgssr/rsj/mp3/128");
    add("Radio Swiss Classic","Classical",       "http://stream.srg-ssr.ch/srgssr/rsc_de/mp3/128");
    add("Your Classical",     "Relaxing classical", "http://relax.stream.publicradio.org/relax.mp3");
    add("NPR News",           "News, 24 hours",  "http://npr-ice.streamguys1.com/live.mp3");
    add("977 The 80s",        "80s hits",        "http://17573.live.streamtheworld.com/977_80_SC");
    add("977 Country",        "Country",         "http://26343.live.streamtheworld.com/977_COUNTRY_SC");
    add("LBC",                "News talk, UK",   "http://media-sov.musicradio.com/LBC973MP3Low");
}
}  // namespace

int         count() { return s_n; }
const char *name(int i)  { return (i >= 0 && i < s_n) ? s_st[i].name  : ""; }
const char *genre(int i) { return (i >= 0 && i < s_n) ? s_st[i].genre : ""; }

}  // namespace radio

#ifdef ARDUINO
// ============================================================================ device ==========
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <SD.h>
#include "esp_heap_caps.h"
#include "audio.h"
#include "sdcard.h"
#include "theme_sd.h"
#include "MP3DecoderHelix.h"
#include "radio_resample.h"

namespace radio {
namespace {

constexpr size_t RING_BYTES   = 96 * 1024;   // about six seconds at 128 kbps, in PSRAM
constexpr size_t PREBUFFER    = 24 * 1024;   // start playing once this much has arrived
constexpr int    OUT_RATE     = 16000;

volatile State s_state = IDLE;
volatile int   s_cur   = -1;
volatile int   s_want  = -1;          // station asked for; the reader task acts on it
volatile bool  s_quit  = false;       // both tasks should end
volatile int   s_level = 0;
char           s_msg[48] = "";
TaskHandle_t   s_reader = nullptr, s_decoder = nullptr;
volatile bool  s_readerDone = true, s_decoderDone = true;

uint8_t       *s_ring = nullptr;
volatile size_t s_head = 0, s_tail = 0;   // bytes ever written / read
volatile uint32_t s_gen = 0;              // bumps on every retune: the decoder starts clean

size_t ringAvail() { return s_head - s_tail; }
size_t ringFree()  { return RING_BYTES - ringAvail(); }
void ringPut(const uint8_t *d, size_t n) {
    for (size_t i = 0; i < n; ++i) s_ring[(s_head + i) % RING_BYTES] = d[i];
    s_head += n;
}
size_t ringGet(uint8_t *d, size_t n) {
    const size_t a = ringAvail();
    if (n > a) n = a;
    for (size_t i = 0; i < n; ++i) d[i] = s_ring[(s_tail + i) % RING_BYTES];
    s_tail += n;
    return n;
}

void setMsg(const char *m) { snprintf(s_msg, sizeof(s_msg), "%s", m); Serial.printf("[radio] %s\n", m); }

bool parseUrl(const char *url, char *host, size_t hl, uint16_t &port, char *path, size_t pl) {
    if (strncmp(url, "http://", 7) != 0) return false;
    const char *h = url + 7;
    const char *slash = strchr(h, '/');
    const size_t hostPortLen = slash ? (size_t)(slash - h) : strlen(h);
    char hp[96];
    if (hostPortLen == 0 || hostPortLen >= sizeof(hp)) return false;
    memcpy(hp, h, hostPortLen); hp[hostPortLen] = 0;
    port = 80;
    if (char *c = strchr(hp, ':')) { *c = 0; port = (uint16_t)atoi(c + 1); }
    snprintf(host, hl, "%s", hp);
    snprintf(path, pl, "%s", slash ? slash : "/");
    return true;
}

// Open the stream and read past the headers. Follows up to three redirects.
bool openStream(WiFiClient &c, const char *url0) {
    char url[240];
    snprintf(url, sizeof(url), "%s", url0);
    for (int hop = 0; hop < 4; ++hop) {
        char host[96], path[200]; uint16_t port;
        if (!parseUrl(url, host, sizeof(host), port, path, sizeof(path))) { setMsg("Unsupported address"); return false; }
        c.stop();
        c.setTimeout(6);
        if (!c.connect(host, port, 6000)) { setMsg("Cannot reach station"); return false; }
        c.printf("GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: Mozilla/5.0 (The Orb)\r\nAccept: */*\r\nIcy-MetaData: 0\r\nConnection: close\r\n\r\n", path, host);
        char line[256];
        int code = 0; char loc[240] = "";
        bool first = true;
        const uint32_t t0 = millis();
        for (;;) {
            if (s_quit || millis() - t0 > 8000) { setMsg("No answer"); return false; }
            if (!c.connected() && !c.available()) { setMsg("Station hung up"); return false; }
            if (!c.available()) { delay(5); continue; }
            const int n = c.readBytesUntil('\n', line, sizeof(line) - 1);
            line[n > 0 ? n : 0] = 0;
            if (n > 0 && line[n - 1] == '\r') line[n - 1] = 0;
            if (first) { first = false; const char *sp = strchr(line, ' '); code = sp ? atoi(sp + 1) : 0; continue; }
            if (line[0] == 0) break;                                    // end of headers
            if (!strncasecmp(line, "location:", 9)) { const char *v = line + 9; while (*v == ' ') ++v; snprintf(loc, sizeof(loc), "%s", v); }
        }
        if (code == 200) return true;
        if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308) && loc[0]) { snprintf(url, sizeof(url), "%s", loc); continue; }
        char m[40]; snprintf(m, sizeof(m), "Station says %d", code); setMsg(m);
        return false;
    }
    setMsg("Too many redirects");
    return false;
}

// ---- decoder side: MP3 frames -> 16 kHz stereo ----
radio_resample::Resampler s_rs;
int       s_peakAcc = 0;

void flushOut() {
    if (s_rs.nOut > 0) { audio_stream_write(s_rs.out, s_rs.nOut); s_rs.nOut = 0; }
}

void onPcm(MP3FrameInfo &info, short *pcm, size_t len, void *) {
    if (info.samprate <= 0 || info.nChans <= 0) return;
    s_rs.feed(pcm, len / info.nChans, info.nChans, info.samprate, flushOut);
    // Meter: how loud the last few hundred frames were, with a slow fall so it reads as a meter.
    const int now = (s_rs.peak * 100) / 16000;
    s_rs.peak = s_rs.peak * 3 / 4;
    s_level = now > 100 ? 100 : (now > s_level ? now : (s_level * 7 + now) / 8);
}

void decoderTask(void *) {
    uint8_t *chunk = (uint8_t *)heap_caps_malloc(1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    libhelix::MP3DecoderHelix *dec = nullptr;
    uint32_t gen = 0xFFFFFFFFu;
    bool primed = false;
    while (!s_quit) {
        if (gen != s_gen) {                       // new station: fresh decoder, wait to prebuffer
            gen = s_gen;
            if (dec) { dec->end(); delete dec; dec = nullptr; }
            s_rs = radio_resample::Resampler();
            primed = false;
            audio_stream_flush();
        }
        if (s_state == FAILED || s_state == IDLE || s_state == CONNECTING) { delay(40); continue; }
        if (!primed) {
            if (ringAvail() < PREBUFFER) { delay(30); continue; }
            primed = true;
            dec = new libhelix::MP3DecoderHelix();
            dec->setDataCallback(onPcm);
            dec->begin();
            s_state = PLAYING; setMsg("Playing");
        }
        const size_t n = ringGet(chunk, 1024);
        if (n == 0) {                             // ran dry: rebuffer rather than stutter on
            if (s_state == PLAYING) { s_state = BUFFERING; setMsg("Buffering..."); primed = false; flushOut(); if (dec) { dec->end(); delete dec; dec = nullptr; } }
            delay(30);
            continue;
        }
        dec->write(chunk, n);
        static uint32_t lastLog = 0, lastTail = 0;
        if (millis() - lastLog > 5000) {
            const uint32_t dt = millis() - lastLog; lastLog = millis();
            Serial.printf("[radio] consuming %u bytes/s\n", (unsigned)(((uint32_t)s_tail - lastTail) * 1000UL / dt)); lastTail = (uint32_t)s_tail;
            Serial.printf("[radio] playing: ring %u KB, rate %d Hz, level %d, free heap %u, stack spare dec/rd %u/%u\n",
                          (unsigned)(ringAvail() / 1024), s_rs.inRate, (int)s_level, (unsigned)ESP.getFreeHeap(),
                          (unsigned)uxTaskGetStackHighWaterMark(nullptr), (unsigned)(s_reader ? uxTaskGetStackHighWaterMark(s_reader) : 0));
        }
        if (s_state != PLAYING) { s_state = PLAYING; setMsg("Playing"); }
    }
    flushOut();
    if (dec) { dec->end(); delete dec; }
    free(chunk);
    audio_stream_flush();
    s_decoderDone = true;
    vTaskDelete(nullptr);
}

void readerTask(void *) {
    WiFiClient *c = new WiFiClient();
    uint8_t *buf = (uint8_t *)heap_caps_malloc(1460, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int have = -2;
    while (!s_quit) {
        if (have != s_want) {                      // tune (or retune)
            have = s_want;
            c->stop();
            s_head = s_tail = 0; ++s_gen;
            if (have < 0) { delay(50); continue; }
            s_cur = have; s_state = CONNECTING; setMsg("Tuning...");
            if (WiFi.status() != WL_CONNECTED) { s_state = FAILED; setMsg("No WiFi"); continue; }
            if (!openStream(*c, s_st[have].url)) { if (!s_quit) s_state = FAILED; continue; }
            s_state = BUFFERING; setMsg("Buffering...");
        }
        if (s_state == FAILED || have < 0) { delay(60); continue; }
        if (!c->connected() && !c->available()) {
            // Dropped mid-stream: reconnect to the same station once the old data is gone.
            s_state = CONNECTING; setMsg("Reconnecting...");
            if (!openStream(*c, s_st[have].url)) { if (!s_quit) s_state = FAILED; continue; }
            s_state = BUFFERING; setMsg("Buffering...");
        }
        const size_t room = ringFree();
        if (room < 1460) { delay(8); continue; }
        const int got = c->read(buf, 1460);
        if (got > 0) ringPut(buf, (size_t)got); else delay(6);
    }
    c->stop(); delete c; free(buf);
    s_readerDone = true;
    vTaskDelete(nullptr);
}

void startTasks() {
    if (!s_ring) s_ring = (uint8_t *)heap_caps_malloc(RING_BYTES, MALLOC_CAP_SPIRAM);
    if (!s_ring) { s_state = FAILED; setMsg("Out of memory"); return; }
    s_quit = false; s_readerDone = s_decoderDone = false;
    xTaskCreatePinnedToCore(readerTask,  "radio_rd", 5120, nullptr, 1, &s_reader,  0);
    xTaskCreatePinnedToCore(decoderTask, "radio_dec", 6144, nullptr, 1, &s_decoder, 1);
}

}  // namespace

void begin() {
    defaults();
    if (!sdcard::mounted()) return;
    theme_sd::lock();
    File f = SD.open("/stations.json", FILE_READ);
    if (f) {
        JsonDocument doc;
        if (!deserializeJson(doc, f) && doc.is<JsonArray>() && doc.as<JsonArray>().size() > 0) {
            s_n = 0;
            for (JsonObject o : doc.as<JsonArray>()) add(o["name"] | "Station", o["genre"] | "", o["url"] | "");
            Serial.printf("[radio] %d stations from /stations.json\n", s_n);
        }
        f.close();
    }
    theme_sd::unlock();
}

int savedIndex() {
    Preferences p; int i = 0;
    if (p.begin("capsuleradar", true)) { i = p.getInt("radioSt", 0); p.end(); }
    return (i >= 0 && i < s_n) ? i : 0;
}

int savedVolume() {
    Preferences p; int v = 70;
    if (p.begin("capsuleradar", true)) { v = p.getInt("radioVol", 70); p.end(); }
    return v < 0 ? 0 : (v > 100 ? 100 : v);
}

void setVolume(int pct, bool save) {
    audio_stream_set_gain(pct);
    if (!save) return;
    Preferences p; if (p.begin("capsuleradar", false)) { p.putInt("radioVol", pct); p.end(); }
}

void tune(int idx) {
    if (idx < 0 || idx >= s_n) return;
    Preferences p; if (p.begin("capsuleradar", false)) { p.putInt("radioSt", idx); p.end(); }
    s_want = idx; s_cur = idx;
    if (s_readerDone && s_decoderDone) { s_want = idx; startTasks(); }
}

void stop() {
    s_want = -1;
    s_quit = true;
    const uint32_t t0 = millis();
    while ((!s_readerDone || !s_decoderDone) && millis() - t0 < 2500) delay(10);
    if (s_ring) { heap_caps_free(s_ring); s_ring = nullptr; }
    s_state = IDLE; s_cur = -1; s_level = 0; setMsg("");
}

State       state()   { return s_state; }
int         current() { return s_cur; }
const char *status()  { return s_state == IDLE ? "Stopped" : s_msg; }
int         level()   { return s_state == PLAYING ? s_level : 0; }

}  // namespace radio

#else
// ============================================================================ simulator =======
namespace radio {
static State s_simState = IDLE; static int s_simCur = -1; static int s_simLevel = 0;
void begin() { defaults(); }
int  savedIndex() { return 0; }
int  savedVolume() { return 70; }
void setVolume(int, bool) {}
void tune(int i) { if (i >= 0 && i < s_n) { s_simCur = i; s_simState = PLAYING; } }
void stop() { s_simState = IDLE; s_simCur = -1; }
State state() { return s_simState; }
int current() { return s_simCur; }
const char *status() { return s_simState == PLAYING ? "Playing" : "Stopped"; }
int level() { s_simLevel = (s_simLevel * 5 + (rand() % 80)) / 6; return s_simState == PLAYING ? s_simLevel : 0; }
}  // namespace radio
#endif
