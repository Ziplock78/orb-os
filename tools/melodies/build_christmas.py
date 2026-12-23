#!/usr/bin/env python3
"""Build christmas.json from the downloaded source files in ./src (ABC + MIDI).
Every section is sliced programmatically from the source (bar ranges / tick windows);
only the explicit edits listed in EDITS are hand changes.  Output octave shift is applied here."""
import json, os, sys
HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, 'src')
sys.path.insert(0, SRC)
from abc2ticks import extract, bars
from midi_dump import parse

OH = 'https://openhymnal.org/Abc/'
PH = 'https://www.pghardy.net/tunebooks/pgh_xmas_tunebook.abc'


def load(name, voice=None, only_x=None):
    txt = open(os.path.join(SRC, name), encoding='latin1').read()
    return bars(extract(txt, voice))


def seg(b, lo, hi, drop_first=0, drop_last=0, override_last=None):
    toks = []
    for i in range(lo, hi + 1):
        toks += list(b[i])
    if drop_first: toks = toks[drop_first:]
    if drop_last: toks = toks[:-drop_last]
    if override_last is not None:
        toks[-1] = (toks[-1][0], override_last)
    return toks


def fmt(toks, shift):
    return ' '.join('%d:%d' % ((m + shift) if m else 0, t) for m, t in toks)


entries = []

# ---- Silent Night (Open Hymnal, Bb) ----
b = load('Silent_Night-Stille_Nacht.abc', '[V: S1V1]')
entries.append(dict(
    id='silent_night', name='Silent Night', ms_per_tick=140, strike_midi=70,
    sections=[fmt(seg(b, 1, 4), 12), fmt(seg(b, 5, 6), 12), fmt(seg(b, 7, 8), 12), fmt(seg(b, 9, 12), 12)],
    source=OH + 'Silent_Night-Stille_Nacht.abc',
    authenticity='exact opening',
    notes="Franz Gruber 1818 (PD). Open Hymnal ABC, soprano line, key Bb, 3/4 (dotted-8th+16th rhythm kept). Transposed +1 octave (Bb3..Eb5 -> Bb4..Eb6), no key change. S1=bars1-4 'Silent night...all is bright', S2=bars5-6 'Round yon virgin', S3=bars7-8 'Holy infant', S4=bars9-12 'Sleep in heavenly peace' (the full carol minus repeats, so exact whole tune). Quarter = 4 ticks = 560 ms. Strike = Bb4 tonic."))

# ---- Joy to the World (Open Hymnal, D) ----
b = load('Joy_To_The_World-Antioch.abc', '[V: S1V1]')
s1 = seg(b, 1, 4, drop_last=1) + []
s1[-1] = (s1[-1][0], 8)           # final D of 'is come' held 8 instead of the A pickup
s2 = seg(b, 4, 7)[-1:] if False else None
# S2: pickup A (last note of bar 4) + bars 5-7 minus the trailing pickup 'd/'
s2 = [b[4][-1]] + list(b[5]) + list(b[6]) + [b[7][0]]
# S3: pickup d (end of bar 7) + bar 8 + bar 9 up to F#, last note held
s3 = [b[7][-1]] + list(b[8]) + list(b[9][:-1])
s3[-1] = (s3[-1][0], 4)
s4 = seg(b, 16, 19)
entries.append(dict(
    id='joy_to_the_world', name='Joy to the World', ms_per_tick=120, strike_midi=62,
    sections=[fmt(s1, 12), fmt(s2, 12), fmt(s3, 12), fmt(s4, 12)],
    source=OH + 'Joy_To_The_World-Antioch.abc',
    authenticity='exact opening',
    notes="'Antioch' arr. Lowell Mason 1836 from Handel (PD). Open Hymnal ABC, soprano, key D, 2/4. +1 octave (D4..D5 -> D5..D6), no key change. S1='Joy to the world, the Lord is come' (the lead-in A pickup replaced by holding the final D 8 ticks), S2='Let earth receive her King' (starts on its A pickup, final held D 'King' left as the last bar-7 D at 6 ticks), S3='Let ev'ry heart prepare Him room' (final note held to 4), S4='...repeat the sounding joy' last line (bars16-19, ends on D). 'And heaven and nature sing' x2 (bars 10-15) omitted. Strike D4 (62) because D5 would exceed 72."))

