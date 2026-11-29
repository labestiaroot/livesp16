# MIDI NOTE / CC1 / CC2 commands

No UiCommand: every edit is a parameter value of the selected track (midi.note…, midi.cc1.p3…, midi.cc2.p1….active / .cc), written through the ParamSource.

Popup ids opened: the CC NUMBER list over the card's number parameter — `midi.cc1.p3.cc` … `midi.cc1.p6.cc`, `midi.cc2.p1.cc` … `midi.cc2.p6.cc` (title CC NUMBER, rows "CC #n <name>" 0–127 with the names of `CcCard::nameOf`, current ✓). Pitch Bend and After Touch have no number and open nothing.

The popups TRACK MENU's MIDI cards open (SELECT CH `track.midiChannel`, BANK SELECT `midi.bankSelect`, PROG CHANGE `midi.progChange`) are the popup stack's (v1 registered them in this file).
