// One track of one scene (plan §4.1; stock TrackData and its children, Appendix B). Native units as the stock tree
// keeps them (0–127 volumes, cents, frames, 0–1 envelope times), defaults as a new project has them (the manual's).
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"
#include "model/LfoLaw.h"
#include "model/Unknown.h"

#include <algorithm>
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
    std::string sample{}; // the pool id of the sample ("" = none)
    bool bypass = false;
    Unknown unknown{};
    friend bool operator==(const Playback&, const Playback&) = default;
};

struct AmpEnvelope // AmpEnvelopeData
{
    double attack = 0.0, hold = 1.0, release = 0.0; // 0–1 (hold/release 1 = INFINITY)
    int volume = 127;                               // VELOCITY (ENV-011: 127)
    bool sync = false;
    bool velocitySensitive = true;
    bool retrigger = false;
    EnvelopeCurve attackCurve = EnvelopeCurve::Linear, releaseCurve = EnvelopeCurve::Linear;
    bool bypass = false;
    double decay = 0.0;
    double sustain = 1.0;
    Unknown unknown{};
    friend bool operator==(const AmpEnvelope&, const AmpEnvelope&) = default;
};

struct SequencerSettings // SequencerData
{
    int retriggerCount = 1; // a single trigger (M p.40)
    int retriggerSpeed = 2; // 1/4 step (M p.40): 1/8, 1/6, 1/4, 1/3, 1/2, 1 step
    int offset = 0;
    int stepShiftArea = 1; // BAR, ALL*
    int transpose = 0;     // −24…+24 (MIDI tracks: semitones added to NOTE, A p.50)
    int stepProb = 100;    // 0..100 %, track step-probability modulation base
    bool stepMute = false; // track step-mute modulation base
    Unknown unknown{};
    friend bool operator==(const SequencerSettings&, const SequencerSettings&) = default;
};

struct SliceSettings // SliceData
{
    std::vector<std::int64_t> grids{}; // user-moved slice points (frames)
    int gridCount = 16;
    int windowOffset = 0;
    std::vector<std::int64_t> colours{}; // per-slice colour overrides (0-15, < 0 = auto)
    Unknown unknown{};
    friend bool operator==(const SliceSettings&, const SliceSettings&) = default;
};

struct PadScale // ScaleSetting (sample tracks)
{
    int type = 0, keyShift = 0, windowOffset = 0; // windowOffset: AREA, the degree of pad 1 (model/Scales.h)
    Unknown unknown{};
    friend bool operator==(const PadScale&, const PadScale&) = default;
};

struct MidiScale // ScaleSettingMidi (MIDI / AS-1 tracks)
{
    int type = 0, position = 0, rootNote = 60; // position: AREA, the degree of pad 1 (stock scalePosition − 60)
    Unknown unknown{};
    friend bool operator==(const MidiScale&, const MidiScale&) = default;
};

// The preset a slot's settings came from (the preset system, presets/ and domain/FxPresets; one for a built-in effect,
// one for a hosted plug-in): kept in the project so a project shows the name of what it plays on any drive, and the
// screens mark it modified ("*") while the slot's settings differ from `snapshot`.
enum class PresetOrigin : std::uint8_t
{
    None,    // no preset (the slot's settings are its own)
    Factory, // a bundled preset (the effect's table, a plug-in's preset-discovery)
    User,    // a user preset of the drive's library
    Init     // the defaults
};
struct PresetMark
{
    std::string name{}; // as listed ("" = none)
    PresetOrigin origin = PresetOrigin::None;
    // What the slot held right after the preset was loaded or saved: a built-in effect's settings in
    // domain::fxPresetPayload form, a plug-in's state content id (clap::StateStore). Compared, never applied.
    std::string snapshot{};
    Unknown unknown{};
    friend bool operator==(const PresetMark&, const PresetMark&) = default;
};

