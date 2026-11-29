// MIDI NOTE against v1's frame (tests/snapshot/v1/track_note.dl): opened from HOME on track 1 with v1's default MIDI data.
// v2's MIDI parameters are lockable (the firmware's MIDI lock table, catalogue lockSlot MidiNote…Cc2P6), so each
// column caption has the mod dot v1's frame lacked; the reference is v2's frame since the larger text styles.
#include "snapshot/Screens.h"

TEST_CASE("snapshot.track_note: MIDI NOTE is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "track.note", "track_note");
}
