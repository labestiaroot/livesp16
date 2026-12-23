// The typed messages from the message thread to the engine (plan §4.4, §5.1 step 1): one tagged union through one
// SPSC queue (engine/bridge/EngineBridge), drained at the block start in post order. They replace v1's string-keyed
// onParam scans: a parameter is its ParamId and its Scope, dispatched by one switch (ParamApply).
//
//   ParamMsg     a catalogue parameter (params/catalogue.def) of a scope: value in parameter units
//   LfoDestMsg   a track LFO's destination (the model stores a key; the domain resolves it to a ParamId)
//   TransportCmd PLAY / STOP / PAUSE / tempo / locate
//   SwitchMsg    scene / pattern requests and the switcher's settings
//   FxMsg        an FX slot edit of a scene (type, bypass, knob, option)
//   ControlMsg   the rest of the engine's live settings (pad mode, metronome, sampling, ribbon, …)
//   InstallMsg   an object swap: the engine takes the pointer at the block start and retires the old one (≥ 2 blocks
//                grace) through the bridge's retire queue, or releases a sample reference
//
// Trivially copyable, ≤ 48 bytes; no allocation anywhere.
#pragma once

#include "base/Limits.h"
#include "base/Types.h"
#include "engine/BlockContext.h"
#include "model/Enums.h"
#include "params/Params.h"

#include <array>
#include <cstdint>
#include <type_traits>
#include <variant>