// The settings of one effect type, kept while the slot holds another (FX-007: switching back restores them).
struct EffectSettings
{
    EffectType type = EffectType::Off;
    int type1 = 0, type2 = 0;                  // the effect's own enums
    std::array<double, base::kKnobs> params{}; // step fractions 0–1, knob order
    bool sync = false;
    bool lookAhead = false; // Send/Master compressor only
    PresetMark preset{};    // the type's preset in this slot, kept with its settings
    Unknown unknown{};
    friend bool operator==(const EffectSettings&, const EffectSettings&) = default;
};

// The plug-in a PLUGIN slot hosts (plan §10.2; v1 PluginTrack's FX slot `plugin`). Kept while the slot holds another
// type (choosing PLUGIN again brings it back, as FX-007 does for the other types' settings).
struct PluginFx
{
    std::string id{};    // the CLAP plugin id ("" = none)
    std::string name{};  // shown while the plugin is missing
    std::string path{};  // where its binary was (a hint: the scanner finds the id elsewhere when it moved)
    std::string state{}; // file of the saved state in the bundle's plugins/ ("" = default state)
    // The bundled preset the state was loaded from (plugin/clap/Presets.h presetRef; "" = none, a user preset or INIT),
    // as PluginInstrument::preset: a plug-in without a state loads it when mounted.
    std::string preset{};
    PresetMark mark{}; // the preset the state came from, for the screens (any origin, user presets too)
    Unknown unknown{};
    friend bool operator==(const PluginFx&, const PluginFx&) = default;
};

// External sidechain key routing for a DeviceChain EffectSlot (ADR-TWL-03).
// For BusKind::Track, `rack` = -1 denotes the same/host rack (legacy .sixteen compat) and 0..kRacks-1 is cross-rack.
// For BusKind::Send, `index` = 0 addresses Send A and `index` = 1 addresses Send B.
struct SidechainSource
{
    BusKind kind = BusKind::None;
    std::uint8_t index = 0;
    SidechainTap tap = SidechainTap::PostFader;
    int rack = -1; // -1 = same/host rack (legacy compat); 0..kRacks-1 = explicit cross-rack index

    constexpr bool isActive() const noexcept { return kind != BusKind::None; }
    constexpr SidechainSource clamped() const noexcept
    {
        SidechainSource out = *this;
        switch (out.kind)
        {
        case BusKind::None:
            out.index = 0;
            out.rack = -1;
            break;
        case BusKind::Track:
            if (out.index >= base::kTracks)
                out.index = static_cast<std::uint8_t>(base::kTracks - 1);
            if (out.rack < -1)
                out.rack = -1;
            else if (out.rack >= base::kRacks)
                out.rack = base::kRacks - 1;
            break;
        case BusKind::Rack:
            if (out.index >= base::kRackBuses)
                out.index = static_cast<std::uint8_t>(base::kRackBuses - 1);
            out.rack = -1;
            break;
        case BusKind::Send:
            if (out.index >= base::kSendBuses)
                out.index = static_cast<std::uint8_t>(base::kSendBuses - 1);
            out.rack = -1;
            break;
        case BusKind::Master:
            out.index = 0;
            out.rack = -1;
            break;
        default:
            out.kind = BusKind::None;
            out.index = 0;
            out.rack = -1;
            break;
        }
        if (static_cast<std::uint8_t>(out.tap) > static_cast<std::uint8_t>(SidechainTap::PostInsert))
            out.tap = SidechainTap::PostFader;
        return out;
    }
    friend constexpr bool operator==(const SidechainSource&, const SidechainSource&) = default;
};

struct EffectSlot // InsertFx0/1, SendFx, MasterFx, and DeviceChain units
{
    EffectType type = EffectType::Off;
    int type1 = 0, type2 = 0;
    std::array<double, base::kKnobs> params{};
    bool sync = false;
    bool lookAhead = false;
    bool bypass = false;
    std::vector<EffectSettings> memory{}; // the other types this slot has held
    PluginFx plugin{};                    // EffectType::Plugin's plug-in
    PresetMark preset{};                  // the built-in effect's preset (a PLUGIN slot's: plugin.mark)
    SidechainSource sidechain{};          // optional external sidechain key (ADR-TWL-03)
    Unknown unknown{};
    friend bool operator==(const EffectSlot&, const EffectSlot&) = default;
};

