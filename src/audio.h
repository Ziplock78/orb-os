#pragma once
// ES8311 codec + speaker: short alert "pings". Device-only.
//
// Bus discipline: the ES8311 is configured over the shared I2C bus, so audio_begin()
// MUST run on core 1 (setup), like the other I2C devices. Playback afterwards only
// touches the I2S peripheral + the PA GPIO (no I2C), so it runs in its own task.
#include <stdbool.h>

enum AudioCue {
    AUDIO_NEW   = 0,   // new aircraft entered range (soft single beep)
    AUDIO_ALERT = 1,   // emergency / military contact (urgent double beep)
    AUDIO_CHIME = 3,   // top-of-hour clock chime (gentle descending phrase)
    AUDIO_WIND  = 5,   // one detent of winding the clock's mainspring (a short dry tick)
};

bool audio_begin();                 // init ES8311 + I2S + PA + playback task (call on core 1)
#include <stdint.h>
#include <stddef.h>
uint32_t audio_stack_free_bytes();  // bytes of its stack never touched, for /taskmem
bool audio_present();
void audio_set_volume(int pct);     // 0..100 (software amplitude)
void audio_set_muted(bool muted);
void audio_play(AudioCue cue);      // non-blocking: signals the playback task
// Play a caller-owned PCM buffer: 16 kHz, 16-bit, stereo interleaved, the same format the
// built-in chimes are in. Non-blocking. The buffer must outlive the playback, which is why
// theme_audio holds its sounds for as long as the theme is active rather than handing over
// something it is about to free.
// `ignoreMute` is for a preview: picking a chime out of a menu is a deliberate "let me hear
// it", the same reason cue 4 and the self-test ignore mute, and a picker that plays nothing
// because the device is muted is a picker you cannot use.
// `trimPct` scales this one sound against the device volume, 0..100, and 0 plays nothing at
// all rather than writing silence to the speaker. It exists because the clock's tick and the
// hourly chime are the two sounds somebody lives with rather than hears occasionally: an
// aircraft alert is welcome at whatever the volume knob says, and a tick at that level is a
// dripping tap. See audio_set_tick_level.
void audio_play_pcm(const uint8_t *pcm, size_t bytes, bool ignoreMute = false, int trimPct = 100);

// How loud the clock's tick and the hourly chime are, each against the device volume, 0..100.
// Zero is off.
//
// Deliberately low, because a theme that arrives ticking at full volume is one somebody
// switches off rather than turns down, and the quiet version is the one that earns its place
// on a desk. The TICK starts at 20 and the chime at 30: a chime is an event once an hour and
// a tick is a thing in the room all day, so the tick has to be quieter than feels right when
// you are listening for it. Zion's number, after living with it.
void audio_set_tick_level(int pct);
int  audio_tick_level();
void audio_set_chime_level(int pct);
int  audio_chime_level();
// Stop `pcm` if it is playing and WAIT until the playback task has let go of it, so the
// caller can free it. Interrupting alone is not enough: the task can be halfway through a
// chunk when the request to stop arrives, and freeing under it is a use-after-free that would
// surface as noise or a crash rather than as anything obviously about audio. Bounded, so a
// wedged task cannot hang the caller.
void audio_release_pcm(const uint8_t *pcm);

// Play raw PCM straight off the SD card, in pieces, without loading it first.
//
// This is what lets a chime be as long as somebody wants. Holding one in memory is what
// created a length limit at all, and on a chip where the clock alone takes two and a half
// megabytes there is no length that would be both generous and safe. A chime rings once an
// hour; the card has an easy time of it.
//
// `preview` means somebody is browsing the picker: it ignores mute, and it is the one thing
// allowed to cut a chime short. Otherwise a chime plays to the end, because an aircraft beep
// arriving at ten past the hour has no business truncating it.
void audio_play_file(const char *path, bool preview = false);
void audio_selftest();              // ~2 s continuous tone for by-ear verification

// Named chime library (real recorded audio, baked into flash — see chime_westminster.h).
// AUDIO_CHIME plays whichever index is currently selected via audio_set_chime().
int         audio_chime_count();          // number of chimes available
const char *audio_chime_name(int idx);    // display name, bounds-checked
int         audio_chime_index();          // currently selected chime
void        audio_set_chime(int idx);     // select active chime (caller persists the index)
void        audio_preview_chime(int idx); // play a specific chime once, ignoring mute (picker UI)

// Synthesised quarter-hour chimes (see chime_synth.h). `style` is a chime_synth::Style;
// `quarter` is 0 for the top of the hour (full tune, then one strike per hour) and 1/2/3 for
// :15/:30/:45, which play a growing slice of the tune. Non-blocking, like audio_play().
// Real ones are SUSTAINED and honour mute, so an aircraft beep cannot cut the hour short; a
// preview ignores mute and is the one thing allowed to interrupt, for the same reason as
// audio_play_file().
void audio_play_synth_chime(int style, int hour24, int quarter, bool preview = false);

// Continuous playback for the internet radio: 16 kHz, 16-bit, stereo interleaved, `frames`
// stereo frames. Blocks for as long as the DMA takes to accept them, which is what paces the
// decoder. Follows device volume and mute, yields to every cue, returns false if the port was
// held too long (a chime ringing) and the audio was dropped.
bool audio_stream_write(const int16_t *stereo, size_t frames);
void audio_stream_set_gain(int pct);   // radio's own level 0..100, on top of the master volume
void audio_stream_flush();   // silence what the DMA still holds
