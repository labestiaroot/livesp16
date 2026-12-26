// ModMatrix — the one summing point of per-block parameter modulation (LFO-003/005/006/013, FX-083…085; ported from
// v1 engine/modulation/ModMatrix). The LFOs, the touch strip and the motion player build against it.
//
// Sources (one contribution per source per destination per track):
//   Lfo        the track LFO (engine/mod/LfoStage), Offset = lfoOut · depth/127 (FX-084, LFO-003/006)
//   PitchBend  incoming MIDI pitch bend on the strip's PITCH range (RIB-007), Offset on playback.pitch
//   Motion     the motion player's lanes (freesp16 extra), Override
//   Ribbon     the touch strip: USER1/2 items = Override, PITCH = Offset on playback.pitch (RIB-002/004)
// (v1's Transpose source is gone: the router applies transpose to the notes.)
// Values are normalised to the destination's ParamSpec range (ParamSpec::normalised): an Offset is a signed fraction
// of the full range (−1…+1), an Override an absolute position 0–1. Per destination and block the result is
//     applied = clamp((override if any source overrides, else base) + Σ offsets, 0, 1)
// with base = the destination's stored or locked value at that moment (FX-084). The clamp lives where the base
// lives: the FX slot bank clamps FX destinations (FxSlotBank::setModulation), the ParamStateSink the track ones.
// Several Override sources on one destination: the highest ModSource wins (our choice: Ribbon over Motion).
//
// Destinations are params::ParamId. The insert FX knobs (Fx1P1…Fx2P6) go to FxSlotBank::setModulation(track, unit,
// type, k, amount) for the type the slot holds now (v2: a destination names the knob, not an effect type; when the
// slot's type changes the amount moves to the new type at the next block, FX-085's "the old type's values return");
// a slot with no effect waits. Every other id goes to the ParamStateSink.
//
// Threads: everything but prepare() runs on the audio thread, inside the engine block, in this order:
//   sequencer/router (triggers, step locks)  →  sources call set()/clear()  →  applyBlock() once  →  voices
// Fixed arrays (16 tracks × 16 destination slots × the sources); nothing allocates, locks or does I/O. Dirty flags: a
// slot is applied when its value changed, when it was touched (touch(): the destination's base changed — a step
// lock, a scene switch) or once when its last source was cleared (release); free slots cost nothing.
#pragma once

#include "engine/Block.h"
#include "engine/mod/FocusedModFeed.h"
#include "engine/mod/ModValue.h"
#include "params/Params.h"

#include <array>
#include <cstdint>

namespace engine::fxbank
{
class FxSlotBank;
}

namespace engine::mod
{
enum class ModSource : std::uint8_t // ascending Override priority: the live strip beats the recorded motion
{
    Lfo,
    PitchBend,
    Motion,
    Ribbon,
    Count
};
enum class ModKind : std::uint8_t
{
    Offset,  // added to the base (signed fraction of the normalised range)
    Override // replaces the base (absolute normalised value 0–1)
};

constexpr int kModDestsPerTrack = 16;
constexpr int kModSources = static_cast<int>(ModSource::Count);
constexpr params::ParamId kNoDest = params::ParamId::Count_;

// playback.pitch is −24…+24 st: a pitch offset in cents as a normalised Offset, and back (the strip's +200 cents =
// 200 / 4800).
constexpr float kPitchSpanCents = 4800.0f;
constexpr float pitchOffset01(float cents) noexcept
{
    return cents / kPitchSpanCents;
}
constexpr float pitchOffsetCents(float offset01) noexcept
{
    return offset01 * kPitchSpanCents;
}

// The engine's track-parameter state as the matrix sees it (engine/mod/LfoStage.h TrackModSink; tests use their own).
// Called once per applied destination per block, never per sample.
class ParamStateSink
{
public:
    // Apply `v` to `dest` of `track` (current scene) on top of its stored or locked base. false = no such track
    // destination (the slot stays, so it applies once the destination exists; nothing changes meanwhile).
    virtual bool modulate(int track, params::ParamId dest, const ModValue& v) noexcept = 0;
    // `dest` of `track` is no longer modulated: back to its base value.
    virtual void release(int track, params::ParamId dest) noexcept = 0;

    // Rack-explicit overloads (backwards-compatible). Default forwards to legacy focused-rack behavior.
    virtual bool modulateRack(int rack, int track, params::ParamId dest, const ModValue& v) noexcept
    {
        (void)rack;
        return modulate(track, dest, v);
    }
    virtual void releaseRack(int rack, int track, params::ParamId dest) noexcept
    {
        (void)rack;
        release(track, dest);
    }