struct Send // SendData
{
    int channel = 0;
    int amount = 0;         // Send A amount: 0–127
    int amountB = 0;        // Send B amount: 0–127
    bool preFader = false;  // Send A tap: false = Post-Fader (default), true = Pre-Fader
    bool preFaderB = false; // Send B tap: false = Post-Fader (default), true = Pre-Fader
    Unknown unknown{};
    friend bool operator==(const Send&, const Send&) = default;
};

inline constexpr int kLfoTargets = 4;

struct LfoTarget
{
    std::string destination{};     // "" = none; catalogue key, "clap.fx:<unit>:<id>", or "clap.inst:<id>"
    std::int8_t depth = 63;        // bipolar percentage [-100, +100]
    std::uint8_t fxUnit = 0;       // [0, base::kTrackChainMax - 1] (0..2)
    std::uint32_t clapParamId = 0; // CLAP parameter id (only used when destination is CLAP)
    Unknown unknown{};
    friend bool operator==(const LfoTarget&, const LfoTarget&) = default;
};

struct Lfo // LfoData
{
    double speed = 21.0;             // the stock default
    int depth = 63, phaseOffset = 0; // depth: the stock default
    // Legacy compatibility mirror of `targets[0].destination` ("" = none; importer maps stock destination ids).
    std::string destination{};
    LfoShape shape = LfoShape::Sine;
    LfoTriggerMode triggerMode = LfoTriggerMode::Retrigger; // the stock default (TRIGGER)
    LfoTriggerOn triggerOn = LfoTriggerOn::Pad;
    bool sync = false;
    int randomSeedCount = 0;
    bool bypass = false;
    lfo::SyncTable syncTable = lfo::SyncTable::Steps; // SYNC SPEED's division table
    std::array<LfoTarget, kLfoTargets> targets{};     // sole runtime SSOT for LFO modulation targets
    Unknown unknown{};
    friend bool operator==(const Lfo&, const Lfo&) = default;
};

// Single SSOT normalization helper for Lfo:
// `targets[]` is the sole runtime SSOT; `destination` is kept synchronized as a legacy compat mirror.
// When all `targets[]` destinations are empty and legacy `destination` is populated, promotes legacy
// `destination` (and clamped `depth`) into `targets[0]`; otherwise mirrors `targets[0].destination` back to
// legacy `destination`. Also clamps every target's `depth` to [-100, +100] and `fxUnit` to [0, kTrackChainMax-1].
inline void normalizeLfo(Lfo& lfo) noexcept
{
    bool allTargetsEmpty = true;
    for (auto& lt : lfo.targets)
    {
        lt.depth = static_cast<std::int8_t>(std::clamp<int>(lt.depth, -100, 100));
        if (lt.fxUnit >= static_cast<std::uint8_t>(base::kTrackChainMax))
            lt.fxUnit = static_cast<std::uint8_t>(base::kTrackChainMax - 1);
        if (! lt.destination.empty())
            allTargetsEmpty = false;
    }
    try
    {
        if (allTargetsEmpty && ! lfo.destination.empty())
        {
            lfo.targets[0].destination = lfo.destination;
            lfo.targets[0].depth = static_cast<std::int8_t>(std::clamp(lfo.depth, -100, 100));
        }
        else
        {
            lfo.destination = lfo.targets[0].destination;
        }
    }
    catch (...)
    {
        lfo.destination.clear();
    }
}

struct MidiCc
{
    int cc = 0, value = 0;
    bool active = false;
    Unknown unknown{};
    friend bool operator==(const MidiCc&, const MidiCc&) = default;
};

