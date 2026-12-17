# Tick sounds

A theme can ship recorded ticks (`tick1.pcm` ... in the theme, see `theme_audio.h`), and when it
does not the clock is silent. **Settings > Sound > Tick sound** gives the device its own choice,
synthesised in `src/tick_synth.cpp`:

| Sound | What it is |
| --- | --- |
| Off (theme's own) | No device tick; a theme's own ticks still play if it ships any. The default. |
| Wood | A soft, round wooden knock. |
| Clockwork | A dry, bright escapement click. |
| Tick-Tock | Two alternating pitches, tick then tock. |
| Grandfather | A low, slow pendulum tock. |
| Quartz | A tiny electronic tick. |

A theme that ships its own ticks overrides this choice; the device tick is the fallback for themes that do not. Pressing the row moves to the next and plays it at the tick level.
"Theme's own" overrides the theme's bank. It rides the existing **Tick level** setting and the
same two-second settle and three-second fade-in the recorded ticks get.

Test: `g++ -std=c++17 -O2 -Isrc tests/tick_synth_test.cpp src/tick_synth.cpp -o /tmp/tst && /tmp/tst [wav_dir]`