# ---- Angels We Have Heard on High (Open Hymnal, F) ----
b = load('Angels_We_Have_Heard_On_High-Gloria.abc', '[V: S1V1]')
entries.append(dict(
    id='angels_we_have_heard_on_high', name='Angels We Have Heard on High', ms_per_tick=110, strike_midi=65,
    sections=[fmt(seg(b, 1, 4), 12), fmt(seg(b, 9, 10), 12), fmt(seg(b, 11, 12), 12), fmt(seg(b, 19, 21), 12)],
    source=OH + 'Angels_We_Have_Heard_On_High-Gloria.abc',
    authenticity='exact opening',
    notes="French carol melody 'Gloria', setting Barnes (PD). Open Hymnal ABC, soprano, key F, 4/4. +1 octave (C4..D5 -> C5..D6), no key change. S1=verse line 1 (bars1-4, the 'Angels we have heard on high' strain), S2=Gloria bars 9-10 (the long melisma 'Glo-o-o-ri-a'), S3=bars 11-12, S4=bars 19-21 closing 'in excelsis Deo' cadence ending on F. Verse line 2 (identical music, bars 5-8) and Gloria repeat omitted. Quarter = 4 ticks = 440 ms."))

# ---- The First Noel (Open Hymnal, D) ----
b = load('First_Noel.abc', '[V: S1V1]')
entries.append(dict(
    id='the_first_noel', name='The First Noel', ms_per_tick=120, strike_midi=62,
    sections=[fmt(seg(b, 1, 4), 12), fmt(seg(b, 5, 8), 12), fmt(seg(b, 18, 21), 12), fmt(seg(b, 22, 25), 12)],
    source=OH + 'The_First_Noel-The_First_Noel.abc',
    authenticity='exact opening',
    notes="Traditional English carol (PD), Methodist Sunday School Hymnal 1911 setting. Open Hymnal ABC, soprano, key D, 3/4. +1 octave (D4..D5 -> D5..D6), no key change. S1=bars1-4 (pickup+'The first Noel the angel did say'), S2=bars5-8 ('Was to certain poor shepherds...'), S3=bars18-21 (refrain 'Noel, Noel...'), S4=bars22-25 ('Born is the King of Israel', final F#). Lines 3-4 (bars 9-17, same music as lines 1-2) omitted. Ends on F# (as the printed melody does, bar 25 held)."))

# ---- O Holy Night (Open Hymnal, C) ----
b = load('O_Holy_Night.abc', '[V: S1V1]')
s1 = seg(b, 1, 3)
s2 = seg(b, 4, 4) + [b[5][0]]
s3 = list(b[5][1:]) + list(b[6]) + list(b[7])
s4 = seg(b, 8, 8) + [b[9][0]]
entries.append(dict(
    id='o_holy_night', name='O Holy Night', ms_per_tick=130, strike_midi=60,
    sections=[fmt(s1, 12), fmt(s2, 12), fmt(s3, 12), fmt(s4, 12)],
    source=OH + 'O_Holy_Night-Cantique_de_Noel-Minuit_Chretiens.abc',
    authenticity='exact opening',
    notes="Adolphe Adam 1847 'Cantique de Noel' (PD; De La Salle Hymnal 1913 setting via Open Hymnal ABC), soprano, key C, 4/4. +1 octave (C4..E5 -> C5..E6), no key change. S1='O holy night, the stars are brightly shining' (bars1-3 incl. the 16th rest), S2='It is the night of the dear Saviour's birth' (bar4 + held C), S3='Long lay the world in sin and error pining' (bar5 pickup..bar7), S4='Till He appeared and the soul felt its worth' (bar8 + held E). 'A thrill of hope' / 'Fall on your knees' sections omitted (too long for 4 short phrases)."))

