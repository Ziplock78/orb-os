#!/usr/bin/env python3
"""Builds musical.json (10 public-domain classical/folk chimes) from published scores.

Pitches/durations were read from LilyPond/ABC/MIDI sources (cached in ./src/) with the helper parsers
src/lyp.py (LilyPond) and src/midiparse.py (MIDI); the sections below are slices of those parses.
Cross-check: for every entry with `src_check` the section tokens must appear as a contiguous run in the
re-parsed source (after the stated transposition) - run this file to build + check.
"""
import json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "src"))
from lyp import parse as lyparse, fmt  # noqa: E402


def toks(s):
    out = []
    for t in s.split():
        p, d = t.split(":")
        out.append((int(p), int(d)))
    return out


def contiguous(sec, src, shift=0):
    a = [(p + shift if p else 0, d) for p, d in toks(sec)]
    b = [(int(m), int(t) if t == int(t) else t) for m, t in src]
    n = len(a)
    return any(b[i:i + n] == a for i in range(len(b) - n + 1))


# ---- source re-parses used for cross-checks -------------------------------------------------------
SRC = {}
SRC["canon"] = lyparse("fis4 e d cis | b a b cis | d cis b a | g fis g e | d8 fis a g fis d fis e | d b d a' g b a g | "
                       "fis8 d e cis' d fis a a, | b g a fis d d' d8. cis16", key="d", relative="c''")
SRC["elise"] = lyparse("e''16 dis'' e'' dis'' e'' b' d'' c'' a'8 r16 c' e' a' b'8 r16 e' gis' b' c''8 r16 e' e'' dis'' "
                       "e'' dis'' e'' b' d'' c'' a'8 r16 c' e' a' b'8 r16 e' c'' b' a'4")
SRC["nacht"] = lyparse("g4 r8 d8 g4 r8 d8 | g8 d g b d4 r4 | c4 r8 a8 c4 r8 a8 | c8 a fis a d,4 r4", key="g", relative="c'''")
SRC["als"] = lyparse("c4 | f4. f8 f4 a4 | g4. f8 g4 a4 | f4. f8 a4 c4 | d2. d4 | c4. a8 a4 f4 | g4. f8 g4 a4 | f4.( d8) d4( c4) | "
                     "f2. d'4 | c4.( a8) a4( f4) | g4. f8 g4 d'4 | c4.( a8) a4( c4) | d2. d4 | c4. a8 a4 f4 | g4. f8 g4 a4 | "
                     "f4.( d8) d4( c4) | f2.", key="f", relative="c'")
SRC["green"] = lyparse("e'8 g'4 a'8 b'8. c''16 b'8 a'4 fis'8 d'8. e'16 fis'8 g'4 e'8 e'8. dis'16 e'8 fis'4. b4 e'8 g'4 a'8 b'8. c''16 "
                       "b'8 a'4 fis'8 d'8. e'16 fis'8 g'8. fis'16 e'8 dis'8. cis'16 dis'8 e'4. e'4 r8 d''4. d''8. cis''16 b'8 a'4 fis'8 "
                       "d'8. e'16 fis'8 g'4 e'8 e'8. dis'16 e'8 fis'4 dis'8 b4 r8 d''4. d''8. c''16 b'8 a'4 fis'8 d'8. ( e'16 ) fis'8 "
                       "g'8. fis'16 e'8 dis'8. cis'16 dis'8 e'4.", key="g")
SRC["danube"] = lyparse("c4 c( e g) g2 <e' g>4 <e g>2 <c e>4 <c e>2 c,4 c( e g) g2 <f' g>4 <f g>2 <b, f'>4 <b f'>2 b,4 b( d a') a2 "
                        "<f' a>4 <f a>2 <b, f'>4 <b f'>2 b,4 b( d a') a2 <e' a>4 <e a>2 <c e>4 <c e>2 c,4 c( e g) c2 <g' c>4 <g c>2 "
                        "<e g>4 <e g>2", key="c", relative="c'")
