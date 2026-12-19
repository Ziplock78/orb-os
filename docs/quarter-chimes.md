# Quarter-hour chimes

Settings > Sound > Chime sound now offers five synthesised chimes next to the recorded
Westminster: **Westminster Quarters**, **Whittington Quarters**, **St Michael's Quarters**,
**Winchester Quarters** and **Cuckoo**. They are generated on the device (`src/chime_synth.cpp`),
so they cost a few kilobytes of tables rather than half a megabyte of audio each.

## How the hour is counted

Every tune is five short phrases, and each quarter plays a longer slice of them, the way a
chiming clock's drum does:

| Time | Phrases | Then |
| --- | --- | --- |
| :15 | 1 | |
| :30 | 2, 3 | |
| :45 | 4, 5, 1 | |
| :00 | 2, 3, 4, 5 | one strike of the hour bell per hour, 1 to 12 |

The cuckoo has no phrases: it calls once at :15, twice at :30, three times at :45, and the hour
count on the hour.

**Settings > Sound > Quarters** turns the :15/:30/:45 chimes off, leaving only the hour. It reads
`n/a` while a recording (or a theme's chime) is selected, because a recording is one fixed clip
and can only mark the hour. Westminster Quarters is the default for any Orb that has never chosen a chime; a saved choice
always wins.

## Where the notes come from

Bell sequences are the published tables from the Antique Clocks Guy and NAWCC (bell 1 = lowest).
Westminster is the Cambridge/Big Ben quarter bells G#4 F#4 E4 B3. Whittington has at least four
versions on real clocks; this is the Herschede one. Adding a tune is a row in `TUNES[]`.

## Testing

```
g++ -std=c++17 -O2 -Isrc tests/chime_synth_test.cpp src/chime_synth.cpp -o /tmp/cst && /tmp/cst [wav_dir]
```

Checks the sequences, that each quarter is longer than the last, that nothing clips or hangs,
and optionally writes a WAV of every chime so you can listen without flashing a board.