    virtual bool liveValue01(int rack, int track, params::ParamId dest, const ModValue& v, float& out01) const noexcept
    {
        (void)rack;
        (void)track;
        (void)dest;
        out01 = v.apply(0.5f);
        return true;
    }

protected:
    ~ParamStateSink() = default;
};

// The FX knob a destination names: track FX1..FX3, rack FX1..FX3, sendA FX1..FX2, sendB FX1..FX2, or unit -1.
static_assert(static_cast<int>(params::ParamId::Fx2P6) ==
                  static_cast<int>(params::ParamId::Fx1P1) + 2 * base::kKnobs - 1,
              "the insert FX knobs are contiguous ids, FX1 then FX2");
static_assert(static_cast<int>(params::ParamId::Fx3P6) == static_cast<int>(params::ParamId::Fx3P1) + base::kKnobs - 1,
              "the FX3 knobs are contiguous ids");
static_assert(static_cast<int>(params::ParamId::RackFx3P6) ==
                  static_cast<int>(params::ParamId::RackFx1P1) + base::kRackChainMax * base::kKnobs - 1,
              "the rack FX knobs are contiguous ids");
static_assert(static_cast<int>(params::ParamId::SendAFx2P6) ==
                  static_cast<int>(params::ParamId::SendAFx1P1) + base::kSendChainMax * base::kKnobs - 1,
              "the Send A FX knobs are contiguous ids");
static_assert(static_cast<int>(params::ParamId::SendBFx2P6) ==
                  static_cast<int>(params::ParamId::SendBFx1P1) + base::kSendChainMax * base::kKnobs - 1,
              "the Send B FX knobs are contiguous ids");

enum class FxKnobScope : std::uint8_t
{
    Track = 0,
    Rack = 1,
    SendA = 2,
    SendB = 3
};

struct FxKnob
{
    int unit = -1, k = 0;
    FxKnobScope scope = FxKnobScope::Track;
};

constexpr FxKnob fxKnobOf(params::ParamId id) noexcept
{
    const int raw = static_cast<int>(id);
    if (const int i = raw - static_cast<int>(params::ParamId::Fx1P1); i >= 0 && i < 2 * base::kKnobs)
        return FxKnob{i / base::kKnobs, i % base::kKnobs, FxKnobScope::Track};
    if (const int i = raw - static_cast<int>(params::ParamId::Fx3P1); i >= 0 && i < base::kKnobs)
        return FxKnob{2, i, FxKnobScope::Track};
    if (const int i = raw - static_cast<int>(params::ParamId::RackFx1P1);
        i >= 0 && i < base::kRackChainMax * base::kKnobs)
        return FxKnob{i / base::kKnobs, i % base::kKnobs, FxKnobScope::Rack};
    if (const int i = raw - static_cast<int>(params::ParamId::SendAFx1P1);
        i >= 0 && i < base::kSendChainMax * base::kKnobs)
        return FxKnob{i / base::kKnobs, i % base::kKnobs, FxKnobScope::SendA};
    if (const int i = raw - static_cast<int>(params::ParamId::SendBFx1P1);
        i >= 0 && i < base::kSendChainMax * base::kKnobs)
        return FxKnob{i / base::kKnobs, i % base::kKnobs, FxKnobScope::SendB};
    return FxKnob{};
}

class ModMatrix
{
public:
    // Message thread (or before the device starts): clears every slot without releasing anything.
    void prepare() noexcept
    {
        tracks_ = {};
        activeTracksMask_ = 0;
    }

    // ---- audio thread, before applyBlock() ----
    // Source `src`'s contribution to `dest` of `track` (replaces its previous one there). false = invalid track or
    // id, or no free destination slot on the track (the contribution is dropped).
    bool set(int track, params::ParamId dest, ModSource src, ModKind kind, float value01) noexcept;
    void clear(int track, ModSource src) noexcept;                       // every destination of src on the track
    void clear(int track, params::ParamId dest, ModSource src) noexcept; // one destination
    void clearAll(ModSource src) noexcept;                               // every track (e.g. strip release)
    void touch(int track) noexcept; // the track's bases changed: re-apply its active destinations this block
    void touchAll() noexcept;       // scene switch

    // Once per block, after the step locks and before the voices.
    // rack >= 0: route non-FX destinations through rack-explicit sink overloads and apply FX to that rack.
    // rack < 0: legacy focused-rack behavior.
    void applyBlock(fxbank::FxSlotBank& fx, ParamStateSink& sink, int rack = -1) noexcept;

    // Populates the focused-rack/track/FX live modulation snapshot (O(1) early-out when no modulations are active).
    void fillFocusedSnapshot(int rack, int track, const ParamStateSink& sink, const fxbank::FxSlotBank& fx,
                             int meteredLogicalSlot, FocusedModFeed& out) const noexcept;

    // ---- inspection (audio thread; tests and the stages) ----
    ModValue value(int track, params::ParamId dest) const noexcept;                    // zero if not modulated
    float contribution(int track, params::ParamId dest, ModSource src) const noexcept; // 0 if none
    bool modulated(int track, params::ParamId dest) const noexcept;
    int activeDestinations(int track) const noexcept;
    // An FX destination the last applyBlock() could not apply because its slot holds no effect.
    bool stale(int track, params::ParamId dest) const noexcept;

private:
    struct Slot
    {
        params::ParamId dest = kNoDest;
        float value[kModSources]{};
        std::uint8_t sources = 0;   // bit s = source s contributes
        std::uint8_t overrides = 0; // bit s = source s is an Override
        bool dirty = false;         // apply in the next applyBlock()
        bool applied = false;       // the destination currently holds a modulation (release it when emptied)
        bool stale = false;
        std::int8_t fxType = -1;  // FX destinations: the type the bank's amount was set for
        std::int16_t fxSlot = -1; // FX destinations: logical slot the bank's amount was set for
        std::int8_t fxRack = -1;  // FX destinations: rack the amount was applied to (-1 = focused/legacy)
    };
    struct Track
    {
        std::array<Slot, kModDestsPerTrack> slot{};
        std::uint16_t used = 0; // bit i = slot i has a destination (active or waiting for its release)
    };
    static bool validTrack(int t) noexcept { return t >= 0 && t < kTracks; }
    Slot* find(int track, params::ParamId dest) noexcept;
    const Slot* find(int track, params::ParamId dest) const noexcept;
    static ModValue sum(const Slot&) noexcept;
    void applyFx(int track, Slot& slot, FxKnob knob, fxbank::FxSlotBank& fx, int rack) noexcept;

    std::array<Track, kTracks> tracks_{};
    std::uint16_t activeTracksMask_ = 0;
};
} // namespace engine::mod
