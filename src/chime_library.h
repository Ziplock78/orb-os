#pragma once

#include <stddef.h>

// Every chime on the device, wherever it came from.
//
// The hour is the DEVICE's, not the theme's. Zion's: somebody wearing Steam Punk should be
// able to hear Modern's chime on the hour if that is the one they like, without changing what
// their clock looks like. A sound you hear once an hour and a dial you look at all day are not
// the same choice, and tying them together makes you trade one for the other.
//
// So this is a library rather than a property of the worn theme: the chimes baked into the
// firmware, plus one from every theme on the SD card that ships a chime.pcm. Settings already
// drives its picker entirely through host_chime_count/name/index/set/preview, so it needed no
// changes at all to gain them.
//
// THE SELECTION IS AN IDENTITY, NOT AN INDEX. Installing or deleting a theme changes what is
// in the list and where everything sits in it, so a stored index would quietly start meaning a
// different chime. What is persisted is which chime it is; the index is worked out from that.

namespace chime_library {

// Build the list from what is installed, then load whatever was selected. Call once at boot,
// after theme_select::init() and the SD card are up.
void begin();

// Called when the set of installed themes changes, so a chime that arrived with a theme shows
// up without a reboot and one that left stops being offered.
void rescan();

int         count();
const char *name(int idx);      // bounds-checked; "" past the end
int         selected();         // index into the current list
void        select(int idx);    // persists the identity, loads the audio
void        preview(int idx);   // play one now, ignoring mute, for the picker

// The hour. Plays whatever is selected, from flash or from the card.
void playSelected();

// The quarter hours. A recording is one fixed clip, so it can only mark the hour; a
// synthesised tune (Westminster, Whittington, St Michael's, Winchester, Cuckoo) can mark every
// quarter and count the hour. `selectedIsQuarterChime()` says which kind is selected, and
// playAt() plays quarter 0 (the hour, with `hour24` strikes) or 1/2/3 (:15 :30 :45). For a
// recording, playAt(.., 0) is playSelected() and the quarters stay silent.
bool selectedIsQuarterChime();
void playAt(int hour24, int quarter);

// The picker is narrowed to one category so forty melodies are not one long scroll. count(),
// name(), selected(), select() and preview() all speak in positions within the narrowed list.
// -1 = all, 0..4 = a chime_synth::Category, 5 = recordings and theme chimes.
void        setFilter(int cat);
int         filter();
const char *filterName();
void        nextFilter();           // All, then each category that has something in it
void        filterToSelected();     // narrow to the category of what is chosen now

// The chime_synth style number of the chosen entry, or -1 for a recording or a theme's chime.
int  selectedStyle();

// Ring a particular melody now, regardless of what is selected: the schedule picks per hour.
void playStyle(int style, int hour24, int quarter, bool strikeOnly, bool preview);

}  // namespace chime_library
