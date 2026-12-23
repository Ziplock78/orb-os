#pragma once
// Internet radio: plain-HTTP MP3 streams, decoded with Helix, resampled to the device's 16 kHz
// playback format and fed to the speaker through audio_stream_write().
//
// Only runs while somebody is listening. tune() starts a reader task and a decoder task and
// stop() ends both and gives their memory back, because internal RAM is what TLS for every other
// screen needs (docs/memory.md). The station list is compiled in and can be replaced by a
// /stations.json on the SD card: [{"name":"...","genre":"...","url":"http://host/path"}].
// HTTP only: a TLS stream would cost the RAM that is already the scarce thing. Redirects
// (http to http) are followed.
//
// The desktop simulator has no audio; there the engine is a stub that pretends to play so the
// screen can be exercised.
#include <stdint.h>

namespace radio {

enum State { IDLE = 0, CONNECTING, BUFFERING, PLAYING, FAILED };

void        begin();                 // load the station list (SD override if present)
int         count();
const char *name(int idx);
const char *genre(int idx);
int         savedVolume();           // 0..100, NVS; 70 the first time
void        setVolume(int pct, bool save);   // the stream's own level on top of the master volume
int         savedIndex();            // the last station listened to (NVS)

void        tune(int idx);           // start or switch; returns immediately
void        stop();
State       state();
int         current();               // station tuned, or -1 when stopped
const char *status();                // short human text: "Tuning...", "Playing", "No signal: ..."
int         level();                 // 0..100, how loud the last moment was, for the meter

}  // namespace radio
