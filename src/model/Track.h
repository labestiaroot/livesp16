// One track of one scene (plan §4.1; stock TrackData and its children, Appendix B). Native units as the stock tree
// keeps them (0–127 volumes, cents, frames, 0–1 envelope times), defaults as a new project has them (the manual's).
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"
#include "model/Unknown.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace model
{
struct Playback // PlaybackData
{
    std::int64_t start = 0, loopStart = 0, length = 0; // frames of the sample
    bool loop = false;
    bool reverse = false;
    int pitchCents = 0;
    StretchMode stretch = StretchMode::Off;
    std::string sample {}; // the pool id of the sample ("" = none)
    bool bypass = false;
    Unknown unknown {};
    friend bool operator== (const Playback&, const Playback&) = default;
};

struct AmpEnvelope // AmpEnvelopeData
{
    double attack = 0.0, hold = 1.0, release = 0.0; // 0–1 (hold/release 1 = INFINITY)
    int volume = 127; // VELOCITY (ENV-011: 127)
    bool sync = false;
    bool velocitySensitive = true;
    bool retrigger = false;
    EnvelopeCurve attackCurve = EnvelopeCurve::Linear, releaseCurve = EnvelopeCurve::Linear;
    bool bypass = false;
    Unknown unknown {};
    friend bool operator== (const AmpEnvelope&, const AmpEnvelope&) = default;
};

struct SequencerSettings // SequencerData
{
    int retriggerCount = 1;          // a single trigger (M p.40)
    int retriggerSpeed = 2;          // 1/4 step (M p.40): 1/8, 1/6, 1/4, 1/3, 1/2, 1 step
    int offset = 0;
    int stepShiftArea = 1;           // BAR, ALL*
    int transpose = 0; // −24…+24 (MIDI tracks: semitones added to NOTE, A p.50)
    Unknown unknown {};
    friend bool operator== (const SequencerSettings&, const SequencerSettings&) = default;
};

struct SliceSettings // SliceData
{
    std::vector<std::int64_t> grids {}; // user-moved slice points (frames)
    int gridCount = 16;
    int windowOffset = 0;
    std::vector<std::int64_t> colours {}; // per-slice colour overrides (0-15, < 0 = auto)
    Unknown unknown {};
    friend bool operator== (const SliceSettings&, const SliceSettings&) = default;
};

struct PadScale // ScaleSetting (sample tracks)
{
    int type = 0, keyShift = 0, windowOffset = 0;
    Unknown unknown {};
    friend bool operator== (const PadScale&, const PadScale&) = default;
};

struct MidiScale // ScaleSettingMidi (MIDI / AS-1 tracks)
{
    int type = 0, position = 0, rootNote = 60;
    Unknown unknown {};
    friend bool operator== (const MidiScale&, const MidiScale&) = default;
};

// The settings of one effect type, kept while the slot holds another (FX-007: switching back restores them).
struct EffectSettings
{
    EffectType type = EffectType::Off;
    int type1 = 0, type2 = 0;                    // the effect's own enums
    std::array<double, base::kKnobs> params {}; // step fractions 0–1, knob order
    bool sync = false;
    bool lookAhead = false; // Send/Master compressor only
    Unknown unknown {};
    friend bool operator== (const EffectSettings&, const EffectSettings&) = default;
};

struct EffectSlot // InsertFx0/1, SendFx, MasterFx
{
    EffectType type = EffectType::Off;
    int type1 = 0, type2 = 0;
    std::array<double, base::kKnobs> params {};
    bool sync = false;
    bool lookAhead = false;
    bool bypass = false;
    std::vector<EffectSettings> memory {}; // the other types this slot has held
    Unknown unknown {};
    friend bool operator== (const EffectSlot&, const EffectSlot&) = default;
};

struct Send // SendData
{
    int channel = 0;
    int amount = 0; // 0–127
    Unknown unknown {};
    friend bool operator== (const Send&, const Send&) = default;
};

struct Lfo // LfoData
{
    double speed = 21.0; // the stock default
    int depth = 63, phaseOffset = 0; // depth: the stock default
    std::string destination {}; // a parameter key ("" = none); the importer maps stock destination ids
    LfoShape shape = LfoShape::Sine;
    LfoTriggerMode triggerMode = LfoTriggerMode::Retrigger; // the stock default (TRIGGER)
    LfoTriggerOn triggerOn = LfoTriggerOn::Pad;
    bool sync = false;
    int randomSeedCount = 0;
    bool bypass = false;
    Unknown unknown {};
    friend bool operator== (const Lfo&, const Lfo&) = default;
};

struct MidiCc
{
    int cc = 0, value = 0;
    bool active = false;
    Unknown unknown {};
    friend bool operator== (const MidiCc&, const MidiCc&) = default;
};

struct MidiTrack // MidiTrackData (plan §9.5)
{
    // NOTE 0–119 (C0–B9), then NOTE2–4 as semitones from it (−127…+127, 0 = OFF).
    std::array<int, base::kMidiNotesPerStep> notes {60, 0, 0, 0};
    int velocity = 100;  // 0 = OFF (pad/step velocity), 1–127
    double length = 1.0; // steps, 0.25–64
    bool noteBypass = false;
    int pitchBend = 0; // −8192…+8191
    bool pitchBendActive = false;
    int aftertouch = 0;
    bool aftertouchActive = false;
    std::array<MidiCc, 4> cc1 {{{7, 0, false, {}}, {1, 0, false, {}}, {2, 0, false, {}}, {10, 0, false, {}}}}; // P3–6
    bool cc1Bypass = false;
    std::array<MidiCc, base::kKnobs> cc2 {
        {{71, 0, false, {}}, {72, 0, false, {}}, {73, 0, false, {}}, {74, 0, false, {}}, {75, 0, false, {}},
         {76, 0, false, {}}}};
    bool cc2Bypass = false;
    int bankMsb = 0, bankLsb = 0, program = 0; // 0–127, always sent (no OFF, as the firmware)
    Unknown unknown {};
    friend bool operator== (const MidiTrack&, const MidiTrack&) = default;
};

struct PluginInstrument // PLUGIN tracks (plan §10.2)
{
    std::string id {};    // the CLAP plugin id ("" = none)
    std::string name {};  // shown while the plugin is missing
    std::string state {}; // file of the saved state in the bundle's plugins/ ("" = default state)
    Unknown unknown {};
    friend bool operator== (const PluginInstrument&, const PluginInstrument&) = default;
};

// One recorded parameter automation lane (freesp16 motion lanes): values at positions in steps.
struct MotionPoint
{
    double position = 0.0; // steps from the pattern start
    double value = 0.0;    // the parameter's native unit
    Unknown unknown {};
    friend bool operator== (const MotionPoint&, const MotionPoint&) = default;
};

struct MotionLane
{
    std::string param {}; // parameter key
    int pattern = 0;      // the pattern the lane belongs to
    std::vector<MotionPoint> points {};
    Unknown unknown {};
    friend bool operator== (const MotionLane&, const MotionLane&) = default;
};

struct Track
{
    TrackType type = TrackType::Sample;
    TriggerMode triggerMode = TriggerMode::OneShot;
    int chokeGroup = 0; // 0 = none, 1–8
    int volume = 100;   // 0–127
    int pan = 0;        // −64…+64
    bool mute = false, solo = false;
    MuteMode muteMode = MuteMode::Sound;
    int colour = 0;
    std::string category {}; // stock "instrument": the sample category
    std::string name {};
    int inputSource = 0; // THRU input code (LINE IN, L, R, MONO, USB pairs and channels)
    bool thruBypass = false;
    bool motionRec = false;
    OutputAssign output = OutputAssign::Master; // TrackRoutingData.assignableOutCh
    Playback playback {};
    AmpEnvelope ampEnv {};
    SequencerSettings seq {};
    SliceSettings slices {};
    PadScale padScale {};
    MidiScale midiScale {};
    std::array<EffectSlot, base::kInsertsPerTrack> insertFx {};
    Send send {};
    Lfo lfo {};
    MidiTrack midi {};
    PluginInstrument plugin {};
    std::vector<MotionLane> motion {};
    Unknown unknown {};
    friend bool operator== (const Track&, const Track&) = default;
};
} // namespace model