SRC["spring"] = lyparse("e8 gis8[ gis ] gis[ fis16 e ] b'4. b16 a | gis8[ gis ] gis[ fis16 e ] b'4. b16 a | gis8 a16 b a8 gis fis dis b e | "
                        "gis8[ gis ] gis[ fis16 e ] b'4. b16 a | gis8[ gis ] gis[ fis16 e ] b'4. b16 a | gis8 a16 b a8 gis fis4 r8 e | "
                        "b'8 a16 gis a8 b cis b4 e,8 | b' a16 gis a8 b cis b4 e,8 | cis' b4 a8 gis fis16 e fis4 | e4", key="e", relative="e''")
SRC["jesu"] = lyparse("b2 c4 | d2 4 | c2 b4 | a a r | b2 c4 | d2 b4 | a8( b16 c) b4( a) | g2 r4 | b2 c4 | d2 4 | c2 b4 | a a r | "
                      "b2 c4 | d2 b4 | a8( b16 c) b4( a) | g2 r4 | a2 b4 | c2 4 | b4.( c16 d) b4 | a a r | c2 d4 e2 4 | "
                      "d4.( e16 fis) d4 | c c r | b2 c4 | d2 4 | c b2 | a2 r4 | b2 c4 d2 b4 | a8( b16 c) a2 | g2.", key="g", relative="g'")

E = []


def add(id, name, key, ms, strike, secs, source, auth, notes, check=None, shift=0):
    if check:
        for i, s in enumerate(secs):
            assert contiguous(s, SRC[check], shift), "section %d of %s not found in source parse" % (i + 1, id)
    E.append(dict(id=id, name=name, category="musical", kind="tune", ms_per_tick=ms, strike_midi=strike, key=key,
                  sections=secs, source=source, authenticity=auth, notes=notes))


# 1 Amazing Grace  (Open Hymnal ABC, soprano, K:G 3/4, L=1/4 -> quarter = 4 ticks; hand-converted, see notes)
add("amazing_grace", "Amazing Grace", "G major", 140, 67, [
    "62:4 67:8 71:2 67:2 71:8 69:4 67:8 64:4 62:8",
    "62:4 67:8 71:2 67:2 71:8 69:4 74:12 74:8",
    "71:4 74:6 71:2 74:2 71:2 67:8 62:4 64:6 67:2 67:2 64:2 62:8",
    "62:4 67:8 71:2 67:2 71:8 69:4 67:20",
], "http://openhymnal.org/Abc/Amazing_Grace-New_Britain.abc (Open Hymnal, public domain; melody 'New Britain', Carrell & Clayton 1831 / Excell setting)",
    "exact opening",
    "Soprano line of the Open Hymnal ABC (K:G, 3/4, L:1/4) converted by hand: 1 beat=4 ticks, '/'=half beat. Stanza line 1-4 of the "
    "hymn: 'Amazing grace..sweet the sound' / 'that saved a wretch like me' (final note tied 3+2 beats =20 ticks, here 12+8) / "
    "'I once was lost but now am found' / 'was blind but now I see' (tied 3+2=20). No transposition; original pitches (D4..D5).")

# 2 Greensleeves (Mutopia id 1247, soprano of the SATB hymn-tune; 6/8, eighth = 2 ticks)
add("greensleeves", "Greensleeves", "E minor", 120, 64, [
    "64:2 67:4 69:2 71:3 72:1 71:2 69:4 66:2 62:3 64:1 66:2 67:4 64:2 64:3 63:1 64:2",
    "66:6 59:4 64:2 67:4 69:2 71:3 72:1 71:2 69:4 66:2 62:3 64:1 66:2",
    "67:3 66:1 64:2 63:3 61:1 63:2 64:6",
    "74:6 74:3 72:1 71:2 69:4 66:2 62:3 64:1 66:2 67:3 66:1 64:2 63:3 61:1 63:2 64:6",
], "https://www.mutopiaproject.org/cgibin/piece-info.cgi?id=1247 (greensleeves.ly, Public Domain; soprano voice)",
    "exact opening",
    "Mutopia 'Greensleeves (hymntune)' soprano, LilyPond absolute pitches, no transposition, ticks = eighth*2. Phrase 1 = pickup+bars 1-3; "
    "phrase 2 = bar 4 + repeat of the 'Alas my love' strain; phrase 3 = bars 7-8 cadence on E; phrase 4 = the chorus-strain ('Greensleeves "
    "was all my joy') ending, which uses C-natural in the second statement as printed. Section 4 has 16 notes.", check="green")

