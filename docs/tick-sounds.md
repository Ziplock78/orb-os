# Tick sounds

A theme can ship recorded ticks (`tick1.pcm` ... in the theme, see `theme_audio.h`), and when it
does not the clock is silent. **Settings > Sound > Tick sound** gives the device its own choice,
synthesised in `src/tick_synth.cpp`:

| Sound | What it is |
| --- | --- |
| Theme's own | Whatever the worn theme ships, nothing for most. The default, so existing themes behave exactly as before. |
| Wood | A soft, round wooden knock. |
| Clockwork | A dry, bright escapement click. |
| Tick-Tock | Two alternating pitches, tick then tock. |
| Grandfather | A low, slow pendulum tock. |
| Quartz | A tiny electronic tick. |

Pressing the row moves to the next one and plays it at the tick level. Any choice other than
"Theme's own" overrides the theme's bank. It rides the existing **Tick level** setting and the
same two-second settle and three-second fade-in the recorded ticks get.

Test: `g++ -std=c++17 -O2 -Isrc tests/tick_synth_test.cpp src/tick_synth.cpp -o /tmp/tst && /tmp/tst [wav_dir]`