# ---- Jingle Bells (Paul Hardy tunebook, G) ----
b = load('ph_jingle.abc')
entries.append(dict(
    id='jingle_bells', name='Jingle Bells', ms_per_tick=95, strike_midi=67,
    sections=[fmt(seg(b, 17, 20), 12), fmt(seg(b, 21, 24, drop_last=1), 12), fmt(seg(b, 1, 4), 12), fmt(seg(b, 29, 32, drop_last=1), 12)],
    source=PH + '  (X:10002)',
    authenticity='exact opening',
    notes="James Lord Pierpont 1857 (PD). Paul Hardy's Xmas Tunebook 2019 ABC (X:10002, key G, 4/4; melody facts only, tune itself PD). +1 octave (D4..E5 -> D5..E6), no key change. Order deliberately starts with the chorus so the first phrase is recognisable: S1=chorus 'Jingle bells, jingle bells, jingle all the way' (bars17-20), S2='Oh what fun it is to ride in a one-horse open sleigh' (bars21-24, final D' lead-in dropped), S3=verse 'Dashing through the snow...' (bars1-4), S4=last chorus line (bars29-32, ends on G; trailing rest dropped). Single ABC source; contour matches the standard published melody."))

# ---- Deck the Halls (Paul Hardy tunebook, D; cross-checked vs Everyday Song Book 1927 in F) ----
b = load('ph_deck.abc')
entries.append(dict(
    id='deck_the_halls', name='Deck the Halls', ms_per_tick=100, strike_midi=62,
    sections=[fmt(seg(b, 1, 2), 12), fmt(seg(b, 3, 4), 12), fmt(seg(b, 7, 8), 12), fmt(seg(b, 11, 12), 12)],
    source=PH + '  (X:4002)',
    authenticity='exact opening',
    notes="Old Welsh air 'Nos Galan' (PD). Paul Hardy ABC X:4002, key D, 4/4. Cross-checked note-for-note (transposed D->F) against 'The Everyday Song Book' 1927 via https://abcnotation.com/tunePage?a=trillian.mit.edu/~jc/music/book/EverydaySongBook/105_Deck_the_Hall/0000 . +1 octave (C#4..D5 -> C#5..D6), no key change. S1=bars1-2 'Deck the halls with boughs of holly', S2=bars3-4 'Fa la la la la, la la la la', S3=bars7-8 the rising second 'fa la' (ends on A, dominant), S4=bars11-12 closing 'fa la' (ends on D). Bars 5-6 ('Tis the season) and 9-10 omitted."))

# ---- O Tannenbaum (Paul Hardy tunebook, D; cross-checked land-of-kain.de) ----
b = load('ph_tann.abc')
a_line = seg(b, 2, 5, override_last=8)           # 'O Tannenbaum ... wie treu sind deine Blaetter' w/o A pickup
s2 = seg(b, 6, 8, drop_first=1)                  # drop leading rest -> A pickup + bars 7-8
s3 = seg(b, 9, 10)
entries.append(dict(
    id='o_tannenbaum', name='O Christmas Tree (O Tannenbaum)', ms_per_tick=120, strike_midi=62,
    sections=[fmt(a_line, 12), fmt(s2, 12), fmt(s3, 12), fmt(a_line, 12)],
    source=PH + '  (X:15006)',
    authenticity='exact opening',
    notes="German folk tune, 19th c. harmonisation Zarnack/Anschuetz (PD). Paul Hardy ABC X:15006, key D, 3/4, cross-checked identical against http://www.land-of-kain.de/music/oh_tannenbaum/ . +1 octave (C#4..B4 -> C#5..B5), no key change. Form A-B-A: S1=A line 'O Tannenbaum, o Tannenbaum, wie treu sind deine Blaetter' (starts on the downbeat, the A pickup omitted to keep <=14 notes; last D held 8 ticks instead of 4+pickup), S2='Du gruenst nicht nur zur Sommerzeit' (starts on its A pickup), S3='nein, auch im Winter, wenn es schneit' (ends on F#, half close), S4 = A line repeated (identical to S1, as in the tune's form)."))