namespace engine::bridge
{
struct ParamMsg
{
    params::ParamId id{};
    base::Scope scope{};
    float value = 0.0f;
};

inline constexpr std::uint8_t kLfoDestExplicitSlot = 1u << 0;

struct LfoDestMsg
{
    base::Scope scope{};
    std::int32_t dest = -1;        // params::ParamId when kind==0, -1 = none
    std::uint32_t clapParamId = 0; // CLAP parameter id when kind==1|2
    std::uint8_t slotIndex = 0;    // 0..3
    std::int8_t depth = 63;        // bipolar -100..+100
    std::uint8_t kind = 0;         // 0=Catalogue, 1=ClapFx, 2=ClapTrack
    std::uint8_t fxUnit = 0;       // 0..2
    std::uint8_t flags = 0;        // bit 0: kLfoDestExplicitSlot
};
static_assert(sizeof(LfoDestMsg) <= 24);

enum class SwitchOp : std::uint8_t
{
    Request, // scene, pattern; flag = apply the scene BPM (SCN-004 ASK answered "yes")
    RequestAtPassEnd,
    RequestForScope, // scope, scene, track, pattern (3-scope quantized switch)
    CancelScope,     // scope, scene, track
    Cancel,
    Queue,           // value = a scene.queue value
    Switchable,      // flag
    Unit,            // value = model::QuantizeUnit
    Continue,        // flag
    FollowSceneBpm,  // flag
    SongMode,        // flag (project.playArrangement)
    ArrangerStart,   // value = the arrangement row the song starts from (SHIFT + push, UI-305 / ARR-004)
    ArrangementLoop, // flag (arrangement.loop: false = stop, true = loop at song end, ARR-005)
};

struct SwitchMsg
{
    SwitchOp op{};
    std::uint8_t scene = 0, pattern = 0;
    bool flag = false;
    float value = 0.0f;
    std::uint8_t track = 0;
    model::PatternScope scope = model::PatternScope::Global;
};

enum class RackOp : std::uint8_t
{
    Params,
    TrackAssign
};

struct RackMsg
{
    RackOp op{};
    std::uint8_t scene = 0, rack = 0; // rack = track index when op == TrackAssign
    std::int8_t rackBus = -1;         // -1 = direct mainBus, 0..kRackBuses-1
    std::uint8_t volume = 100, send = 0, sendB = 0, outAssign = 0;
    std::int8_t pan = 0;
    bool mute = false, solo = false;
    bool sendAPreFader = false, sendBPreFader = false;
};

enum class FxOp : std::uint8_t
{
    Type,
    Bypass,
    Knob,
    Option,
    Sidechain
};

struct FxMsg
{
    FxOp op{};
    std::uint8_t scene = 0, slot = 0;
    std::int8_t type = -1;
    std::uint8_t index = 0;                          // knob k / option index
    float value = 0.0f;                              // knob 0–1, option value, bypass ≥ 0.5
    std::uint8_t scKind = 0, scIndex = 0, scTap = 0; // model::SidechainSource for FxOp::Sidechain
    std::int8_t scRack = -1;                         // -1 = host rack, 0..kRacks-1 = cross-rack Track source
};

enum class ControlId : std::uint8_t
{
    PadMode,              // value = notes::PadMode
    SelectedTrack,        // a = track
    Shift,                // flag
    Erase,                // a = track, flag = held (SEQ-046)
    RecordArm,            // flag
    Metronome,            // flag
    MetronomeVolume,      // value
    MetronomeMonitor,     // value = transport.metronomeMonitor (0 Master+Headphones, 1 Master, 2 Headphones)
    Nudge,                // value = −1 / 0 / +1
    NudgeAmount,          // value = percent
    LfoSyncTable,         // value = model::lfo::SyncTable
    OutputTrim,           // value 0–1023 (MIX-060)
    MasterLimiter,        // flag
    Monitor,              // flag
    MainKnob,             // value 0–1023
    AfsDrive,             // value 0–1023 (the analog filter's DRIVE pot)
    AfsPing,              // measure the analog filter loop's latency
    FxQuirkProfile,       // value = mask
    FxMeteredSlot,        // value = slot (−1 none)
    FxRestartLfos,        // flag
    RibbonMode,           // value = mod::RibbonMode
    RibbonHold,           // flag
    RibbonApplyTo,        // value = mod::RibbonApplyTo
    RibbonRepeatZones,    // value = model::ribbon::RepeatZones
    RibbonRepeatPriority, // value = model::ribbon::RepeatPriority
    RibbonStrip,          // value = position, flag = contact
    RibbonItemTarget,     // a = USER set, b = place, value = the target's ParamId (−1 = none)
    RibbonItemRange,      // a = USER set, b = place, flag = TOP (else BOTTOM), value 0–1
    RibbonScratchLaw,     // flag = Direct (else Velocity)
    SamplingSource,       // value = input code
    SamplingThreshold,
    SamplingLength,  // bars
    SamplingPreRoll, // ms
    SamplingQuantize,
    SamplingLatency, // frames
    SamplingScreen,  // flag
    SamplingRec,     // flag = on, a = scene, b = track
    SamplingDrop,    // a = scene, b = track
    // MIDI (engine/midi_rt/MidiStage, plan §9; the project's MidiSettingData and the machine settings, A.1)
    MidiInEnable,            // a = midi_rt::Enable (CLOCK, START/STOP/CONTINUE, NOTE/CC, SONG POSITION), flag
    MidiOutEnable,           // a = midi_rt::Enable, flag
    MidiInChannel,           // a = track, value = 0 OFF / 1–16 (Rack 0 legacy mirror)
    MidiOutChannel,          // a = track, value = 1–16 (Rack 0 legacy mirror)
    MidiInMapMode,           // value = 0 ByTrack, 1 ByRack
    MidiOutMapMode,          // value = 0 ByTrack, 1 ByRack
    MidiInRackChannel,       // a = rack (0..15), value = 0 OFF / 1–16
    MidiOutRackChannel,      // a = rack (0..15), value = 0 OFF / 1–16
    MidiInRackTrackChannel,  // a = rack (0..15), b = track (0..15), value = 0 OFF / 1–16
    MidiOutRackTrackChannel, // a = rack (0..15), b = track (0..15), value = 0 OFF / 1–16
    MidiSyncSource,          // value = midi_rt::SyncSource (INTERNAL, PRO DJ LINK, DIN MIDI, USB MIDI, AUDIO IN)
    MidiSyncPorts,           // a = the hub slot of "DIN", b = of "USB" (the desktop's port assignment)
    MidiUnitOutPorts,        // value = mask of the ports whose OUT MODE carries the unit's output (A.2)
    MidiClockLoss,           // value = midi_rt::ClockLoss
    MidiClockWhileStopped,   // flag
    MidiCcResend,            // value = midi_rt::CcResend
    MidiOutLatency,          // value = ms (output MIDI latency compensation)
    MidiNudgeReset,          // RESET of the sync nudge offset (A p.72)
    MidiBankProgram,         // send BANK / PROGRAM of the current scene's MIDI tracks now (popup confirm, type change)
    PreviewGain,             // value = the BROWSE preview's linear gain (PREVIEW VOLUME)
    PreviewPhonesOnly,       // flag = isolate BROWSE preview to BlockBuffers::phonesAux (ADR-DSP-LIFECYCLE §5.1)
    MetronomePhonesOnly,     // flag = isolate metronome click to BlockBuffers::phonesAux (HF2)
    Xy,                      // a = fxbank::XyField, b = option index, value = field value (ADR-DSP-LIFECYCLE §6)
    // Live sampling (engine/taps/LiveSampler, SMP-020…027)
    LiveMode,         // flag = LIVE SAMPLING open (off disarms an armed track)
    LiveArm,          // a = scene, b = track
    LiveDisarm,       // Armed → Idle, Recording → stops now
    LiveLength,       // value = LiveSampler length index (kLiveBeats, kLiveManual)
    LiveLoopAfterRec, // flag
    LiveRetro,        // flag = RETRO ring-capture mode on/off
    LiveOverdub,      // flag = on/off, a = scene, b = track
    LiveNudge,        // value = frames
    LiveTakeReady,    // a = track, value = the take's liveSeq: its buffer is installed in the track's slot
    LiveUnload,       // a = track: the take left the track (no more loop triggers)
    FocusedRack,      // a = rack index 0..kRacks-1 (focuses UI/pads/MIDI without cutting other racks)
    ResetDspGovernor, // reset DSP budget governor state (project load)
    Count
};

struct ControlMsg
{
    ControlId id{};
    std::uint8_t a = 0, b = 0;
    bool flag = false;
    float value = 0.0f;
};

enum class InstallKind : std::uint8_t
{
    Scene,       // scene::SceneImage (copied into the mirror, then retired)
    Pattern,     // seq::PatternData of (scene, index = pattern)
    Motion,      // mod::MotionSet of (scene, index = pattern)
    Sample,      // voice::SampleBuffer of (scene, index = track): a retained reference the engine adopts
    SliceMap,    // voice::SliceMap (model::slice::SliceTable) of (scene, index = track)
    CaptureHub,  // base::capture::CaptureHub (refcounted; destroy = its release)
    Chain,       // seq::ChainPlan
    Arrangement, // seq::ArrangementPlan
    FxInstance,  // fx::EffectBase prepared for (physSlot = physical FX slot or tagged rack+slot, index = type), D7
    Instrument,  // sources::InstrumentSource of (scene, index = track): a PLUGIN track's instrument (plan §10.2)
    Preview,     // voice::SampleBuffer for the BROWSE preview voice (LIB-011): a retained reference, null = stop
    FxPlugin,    // fxbank::FxPlugin of (scene, index = FX slot): a PLUGIN slot's hosted effect (plan §10.2)
};

struct InstallMsg
{
    InstallKind kind{};
    std::uint8_t scene = 0, index = 0;
    std::uint16_t physSlot = 0xFFFFu;
    const void* object = nullptr;
    void (*destroy)(const void*) noexcept = nullptr; // frees `object` off the audio thread (null for samples)
};

struct RibbonTargetMsg
{
    std::uint32_t clapId = 0;
    std::uint16_t scope = 0;   // FX logical slot 0..173
    std::uint8_t set = 0;      // 0..1
    std::uint8_t place = 0;    // 0..7
    std::uint8_t kind = 0;     // 0=Catalogue, 1=ClapTrack, 2=ClapFx, 3=MidiCc
    std::uint8_t ccNo = 0;     // 0..119
    std::uint8_t channel = 0;  // 0=track default, 1..16
    std::uint8_t flags = 0;    // bit 0: modulatable, bit 1: stepped
    std::int32_t paramId = -1; // params::ParamId when kind==0 (-1 = none)
};
static_assert(sizeof(RibbonTargetMsg) == 16); // lint-ok: struct ABI size (16 bytes)
static_assert(std::is_trivially_copyable_v<RibbonTargetMsg>);

struct MuteLatchMsg
{
    std::uint16_t armedRackMask = 0;
    std::array<std::uint16_t, base::kRacks> armedTrackMask{};
};
static_assert(std::is_trivially_copyable_v<MuteLatchMsg>);

using EngineMsg = std::variant<ParamMsg, LfoDestMsg, TransportCmd, SwitchMsg, RackMsg, FxMsg, ControlMsg, InstallMsg,
                               RibbonTargetMsg, MuteLatchMsg>;
static_assert(std::is_trivially_copyable_v<EngineMsg>);
static_assert(sizeof(EngineMsg) <= 48);
} // namespace engine::bridge
