// The 16 track LFOs as an engine stage, and the engine's track-parameter sink of the ModMatrix (LFO-001…013,
// FX-083…085; ported from v1 engine/modulation/LfoStage). Plain members of the engine, called once per block.
//
// Block order (after the router and the FX step locks, before the sources render):
//   lfo.process(ctx, scene, router.blockEvents(), matrix)   restarts (transport start, triggers per MODE / TRIGGER
//                     ON), step locks of LfoSpeed / LfoDepth / LfoPhase, one advanceBlock per LFO, then
//                     ModMatrix::set(track, destination, Lfo, Offset, lfoOut · depth) — or clear() when the LFO is
//                     bypassed, has no destination or depth 0
//   sink.beginBlock(); matrix.applyBlock(fxBank, sink)
//
// Values (per scene and track, model::Lfo through fromModel; typed setters, no string ids on the audio thread):
// speed 0–127 (fine 0.1), depth 0–127, phase 0–127, shape (model::LfoShape), destination (a ParamId resolved from the
// model's key on the message thread; kNoDest = none), sync, mode FREE / TRIGGER / ONE SHOT, trigger on PAD / STEP /
// PAD & STEP, random start 0–127, bypass. A scene switch reconfigures the LFOs and keeps their phases running.
//
// Trigger (LFO-007): FREE runs from transport start and never restarts on triggers; TRIGGER restarts at the phase
// offset on the chosen triggers — PAD: On hits of pads, MIDI and the strip's REPEAT; STEP: sequencer On / Half steps
// and their ratchet repeats (our reading of the stock TRIGGER ON); PAD & STEP: both — ONE SHOT restarts like TRIGGER
// and holds after one cycle. Every mode restarts at the transport start (renders repeat). SYNC restarts are anchored
// at the trigger's exact PPQ.
// Locks (LFO-010): a step's LfoSpeed / LfoDepth / LfoPhase lock applies from its trigger and reverts at the track's
// next step unless its change type is Hold or Glide (SEQ-021); ratchet repeats and the sequencer's Offs re-apply
// nothing.
#pragma once

#include "engine/BlockContext.h"
#include "engine/mod/Lfo.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/StripPluginMod.h"
#include "engine/notes/NoteEvent.h"
#include "model/LfoLaw.h"
#include "model/Track.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::mix
{
class Mixer;
}
namespace engine::sources
{
class SourceBank;
}
namespace engine::fxbank
{
class FxSlotBank;
}

namespace engine::mod
{
enum class LfoTargetKind : std::uint8_t
{
    Catalogue = 0,
    ClapFx = 1,
    ClapTrack = 2
};

struct LfoTargetSlot
{
    params::ParamId dest = kNoDest;
    std::int8_t depth = 63; // bipolar -100..+100 -> depth / 100.0f in [-1.0f, +1.0f]
    LfoTargetKind kind = LfoTargetKind::Catalogue;
    std::uint8_t fxUnit = 0; // 0..base::kTrackChainMax - 1
    std::uint32_t clapParamId = 0;

    constexpr bool isActive() const noexcept { return kind == LfoTargetKind::Catalogue ? (dest < kNoDest) : true; }
    friend bool operator==(const LfoTargetSlot&, const LfoTargetSlot&) = default;
};

struct LfoParams // [scene][track]; the catalogue's defaults
{
    float speed = 21.0f; // knob 0–127
    std::uint8_t depth = 63, phase = 0, randomStart = 0;
    LfoShape shape = LfoShape::Sine;
    model::LfoTriggerMode mode = model::LfoTriggerMode::Retrigger;
    model::LfoTriggerOn triggerOn = model::LfoTriggerOn::Pad;
    bool sync = false, bypass = false;
    model::lfo::SyncTable syncTable = model::lfo::SyncTable::Steps;
    params::ParamId destination = kNoDest;
    std::array<LfoTargetSlot, model::kLfoTargets> targets{};

    // The model's values; `dest` = its destination key resolved by the caller (message thread).
    static LfoParams fromModel(const model::Lfo& l, params::ParamId dest) noexcept;
    // Resolves all 4 targets (catalogue + "clap.fx:<unit>:<id>" + "clap.inst:<id>"), with legacy fallback to
    // l.destination.
    static LfoParams fromModel(const model::Lfo& l) noexcept;
    friend bool operator==(const LfoParams&, const LfoParams&) = default;
};

class LfoStage
{
public:
    using TrackPlugModPush = void (*)(void* user, int rack, int track, const StripPlugMod& ev) noexcept;
    using FxPlugModPush = void (*)(void* user, int fxSlot, const StripPlugMod& ev) noexcept;

    void prepare(double sampleRate) noexcept;

