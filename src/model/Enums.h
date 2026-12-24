// Enumerations of the model (plan §4.1). Stored by number in the native format: append values, never renumber.
#pragma once

#include <cstdint>

namespace model
{
// Track types (plan §10.1). Stock: (Sample, −1), (Thru, −1), (Midi, 0), (Midi, 1) = AS-1; PLUGIN is ours (CLAP).
enum class TrackType : std::uint8_t
{
    Sample,
    Thru,
    Midi,
    As1,
    Plugin
};
// Pad hits (M p.18, p.38); Toggle is freesp16's E11 (latch on, latch off). Steps always play one shot.
enum class TriggerMode : std::uint8_t
{
    OneShot,
    Gate,
    Toggle
};
enum class MuteMode : std::uint8_t
{
    Sound,
    Steps
}; // freesp16: MUTE silences the sound or the steps
enum class StretchMode : std::uint8_t
{
    Off,
    Resample,
    MasterTempo
};
enum class EnvelopeCurve : std::uint8_t
{
    Linear,
    Curve
};
enum class EffectType : std::uint8_t
{
    Off,
    Chorus,
    Flanger,
    Phaser,
    ParametricEq2,
    MultiModeFilter,
    InsertDelay,
    SendDelay,
    Reverb,
    LoFi,
    Distortion,
    Compressor,
    Ducker,
    VintagePitch, // ours (no stock counterpart)
    Plugin,       // a hosted CLAP effect (EffectSlot::plugin; freesp16 PR #16)
    Utility,
    StudioEq,
    StudioComp,
    AutoFilter,
    Saturator,
    MasterLimiter,
    MultiDelay,
    MultiReverb,
};
enum class LfoShape : std::uint8_t
{
    Sine,
    Triangle,
    SawUp,
    SawDown,
    Square,
    Random,
    Pulse25,
    Pulse12
};
enum class LfoTriggerMode : std::uint8_t
{
    Free,
    Retrigger,
    OneShot
};
enum class LfoTriggerOn : std::uint8_t
{
    Pad,
    Step,
    Both
};
// A step's trigger (SEQ-011; stock flags 15 / 11 / 8): Param = a step that only carries locks.
enum class Trig : std::uint8_t
{
    Off,
    Full,
    Half,
    Param
};
enum class LockChange : std::uint8_t
{
    Revert = 0, // "STEP": reverts to base with 485-frame anti-click glide
    Hold = 1,   // "LATCH": holds until next lock / STOP / pattern switch
    Glide = 2,  // legacy glide value (preserved for backward compatibility)
    Ring = 3    // "RING": FX insert tail holds active until output decays <= -90 dBFS
}; // value change to the next step (SEQ-021, PR-B6C)
enum class QuantizeUnit : std::uint8_t
{
    Off,
    Step,
    Beat,
    Bar,
    Pattern
};
enum class FxMode : std::uint8_t
{
    Both,
    Send,
    Master
};
enum class AssignMode : std::uint8_t
{
    MasterPlus6,
    EightChannel
}; // M + 6CH / 8CH
enum class OutputAssign : std::uint8_t
{
    Master,
    Out12,
    Out34,
    Out56,
    Out78,
    Mono1,
    Mono2,
    Mono3,
    Mono4,
    Mono5,
    Mono6,
    Mono7,
    Mono8,
};
enum class AfsRouteMode : std::uint8_t
{
    Off,
    Pre,
    Post,
    Master
};

// What a step lock locks (plan §4.1, Appendix B). One space for every track type: the importer maps the stock slot
// numbers per track kind (sample: v1's 23 slots; MIDI/AS-1: NOTE…CC2 P6). Stored by number: append only.
enum class LockSlot : std::uint8_t
{
    Volume,
    Start,
    LoopStart,
    Length,
    Pitch,
    Pan,
    SendAmount,
    Stretch,
    Loop,
    TriggerMode,
    Mute,
    Velocity,
    Attack,
    Hold,
    Release,
    Offset,
    RetriggerCount,
    RetriggerSpeed,
    LfoSpeed,
    LfoDepth,
    LfoPhase,
    Reverse,
    Slice,
    Fx1P1,
    Fx1P2,
    Fx1P3,
    Fx1P4,
    Fx1P5,
    Fx1P6,
    Fx2P1,
    Fx2P2,
    Fx2P3,
    Fx2P4,
    Fx2P5,
    Fx2P6,
    MidiNote,
    Note2,
    Note3,
    Note4,
    MidiVelocity,
    MidiLength,
    PitchBend,
    Aftertouch,
    Cc1P3,
    Cc1P4,
    Cc1P5,
    Cc1P6,
    Cc2P1,
    Cc2P2,
    Cc2P3,
    Cc2P4,
    Cc2P5,
    Cc2P6,
    Count_
};
inline constexpr int kLockSlotCount = static_cast<int>(LockSlot::Count_);

// Pad, track and scene colours index a palette of this many (RED … ROSE; the UI shows #01 … #16).
inline constexpr int kPaletteColours = 16; // lint-ok: the palette's size, not the track count

// Active pattern selection scope (PR-TWL-01). Stored by number in the native format: append values, never renumber.
// Scene = 1 acts as Rack/Scene scope in v5.
enum class PatternScope : std::uint8_t
{
    Global,
    Scene,
    Track
};

// Concurrent Rack launch mode (ADR-TWL-05). Stored by number: append only.
enum class LaunchMode : std::uint8_t
{
    Layered = 0,
    Exclusive = 1
};

// Single-owner Prophet-6 AFS target tier (ADR-TWL-05, CTRL-MR-08). Stored by number: append only.
enum class AfsTargetKind : std::uint8_t
{
    Master = 0,
    Rack = 1,
    Track = 2
};

// Sidechain key bus & tap point for DeviceChain slots (ADR-TWL-03; append-only numbering).
// For BusKind::Send, SidechainSource::index = 0 addresses Send A and index = 1 addresses Send B.
enum class BusKind : std::uint8_t
{
    None = 0,
    Track = 1,
    Rack = 2,
    Send = 3,
    Master = 4
};
enum class SidechainTap : std::uint8_t
{
    PostFader = 0,
    PreFader = 1,
    PostInsert = 2
};

// Per-track clock division for polymeter/polyrhythm loops (PR-B6A; append-only numbering).
enum class TrackRate : std::uint8_t
{
    Div32 = 0,
    Div16T = 1,
    Div16 = 2,
    Div8T = 3,
    Div8 = 4,
    Div4 = 5
};

// Pattern-wide phase reset period for independent track loops (PR-B6A; append-only numbering).
enum class PhaseReset : std::uint8_t
{
    Free = 0,
    Pattern = 1,
    Bar1 = 2,
    Bars2 = 3,
    Bars4 = 4,
    Bars8 = 5,
    Bars16 = 6 // lint-ok: enum discriminator
};

// Trig condition evaluated against the track's loop pass index (PR-B6A; append-only numbering).
enum class StepCondition : std::uint8_t
{
    Always = 0,
    First = 1,
    NotFirst = 2,
    R1of2 = 3,
    R2of2 = 4,
    R1of3 = 5,
    R2of3 = 6, // lint-ok: enum discriminator
    R3of3 = 7,
    R1of4 = 8,
    R2of4 = 9,
    R3of4 = 10,
    R4of4 = 11,
    R1of5 = 12,
    R2of5 = 13,
    R3of5 = 14,
    R4of5 = 15,
    R5of5 = 16, // lint-ok: enum discriminator
    R1of6 = 17,
    R2of6 = 18,
    R3of6 = 19,
    R4of6 = 20,
    R5of6 = 21,
    R6of6 = 22,
    R1of7 = 23,
    R2of7 = 24,
    R3of7 = 25,
    R4of7 = 26,
    R5of7 = 27,
    R6of7 = 28,
    R7of7 = 29,
    R1of8 = 30,
    R2of8 = 31,
    R3of8 = 32,
    R4of8 = 33,
    R5of8 = 34,
    R6of8 = 35,
    R7of8 = 36,
    R8of8 = 37
};
inline constexpr int kStepConditionCount = 38;
} // namespace model
