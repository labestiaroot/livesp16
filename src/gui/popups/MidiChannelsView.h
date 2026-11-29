// The MIDI OUT channel of every track (UTILITY › CHANNEL MAPPING (MIDI OUT); model MidiSettings::output.channels): not
// a catalogue parameter, so SELECT CH reads it as a view ("midi.outChannels"). Null view: the default mapping, track n
// on channel n. A choice is the command "midi.outChannel" (a = track 0–15, b = channel 1–16).
#pragma once

#include "base/Limits.h"

#include <array>

namespace gui::popups
{
struct MidiChannelsView
{
    std::array<int, base::kTracks> out {}; // 1–16 per track
};
} // namespace gui::popups