    // ---- audio thread ----
    void setParams(int scene, int track, const LfoParams& p) noexcept; // takes effect at this block's process()
    void setSyncTable(model::lfo::SyncTable t) noexcept;               // STEPS (default) or MUSICAL divisions
    void setConcurrentRacks(bool on) noexcept { concurrentRacks_ = on; }
    bool concurrentRacks() const noexcept { return concurrentRacks_; }
    // Restarts, locks, one value per LFO → the matrix (and optional CLAP strip-mod callbacks).
    void prepareSeqModBlock(const BlockContext& ctx, std::uint16_t emitRacksMask) noexcept;
    void process(const BlockContext& ctx, int scene, std::span<const notes::NoteEvent> events, ModMatrix& matrix,
                 TrackPlugModPush pushTrack = nullptr, FxPlugModPush pushFx = nullptr, void* plugUser = nullptr,
                 const fxbank::FxSlotBank* fx = nullptr) noexcept;
    // Concurrent background-rack LFO processing (rack-explicit, no focusedRack() fallback when processing rack r).
    void processBackgroundRacks(const BlockContext& ctx, int focusedScene, std::span<const notes::NoteEvent> events,
                                fxbank::FxSlotBank& fx, ParamStateSink& sink, TrackPlugModPush pushTrack = nullptr,
                                FxPlugModPush pushFx = nullptr, void* plugUser = nullptr) noexcept;

    // ---- sequencer modulation queries (audio thread / tests) ----
    bool hasSeqMod(int rack, int track) const noexcept
    {
        return ((seqModMask_[static_cast<std::size_t>(rack & (kScenes - 1))] >> (track & (kTracks - 1))) & 1u) != 0;
    }
    void evalSeqMod(int rack, int track, float& probDeltaPct, bool& stepMuted) const noexcept;

    // ---- inspection (audio thread / tests) ----
    const Lfo& lfo(int track) const noexcept { return lfo_[ti(track)]; }
    const LfoParams& params(int scene, int track) const noexcept
    {
        return params_[static_cast<std::size_t>(scene & (kScenes - 1))][ti(track)];
    }
    params::ParamId appliedDestination(int track) const noexcept { return applied_[ti(track)]; }
    float amount(int track) const noexcept { return amount_[ti(track)]; } // 0 = not applied
    params::ParamId appliedTarget(int track, int slot) const noexcept
    {
        return (slot >= 0 && slot < model::kLfoTargets) ? appliedTarget_[ti(track)][static_cast<std::size_t>(slot)]
                                                        : kNoDest;
    }
    float targetAmount(int track, int slot) const noexcept
    {
        return (slot >= 0 && slot < model::kLfoTargets) ? targetAmount_[ti(track)][static_cast<std::size_t>(slot)]
                                                        : 0.0f;
    }
    model::lfo::SyncTable syncTable() const noexcept { return table_; }
    std::uint16_t activeLfosMask() const noexcept { return activeLfosMask_; }

private:
    static std::size_t ti(int track) noexcept { return static_cast<std::size_t>(track & (kTracks - 1)); }
    struct Locks
    {
        std::uint8_t mask = 0, hold = 0; // bit 0 speed, 1 depth, 2 phase
        float value[3]{};
    };
    struct ActiveClapSlot
    {
        LfoTargetKind kind = LfoTargetKind::Catalogue;
        std::uint8_t rack = 0;
        std::uint8_t fxUnit = 0;
        std::int16_t fxSlot = -1;
        std::uint32_t clapParamId = 0;
        float lastVal = -1.0f;
        bool active = false;
    };
    static constexpr int kGlobalSendSlots = base::kSendBuses * base::kSendChainMax;
    static constexpr int kGlobalSendKeys = kGlobalSendSlots * base::kKnobs;
    struct SendModAccum
    {
        std::array<float, kGlobalSendKeys> amount{};
        std::array<std::int8_t, kGlobalSendKeys> type{};
        std::uint32_t activeMask = 0;
    };
    static bool hasSeqModTarget(const LfoParams& p) noexcept;
    bool isTrackActive(int track, const LfoParams& p) const noexcept;
    void updateActiveBit(int scene, int track) noexcept;
    void updateActiveMask(int scene) noexcept;
    void configure(int track, const LfoParams& p) noexcept; // shape, speed, sync, depth, phase, seed, one-shot
    void configureSeqLfo(int rack, int track, const LfoParams& p) noexcept;
    void applyLocks(int track, const notes::LockSet* locks) noexcept;