struct MidiTrack // MidiTrackData (plan §9.5)
{
    // NOTE 0–119 (C0–B9), then NOTE2–4 as semitones from it (−127…+127, 0 = OFF).
    std::array<int, base::kMidiNotesPerStep> notes{60, 0, 0, 0};
    int velocity = 100;  // 0 = OFF (pad/step velocity), 1–127
    double length = 1.0; // steps, 0.25–64
    bool noteBypass = false;
    int pitchBend = 0; // −8192…+8191
    bool pitchBendActive = false;
    int aftertouch = 0;
    bool aftertouchActive = false;
    std::array<MidiCc, 4> cc1{{{7, 0, false, {}}, {1, 0, false, {}}, {2, 0, false, {}}, {10, 0, false, {}}}}; // P3–6
    bool cc1Bypass = false;
    std::array<MidiCc, base::kKnobs> cc2{{{71, 0, false, {}},
                                          {72, 0, false, {}},
                                          {73, 0, false, {}},
                                          {74, 0, false, {}},
                                          {75, 0, false, {}},
                                          {76, 0, false, {}}}};
    bool cc2Bypass = false;
    int bankMsb = 0, bankLsb = 0, program = 0; // 0–127, always sent (no OFF, as the firmware)
    Unknown unknown{};
    friend bool operator==(const MidiTrack&, const MidiTrack&) = default;
};

struct PluginInstrument // PLUGIN tracks (plan §10.2)
{
    std::string id{};    // the CLAP plugin id ("" = none)
    std::string name{};  // shown while the plugin is missing
    std::string state{}; // file of the saved state in the bundle's plugins/ ("" = default state)
    bool bypass = false; // BYPASS: the instrument is not processed and stays silent (its notes are released)
    // The bundled preset the state was loaded from (plugin/clap/Presets.h presetRef: "plugin:<key>",
    // "file:<location>#<key>"; "" = none, a user preset or INIT). A plug-in without a state loads it when mounted.
    std::string preset{};
    PresetMark mark{}; // the preset the state came from, for the screens (any origin, user presets too)
    Unknown unknown{};
    friend bool operator==(const PluginInstrument&, const PluginInstrument&) = default;
};

// One recorded parameter automation lane (freesp16 motion lanes): values at positions in steps.
struct MotionPoint
{
    double position = 0.0; // steps from the pattern start
    double value = 0.0;    // the parameter's native unit
    Unknown unknown{};
    friend bool operator==(const MotionPoint&, const MotionPoint&) = default;
};

struct MotionLane
{
    std::string param{}; // parameter key
    int pattern = 0;     // the pattern the lane belongs to
    std::vector<MotionPoint> points{};
    Unknown unknown{};
    friend bool operator==(const MotionLane&, const MotionLane&) = default;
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
    std::string category{}; // stock "instrument": the sample category
    std::string name{};
    int inputSource = 0; // THRU input code (LINE IN, L, R, MONO, USB pairs and channels)
    bool thruBypass = false;
    bool motionRec = false;
    OutputAssign output = OutputAssign::Master; // TrackRoutingData.assignableOutCh
    Playback playback{};
    AmpEnvelope ampEnv{};
    SequencerSettings seq{};
    SliceSettings slices{};
    PadScale padScale{};
    MidiScale midiScale{};
    std::array<EffectSlot, base::kInsertsPerTrack> insertFx{};
    std::array<EffectSlot, base::kExtraInsertsPerTrack> extraInsertFx{};
    Send send{};
    Lfo lfo{};
    MidiTrack midi{};
    PluginInstrument plugin{};
    std::vector<MotionLane> motion{};
    Unknown unknown{};
    friend bool operator==(const Track&, const Track&) = default;

    static constexpr int chainSlotCount() noexcept { return base::kTrackChainMax; }
    EffectSlot& chainSlot(int i) noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kTrackChainMax ? base::kTrackChainMax - 1 : i);
        return idx < base::kInsertsPerTrack ? insertFx[static_cast<std::size_t>(idx)]
                                            : extraInsertFx[static_cast<std::size_t>(idx - base::kInsertsPerTrack)];
    }
    const EffectSlot& chainSlot(int i) const noexcept
    {
        const int idx = i < 0 ? 0 : (i >= base::kTrackChainMax ? base::kTrackChainMax - 1 : i);
        return idx < base::kInsertsPerTrack ? insertFx[static_cast<std::size_t>(idx)]
                                            : extraInsertFx[static_cast<std::size_t>(idx - base::kInsertsPerTrack)];
    }
};
} // namespace model