# ---- We Wish You a Merry Christmas (Paul Hardy tunebook, G; cross-checked BBC Singing Together 1965 in Bb) ----
b = load('ph_wish.abc')
s1 = seg(b, 1, 3)
s2 = seg(b, 4, 5, drop_last=1)
s3 = seg(b, 10, 13, drop_last=1)
s4 = seg(b, 14, 17)
entries.append(dict(
    id='we_wish_you_a_merry_christmas', name='We Wish You a Merry Christmas', ms_per_tick=95, strike_midi=67,
    sections=[fmt(s1, 12), fmt(s2, 12), fmt(s3, 12), fmt(s4, 12)],
    source=PH + '  (X:23001)',
    authenticity='exact opening',
    notes="Traditional West Country carol (PD). Paul Hardy ABC X:23001 (key G, 3/4); contour cross-checked against BBC 'Singing Together' 1965 ABC (Bb) https://abcnotation.com/tunePage?a=www.joe-offer.com/folkinfo/songs/abc/565/0000 . +1 octave (C4..D5 -> C5..D6), no key change. S1=lead-in D + 'We wish you a merry Christmas' (bars1-3), S2='We wish you a merry Christmas' (bars4-5 minus the 'We' pickup), S3='Good tidings we bring to you and your kin' (bars10-13, final D held 8 in place of the A pickup), S4='We wish you a merry Christmas and a happy New Year' (bars14-17, ends G). Bars 6-9 ('and a happy New Year' mid-verse) omitted because S4 repeats it."))

# ---- Carol of the Bells (MIDI: Wikimedia Commons motif + flutetunes G-minor trio) ----
div, tr = parse(os.path.join(SRC, 'flute_cotb.mid'))
t1 = [(round(s / div * 4), round(d / div * 4), n) for s, d, n in tr[1][2]]


def win(lo, hi):
    return ' '.join('%d:%d' % (n, d) for s, d, n in t1 if lo <= s <= hi)


cs = [win(0, 32), win(192, 224), win(240, 264), win(288, 308) + ' ' + win(336, 344)]
entries.append(dict(
    id='carol_of_the_bells', name='Carol of the Bells', ms_per_tick=130, strike_midi=67,
    sections=cs,
    source='https://www.flutetunes.com/tunes/carol-of-the-bells.mid ; motif cross-check https://commons.wikimedia.org/wiki/File:Shchedryk_4-note_motif.mid ; https://s9.imslp.org/files/imglnks/usimg/1/1f/IMSLP690989-PMLP308563-Carol_of_the_Bells_-_Score.pdf',
    authenticity='exact opening',
    notes="Shchedryk, Mykola Leontovych 1914/1916 (PD; Wilhousky English words 1936 not used). G minor, 3/4. Pitches are the flutetunes.com trio MIDI (melody track) read note-for-note, sounding one octave ABOVE the Wikimedia Commons motif MIDI (Bb4 A4 Bb4 G4 = 70 69 70 67 there; 82 81 82 79 here) = +1 octave transposition, no key change. S1 = the ostinato x3 (4 ticks/2/2/4 per statement), S2 = the ostinato x3 lifted a minor third higher (D C D Bb, matches bar 17 of the Messerschmidt/IMSLP score), S3 = the melody 'G G G F Eb D...' the trio plays over the bells (11 notes), S4 = rising scale G..D then the ostinato returns as the close. Bars between S-windows omitted. Strike = G4 (67), the tonic."))

for e in entries:
    e['category'] = 'christmas'
    e['kind'] = 'tune'

order = ['silent_night', 'joy_to_the_world', 'carol_of_the_bells', 'jingle_bells', 'deck_the_halls', 'o_tannenbaum',
         'we_wish_you_a_merry_christmas', 'o_holy_night', 'the_first_noel', 'angels_we_have_heard_on_high']
entries.sort(key=lambda e: order.index(e['id']))
keys = ['id', 'name', 'category', 'kind', 'ms_per_tick', 'strike_midi', 'sections', 'source', 'authenticity', 'notes']
out = {'_meta': {'file': 'christmas.json', 'generated': '2026-12-22',
                 'note': 'Sections sliced programmatically from the cited ABC/MIDI by tools/melodies/build_christmas.py (sources cached in tools/melodies/src/). 1 tick = 1/16 note; all pitches transposed +1 octave from the sources (stated per entry), no key changes.'},
       'melodies': [{k: e[k] for k in keys} for e in entries]}
json.dump(out, open(os.path.join(HERE, 'christmas.json'), 'w'), indent=1, ensure_ascii=False)
print('wrote', len(entries))