    std::array<std::array<LfoParams, kTracks>, kScenes> params_{};
    std::array<Lfo, kTracks> lfo_{};
    std::array<Locks, kTracks> locks_{};
    std::array<params::ParamId, kTracks> applied_{}; // legacy mirror: slot 0 applied catalogue destination
    std::array<float, kTracks> amount_{};            // legacy mirror: slot 0 applied amount
    std::array<std::array<params::ParamId, model::kLfoTargets>, kTracks> appliedTarget_{};
    std::array<std::array<float, model::kLfoTargets>, kTracks> targetAmount_{};
    std::array<std::array<ActiveClapSlot, model::kLfoTargets>, kTracks> appliedClap_{};
    std::array<float, kTracks> speedSet_{}; // the speed knob value last converted (exp2 only on change)
    std::uint16_t dirty_ = 0xFFFF;          // bit t = reconfigure LFO t at the next process()
    std::uint16_t activeLfosMask_ = 0;      // bit t = LFO t has non-bypassed dest & non-zero depth
    std::uint16_t appliedMask_ = 0;         // bit t = ModMatrix or CLAP holds an LFO entry for t
    int scene_ = -1;
    bool concurrentRacks_ = false;
    model::lfo::SyncTable table_ = model::lfo::SyncTable::Steps;

    // Concurrent 16×16 LFO followers dedicated to sequencer targets (ParamId::SeqStepProb / ParamId::SeqStepMute).
    std::array<std::uint16_t, kScenes> seqModMask_{};
    std::array<std::uint16_t, kScenes> seqLfoDirty_{};
    std::array<std::array<Lfo, kTracks>, kScenes> seqLfo_{};
    std::array<std::array<float, kTracks>, kScenes> seqLfoVal_{};
    std::array<std::array<float, kTracks>, kScenes> seqSpeedSet_{};

    // Per-rack background LFO state for concurrent rack modulation (fixed-size, no heap).
    std::array<std::array<Lfo, kTracks>, kScenes> bgLfo_{};
    std::array<std::array<Locks, kTracks>, kScenes> bgLocks_{};
    std::array<std::array<std::array<params::ParamId, model::kLfoTargets>, kTracks>, kScenes> bgAppliedTarget_{};
    std::array<std::array<std::array<std::int8_t, model::kLfoTargets>, kTracks>, kScenes> bgAppliedFxType_{};
    std::array<std::array<std::array<ActiveClapSlot, model::kLfoTargets>, kTracks>, kScenes> bgAppliedClap_{};
    std::array<std::array<float, kTracks>, kScenes> bgSpeedSet_{};
    std::array<std::uint16_t, kScenes> bgDirty_{};
    std::array<std::uint16_t, kScenes> bgActiveMask_{};
    std::array<std::uint16_t, kScenes> bgAppliedMask_{};
    std::uint16_t bgActiveRacksMask_ = 0;
    std::uint16_t bgAppliedRacksMask_ = 0;
    std::array<std::int8_t, kGlobalSendKeys> bgSendPrevType_{};
    std::uint32_t bgSendPrevMask_ = 0;
    bool focusedSendValid_ = false;
};

// The engine's track destinations (ModMatrix::applyBlock → ParamStateSink), on top of their stored or locked base and
// clamped to the ParamSpec range (FX-084 / LFO-003); an Override replaces that base, the Offsets add:
//   playback.pitch      → the track's TrackVoice::setModCents(voice::ModSource::Lfo, …): the matrix sum in one slot,
//                         clamped against the pitch the notes play (SampleInstrument::basePitchCents)
//   env.velocity/attack/hold/release → AmpEnvelopeBank::setModulation (from its next segment or trigger)
//   track.volume/pan, send.amount → mix::Mixer::setModulation (index offset, absolute override; MIX-002 ramps)
// Any other id: not a track destination yet (modulate() returns false; MIDI / plugin destinations come with their
// sinks).
class TrackModSink final : public ParamStateSink
{
public:
    void attach(sources::SourceBank* sources, mix::Mixer* mixer) noexcept
    {
        sources_ = sources;
        mixer_ = mixer;
    }
    void setRack(int rack) noexcept { rack_ = rack; }
    int rack() const noexcept { return rack_; }

    bool modulate(int track, params::ParamId dest, const ModValue& v) noexcept override;
    void release(int track, params::ParamId dest) noexcept override;
    bool modulateRack(int rack, int track, params::ParamId dest, const ModValue& v) noexcept override;
    void releaseRack(int rack, int track, params::ParamId dest) noexcept override;
    bool liveValue01(int rack, int track, params::ParamId dest, const ModValue& v,
                     float& out01) const noexcept override;

private:
    bool apply(int rack, int track, params::ParamId dest, const ModValue* v) noexcept; // null = release

    sources::SourceBank* sources_ = nullptr;
    mix::Mixer* mixer_ = nullptr;
    int rack_ = -1;
    std::array<std::int8_t, 4> lastRackModRack_{-1, -1, -1, -1};
};
} // namespace engine::mod