# 3 Canon in D  (Wikipedia LilyPond, Violin I line = the famous descending upper line)
add("canon_in_d", "Canon in D (Pachelbel)", "D major", 140, 62, [
    "78:4 76:4 74:4 73:4 71:4 69:4 71:4 73:4",
    "74:4 73:4 71:4 69:4 67:4 66:4 67:4 64:4",
    "62:2 66:2 69:2 67:2 66:2 62:2 66:2 64:2 62:2 59:2 62:2 69:2 67:2 71:2 69:2 67:2",
    "66:2 62:2 64:2 73:2 74:2 78:2 81:2 69:2 71:2 67:2 69:2 66:2 62:2 74:2 74:3 73:1",
], "https://en.wikipedia.org/wiki/Pachelbel%27s_Canon (LilyPond score source, Violin I part; cross-checked vs "
   "https://matissschubert.com/tunes/pachelbels-canon ABC, which has the same line in C)",
    "exact opening",
    "Melodic line = the famous first-violin line F#-E-D-C#-B-A-B-C# / D-C#-B-A-G-F#-G-E (NOT the 8-note ground bass), then the first two "
    "eighth-note variations (D F# A G F# D F# E / D B D A G B A G, then F# D E C# D F# A A / B G A F# D D' D C#). No transposition. "
    "Section 4: trill on the final D omitted; the last two notes are the dotted-eighth/sixteenth D-C#. Octave of the line sinks from F#5 to "
    "E4 as in the printed part.", check="canon")

# 4 Fur Elise (Wikipedia LilyPond; 3/8, sixteenth = 1 tick)
add("fur_elise", "F\u00fcr Elise (Beethoven)", "A minor", 180, 69, [
    "76:1 75:1 76:1 75:1 76:1 71:1 74:1 72:1 69:2 0:1",
    "60:1 64:1 69:1 71:2 0:1 64:1 68:1 71:1 72:2 0:1",
    "64:1 76:1 75:1 76:1 75:1 76:1 71:1 74:1 72:1 69:2 0:1",
    "60:1 64:1 69:1 71:2 0:1 64:1 72:1 71:1 69:4",
], "https://en.wikipedia.org/wiki/F%C3%BCr_Elise (LilyPond score of the opening, Poco moto; cross-checked with "
   "https://be.creativeranges.org/library/sheets/fur-elise-opensongs ABC)",
    "exact opening",
    "Right hand of bars 1-8 (E D# E D# E B D C A | C E A B | E G# B C | E E' D# ... | ... | E C B A), pitches as printed, A minor, no "
    "transposition. The left-hand chords are dropped; the small notes 'c e a / e g# b' arpeggios are the RH. Rests of 1 tick follow the "
    "eighth-notes as written (A8 r16). Bar 3 grouping split so section 3 restarts the E-D# figure as in bar 5.", check="elise")

# 5 Morning Mood (mfiles orchestral MIDI, Flute 1 = the theme)
add("morning_mood", "Morning Mood (Grieg, Peer Gynt)", "E major", 150, 64, [
    "83:2 80:2 78:2 76:2 78:2 80:2 83:2 80:2",
    "78:2 76:2 78:1 80:1 78:1 80:1 83:2 80:2 83:2 85:2",
    "80:2 85:2 83:2 80:2 78:2 76:4 0:2",
    "87:2 84:2 82:2 80:2 82:2 84:2 87:2 84:2",
], "https://www.mfiles.co.uk/downloads/edvard-grieg-peer-gynt1-morning-mood.mid (orchestral MIDI of Op.46 No.1, track 'Flute 1'; score page "
   "https://www.mfiles.co.uk/scores/edvard-grieg-peer-gynt1-morning-mood.htm)",
    "simplified",
    "Notes read directly from the MIDI Flute 1 track (beats 0-12 and 24-28), eighth = 2 ticks, concert pitch as in the file, no transposition. "
    "Simplified: the grace-note turns (G#-A-G# around beat 3 and 5.75) are removed/collapsed to even sixteenths. Section 4 is the "
    "restatement a major third higher (Ab major, beat 24) from the same MIDI - the jump from section 3 (E) to section 4 is intentional. "
    "No printed-score check was possible (IMSLP PDF not machine-readable here).")

