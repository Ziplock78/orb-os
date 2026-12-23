# Chime packs

A chime pack is a text file of melodies. Copy it to `/chimes` on the Orb's SD card and its melodies appear in Sound > Chime settings (Import /chimes rescans without a restart; a restart also does). Delete the file to remove them. `.chimes` holds many melodies, `.chime` holds one.

Ready-made packs are in `chimepacks/`, generated from the sourced transcriptions in `tools/melodies/` by `tools/gen_melodies.py`. Westminster, Whittington, St Michael's, Winchester and the cuckoo are built in.

## Format

Lines starting with `#` are comments. `pack: Name` names the file. Each melody starts with `[id]`, then:

    name: Display name
    category: Traditional | Church bells | Musical | Christmas | anything you like

A tune (`kind: tune`) is `tempo:` (ms per tick), `strike:` (MIDI note of the hour strike) and four lines of notes, one each for the :15, :30, :45 and hour chimes. A note is `MIDI:ticks`, chords join with `+`: `64:2 60+67:4 0:2` (0 is a rest).

A bell set (`kind: bells`) has `bells:` (MIDI note of each bell, lowest first, up to 11), `unit:` (seconds per beat), `strike:`, and `q1:` to `q4:` for :15, :30, :45 and the hour. Each lists bell numbers with `|` between phrases: `q2: 2 4 3 1 | 2 3 4 2`.

A file with no `[id]` header is one melody named after the file.

Over the cable, Studio can send a pack with the same put-begin protocol as themes, using the slug `chimes`.
