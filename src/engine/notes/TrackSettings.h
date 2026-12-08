// Track, pad and scale settings the note router reads (spec 02-features/tracks.md TRK-001…020, pads-and-scales.md
// PAD-001…020; ported from v1 engine/trigger/TrackParams): one TrackSettings per [scene][track] (a scene switch is an
// index change, never a copy) and the pad routing state of the whole surface. Parameter changes reach them through
// trackFieldOf(ParamId) + applyTrackParam; the pad state comes from the surface (NoteRouter::setPadMode …), it is
// session state, not a parameter. Real-time safe, no allocation.
//
// Units (the catalogue's parameter units):
//   track.type         0 SAMPLE, 1 THRU, 2 MIDI, 3 AS-1, 4 PLUGIN (model::TrackType)
//   track.triggerMode  0 ONE SHOT, 1 GATE, 2 TOGGLE (model::TriggerMode)
//   track.choke        0 = none ("--"), 1–8
//   track.input        THRU SOURCE, a model/InputCodes.h code 0–51
//   scale.type 0–21, scale.key −12…+12, scale.window −2…+2       SET SCALE (sample tracks)
//   midi.scale.type 0–21, midi.scale.root 0–119, midi.scale.area −2…+2, midi.note (NOTE 1) 0–119
//                      SET SCALE (MIDI) of the note tracks (MIDI, AS-1, plugin): a SCALE pad moves NOTE 1 to its
//                      degree from the root and the harmony notes keep their intervals (PAD-020)
//   seq.transpose      −24…+24 semitones added to the track's sequencer notes
#pragma once

#include "model/Enums.h"
#include "model/Scales.h"
#include "params/Params.h"

#include <array>
#include <cstdint>

namespace engine::notes
{
using model::TrackType;
using model::TriggerMode;

enum class PadMode : std::uint8_t { Play, Track, Mute, Slice, Scale }; // PAD-001 (PLAY = no mode key lit)

inline constexpr int kChokeGroups = 8;
inline constexpr std::array<std::int8_t, model::scales::kPads> kChromaticPads =
    model::scales::padTable(model::scales::kScaleMasks[0], 0, 0);

// Tracks whose notes are MIDI-style notes (no sample voice): SCALE pads use SET SCALE (MIDI), SLICE pads are silent.
constexpr bool isNoteTrack(TrackType t) noexcept
{
    return t == TrackType::Midi || t == TrackType::As1 || t == TrackType::Plugin;
}

struct TrackSettings // per [scene][track]
{
    TrackType type = TrackType::Sample;
    TriggerMode triggerMode = TriggerMode::OneShot;
    std::uint8_t chokeGroup = 0; // 0 none, 1–8
    std::uint8_t input = 0;      // THRU SOURCE code, 0 = LINE IN
    std::uint8_t scaleType = 0;
    std::int8_t keyShift = 0, window = 0;
    std::array<std::int8_t, model::scales::kPads> padSemitones = kChromaticPads; // derived from the three above
    std::uint8_t midiScaleType = 0, midiRoot = 60;
    std::int8_t midiWindow = 0, midiNote1 = 60;
    std::array<std::int8_t, model::scales::kPads> midiPadSemitones = kChromaticPads; // degrees from the root
    std::int8_t transpose = 0;
};

// The semitones SCALE pad `pad` adds to the track's pitch (sample tracks: SET SCALE) or to its notes (note tracks:
// NOTE 1 becomes the pad's note of SET SCALE (MIDI)).
inline int scalePadSemitones(const TrackSettings& s, int pad) noexcept
{
    const auto p = static_cast<std::size_t>(pad & (model::scales::kPads - 1));
    if (! isNoteTrack(s.type))
        return s.padSemitones[p];
    return model::scales::clampInt(s.midiRoot + s.midiPadSemitones[p], 0, 127) - s.midiNote1;
}

struct PadState // the surface (one for all scenes)
{
    PadMode mode = PadMode::Play;
    std::uint8_t selected = 0; // track 0–15
    bool shift = false;
};

enum class TrackField : std::uint8_t
{
    Type, TriggerMode, ChokeGroup, Input, ScaleType, KeyShift, ScaleArea, MidiScaleType, MidiScaleRoot,
    MidiScaleArea, MidiNote1, Transpose, Count
};

// The field a catalogue parameter writes; Count = not a router parameter.
TrackField trackFieldOf(params::ParamId) noexcept;

// Lock slot of TRIGGER MODE (TRK-013) and PITCH (plug-in step transpose).
inline constexpr int kLockSlotTriggerMode = static_cast<int>(model::LockSlot::TriggerMode);
inline constexpr int kLockSlotPitch = static_cast<int>(model::LockSlot::Pitch);

// One parameter value into the block; recomputes the pad tables on a scale change. False when nothing changed.
bool applyTrackParam(TrackSettings&, TrackField, float value) noexcept;
} // namespace engine::notes