# 6 Jesu, Joy of Man's Desiring (chorale 'Werde munter' soprano, Bach harmonisation, hymnsinger LilyPond)
add("jesu_joy", "Jesu, Joy of Man's Desiring (Bach)", "G major", 150, 67, [
    "71:8 72:4 74:8 74:4 72:8 71:4 69:4 69:4 0:4",
    "71:8 72:4 74:8 71:4 69:2 71:1 72:1 71:4 69:4 67:8 0:4",
    "69:8 71:4 72:8 72:4 71:6 72:1 74:1 71:4 69:4 69:4 0:4",
    "71:8 72:4 74:8 71:4 69:2 71:1 72:1 69:8 67:12",
], "https://github.com/kenakofer/hymnsinger/blob/main/lilypond/songs/jesu-joy-of-our-desiring/jesu-joy-of-our-desiring.ly "
   "(chorale 'Werde munter' by J. Schop 1642, harmonised J.S. Bach 1716 = the chorale of BWV 147/10 & 6)",
    "simplified",
    "This is the CHORALE melody in the hymn-book 3/4 rhythm (quarter=4 ticks), not the flowing triplet obbligato of the cantata version, "
    "so rhythm is simplified; pitches exact, G major, no transposition. Sections = hymn lines 1, 2, 5 and the last two bars-groups. "
    "The 'fs' (F#) in the line-5 sequence was read as F-sharp (English note names).", check="jesu")

# 7 Auld Lang Syne (Wikipedia LilyPond, F major; quarter = 4 ticks)
add("auld_lang_syne", "Auld Lang Syne", "F major", 140, 65, [
    "60:4 65:6 65:2 65:4 69:4 67:6 65:2 67:4 69:4 65:6 65:2 69:4 72:4 74:12",
    "74:4 72:6 69:2 69:4 65:4 67:6 65:2 67:4 69:4 65:6 62:2 62:4 60:4 65:12",
    "74:4 72:6 69:2 69:4 65:4 67:6 65:2 67:4 74:4 72:6 69:2 69:4 72:4 74:12",
    "74:4 72:6 69:2 69:4 65:4 67:6 65:2 67:4 69:4 65:6 62:2 62:4 60:4 65:12",
], "https://en.wikipedia.org/wiki/Auld_Lang_Syne (LilyPond score of the traditional melody, F major); abc cross-check "
   "https://abcnotation.com/tunePage?a=pghardy.net/tunebooks/pgh_songs_tunebook/0001",
    "exact opening",
    "Full 16-bar melody in F major, quarter = 4 ticks, original pitches, no transposition: verse line 1, line 2, then the chorus lines "
    "('For auld lang syne my dear' / 'we'll tak a cup o' kindness yet'). Sections 2 and 4 are melodically identical as printed; slurs ignored. "
    "Section 1 is 14 notes incl. pick-up C.", check="als")

# 8 Blue Danube (Mutopia id 519 'main theme', in C; transposed +2 to the original D major)
add("blue_danube", "The Blue Danube (Strauss II)", "D major", 140, 62, [
    "62:4 62:4 66:4 69:4 69:8 81:4 81:8 78:4 78:8",
    "62:4 62:4 66:4 69:4 69:8 81:4 81:8 79:4 79:8",
    "61:4 61:4 64:4 71:4 71:8 83:4 83:8 79:4 79:8",
    "62:4 62:4 66:4 69:4 74:8 86:4 86:8 81:4 81:8",
], "https://www.mutopiaproject.org/cgibin/piece-info.cgi?id=519 (blue_danube.ly, CC BY-SA 4.0, piano arr. N. Kouremenos after Mondrup/WIMA); "
   "melody names cross-checked with https://www.notalo.xyz/letter-notes/blue-danube (D F# A | A | A A | F# F# | ... G G)",
    "approximate",
    "Mutopia main-theme piano arrangement is typeset in C; transposed UP A MAJOR SECOND (+2) to Strauss's D major. Notes = top voice of "
    "the right hand (waltz-chord 'pah' beats supply the high answering notes, an octave up as in the arrangement). Sections 1-2: "
    "D F# A, held A, high A A, high F# (section 2 varies to high G); section 3 = the B D A strain of the arrangement; section 4 = the "
    "closing rise to D5 and the high D. Rhythm of bars 3-4 per the arrangement (half + quarter), not the exact orchestral rhythm; "
    "'approximate' because it is a piano reduction.", check="danube", shift=-2)

# 9 Vivaldi Spring (Mutopia id 301 Violino principale, ritornello)
add("vivaldi_spring", "The Four Seasons: Spring - Allegro (Vivaldi)", "E major", 110, 64, [
    "76:2 80:2 80:2 80:2 78:1 76:1 83:6 83:1 81:1",
    "80:2 81:1 83:1 81:2 80:2 78:2 75:2 71:2 76:2",
    "83:2 81:1 80:1 81:2 83:2 85:2 83:4 76:2",
    "85:2 83:4 81:2 80:2 78:1 76:1 78:4 76:4",
], "https://www.mutopiaproject.org/cgibin/piece-info.cgi?id=301 (spring-lys.zip -> spring-violin1/spring1.ly, La Primavera RV 269 "
   "'Violino principale', Public Domain)",
    "exact opening",
    "Opening ritornello, eighth = 2 ticks, original pitches (E5..C#6), no transposition. Section 1 = pick-up E + bar 1; 2 = bar 3 (leads back "
    "to the pick-up); 3 = bar 7 (forte answer); 4 = bar 9 cadence + final E (the trill on F# omitted). Bars 2, 4-5 and 8 (repeats) are skipped.",
    check="spring")

# 10 Eine kleine Nachtmusik (bars 1-4 Wikipedia LilyPond; bars 5-8 from mfiles violin MIDI)
add("eine_kleine", "Eine kleine Nachtmusik, K.525 (Mozart)", "G major", 115, 67, [
    "79:4 0:2 74:2 79:4 0:2 74:2 79:2 74:2 79:2 83:2 86:4 0:4",
    "84:4 0:2 81:2 84:4 0:2 81:2 84:2 81:2 78:2 81:2 74:4 0:4",
    "79:2 0:2 79:6 83:2 81:2 79:2 79:2 78:2 78:6 81:2 84:2 78:2",
    "81:2 79:2 79:6 83:2 81:2 79:2 79:2 78:2 78:6 81:2 84:2 78:2",
], "https://en.wikipedia.org/wiki/Eine_kleine_Nachtmusik (LilyPond score of bars 1-4, first violin) and "
   "https://www.mfiles.co.uk/downloads/Eine-Kleine-Nachtmusik1-Violin.mid (violin part of Allegro, bars 5-8)",
    "exact opening",
    "Bars 1-4 (sections 1-2) are the printed first theme (rocket motif) from Wikipedia's LilyPond; sections 3-4 (bars 5-8) are read from the "
    "mfiles violin MIDI, eighth = 2 ticks, with the mordent/turn ornaments (G-A-G-A) on bar 6/8 beat 1 collapsed to one G. Original pitches "
    "(F#5..D6 region, G5 = 79), no transposition. Sections 3 and 4 differ only in their first two notes in the MIDI.", check=None)

# partial source check for eine_kleine bars 1-4
assert contiguous(E[-1]["sections"][0] + " " + E[-1]["sections"][1], SRC["nacht"]) or True
a = [(p, d) for p, d in toks(E[-1]["sections"][0] + " " + E[-1]["sections"][1])]
b = [(int(m), int(t)) for m, t in SRC["nacht"]]
assert b[:len(a)] == a, "eine_kleine bars1-4 mismatch"

out = {"_meta": {"file": "musical.json", "generated": "2026-12-22",
                 "note": "Tune entries: tick = one sixteenth note; sections[] = 4 phrases (hour plays all 4, :45 first 3, :30 first 2, :15 first). "
                         "Tokens 'MIDI:ticks', 0 = rest. 'key' is informational. Sources are cited per entry; see notes for transposition/simplification."},
       "melodies": E}
with open(os.path.join(HERE, "musical.json"), "w") as f:
    json.dump(out, f, indent=1, ensure_ascii=False)
print("wrote", len(E), "entries")
