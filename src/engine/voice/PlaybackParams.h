// Playback parameters of a Sample track (PLY-001…044): the region, pitch,
// bypass and stretch mode per [scene][track], the ParamChange targets that fill them, and the step-lock resolution
// of a trigger (SEQ-021: Start, Loop start, Length, Pitch, Time stretch, Loop, Reverse).
//
// Units on the wire (parameter changes and lock values: the ParamSpec units of params/catalogue.def):
//   playback.start / loopStart / length   frames (exact as float below 2^24 frames)
//   playback.pitch                        semitones (kPitchCentsPerUnit converts; the voice works in cents)
//   playback.loop / reverse / bypass      0 / 1;  playback.stretch  0 OFF, 1 RESAMPLE, 2 MASTER TEMPO
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"
#include "model/PlaybackGrid.h"
#include "params/Params.h"

#include <cstdint>

namespace engine::voice
{
using model::StretchMode;
using model::playback::kWholeSample;

constexpr float kPitchCentsPerUnit = 100.0f;       // playback.pitch is edited in semitones (ParamSpec unit "st")
constexpr float kMaxPitchCents = 2400.0f;          // PLY-020, TIME STRETCH OFF
inline constexpr int kStepRevertGlideFrames = 485; // ~11 ms at 44.1 kHz (PR-B6C anti-click STEP revert glide)

struct Region // PLY-001: frame positions within the sample; end = start + length
{
    std::int64_t start = 0, loopStart = 0, length = kWholeSample;
    bool loop = false, reverse = false;

    std::int64_t end() const noexcept { return start + length; }
    // PLY-001 invariants against a sample of `frames` frames (model::playback::clampRegion).
    Region clamp(std::int64_t frames) const noexcept
    {
        const auto r = model::playback::clampRegion({start, loopStart, length}, frames);
        return {r.start, r.loopStart, r.length, loop, reverse};
    }
};

struct PlaybackParams // [scene][track] block, ParamChange target
{
    Region region{};
    float pitchCents = 0.0f;
    bool bypass = false;                    // PLY-044: silent, settings kept
    StretchMode stretch = StretchMode::Off; // TIME STRETCH: OFF / RESAMPLE / MASTER TEMPO (stretch/StretchMode.h)
};

// The parameters the voice implements, as one enum for the engine's parameter switch.
enum class PlaybackField : std::uint8_t
{
    Pitch,
    Start,
    LoopStart,
    Length,
    Loop,
    TimeStretch,
    Reverse,
    Bypass,
    Count // not a playback parameter
};

// ParamId::PlaybackPitch → PlaybackField::Pitch …; Count for any other parameter.
PlaybackField playbackFieldOf(params::ParamId id) noexcept;

// One field of `p` from a ParamChange value / lock value in wire units (above).
void setField(PlaybackParams& p, PlaybackField field, float value) noexcept;

// The playback parameters of every scene and track (scenes × tracks): a scene switch is an index change, never a copy.
class PlaybackParamBlock
{
public:
    static constexpr int kScenes = base::kScenes, kTracks = base::kTracks;

    // scope = scene · 16 + track (ParamChange::scope); false for an out-of-range scope or field.
    bool set(PlaybackField field, std::uint16_t scope, float value) noexcept;
    PlaybackParams& at(int scene, int track) noexcept { return params_[scene & (kScenes - 1)][track & (kTracks - 1)]; }
    const PlaybackParams& at(int scene, int track) const noexcept
    {
        return params_[scene & (kScenes - 1)][track & (kTracks - 1)];
    }

private:
    PlaybackParams params_[kScenes][kTracks]; // default-initialised (no braces: GCC 11 build time)
};

// Step-lock slots the voice takes from a trigger (sequencer.md "Lockable parameters"; model::LockSlot order).
namespace lockslot
{
constexpr int of(model::LockSlot s) noexcept
{
    return static_cast<int>(s);
}
constexpr int Start = of(model::LockSlot::Start), LoopStart = of(model::LockSlot::LoopStart),
              Length = of(model::LockSlot::Length), Pitch = of(model::LockSlot::Pitch),
              TimeStretch = of(model::LockSlot::Stretch), Loop = of(model::LockSlot::Loop),
              Reverse = of(model::LockSlot::Reverse);
constexpr int kPlaybackSlots[] = {Start, LoopStart, Length, Pitch, TimeStretch, Loop, Reverse};
} // namespace lockslot

enum class LockChange : std::uint8_t
{
    Revert = 0, // the value applies to this step, then reverts to base with a 485-frame anti-click glide
    Hold = 1,   // the value stays for following steps until another lock, STOP, or pattern switch
    Glide = 2,  // legacy glide value (treated as Hold for backward compatibility)
    Ring = 3    // mirrored from model::LockChange; voice params have no FX tail -> treated as Revert
};

static_assert(static_cast<std::uint8_t>(LockChange::Revert) == static_cast<std::uint8_t>(model::LockChange::Revert) &&
                  static_cast<std::uint8_t>(LockChange::Hold) == static_cast<std::uint8_t>(model::LockChange::Hold) &&
                  static_cast<std::uint8_t>(LockChange::Glide) == static_cast<std::uint8_t>(model::LockChange::Glide) &&
                  static_cast<std::uint8_t>(LockChange::Ring) == static_cast<std::uint8_t>(model::LockChange::Ring),
              "engine::voice::LockChange must mirror model::LockChange");

// Per track: resolves a trigger's lock slots on top of the track's parameters (SEQ-021, PR-B6C). Locked values apply
// to this step; Revert / Ring locks revert at the next step with a 485-frame linear anti-click glide, while Hold stays
// until another lock, transport STOP, or pattern switch.
class PlaybackLocks
{
public:
    static constexpr int kStepRevertGlideFrames = engine::voice::kStepRevertGlideFrames;

    // mask: bit s = slot s locked; values / change indexed by slot (LockSet layout); null pointers = no locks.
    // Returns the resolved target PlaybackParams and arms any 485-frame STEP revert glide for continuous fields.
    PlaybackParams resolve(const PlaybackParams& base, std::uint64_t mask, const float* values,
                           const std::uint8_t* change) noexcept;
    // Resolves step locks and samples any active revert glide after `advanceFrames` frames.
    PlaybackParams resolveWithGlide(const PlaybackParams& base, std::uint64_t mask, const float* values,
                                    const std::uint8_t* change, int advanceFrames = 0) noexcept;
    // Applies only currently held (Hold/Glide) locks onto `base` without consuming revert/glide state.
    PlaybackParams applyHeld(const PlaybackParams& base) const noexcept;
    // Advances active STEP revert glides by `frames` samples (zero allocs, zero libm, zero denormals).
    bool advanceGlide(PlaybackParams& params, int frames) noexcept;
    void clearGlides() noexcept;
    void reset() noexcept;

    std::uint64_t heldMask() const noexcept { return held_; }
    std::uint64_t glideMask() const noexcept { return glideMask_; }
    bool hasActiveGlide() const noexcept { return glideMask_ != 0; }
    int glideRemaining(int slot) const noexcept;
    float glideValue(int slot, float fallback) const noexcept;

private:
    std::uint64_t held_ = 0;
    std::uint64_t revertMask_ = 0;
    std::uint64_t glideMask_ = 0;
    float heldValue_[model::kLockSlotCount]{};
    float revertValue_[model::kLockSlotCount]{};
    float glideStart_[model::kLockSlotCount]{};
    float glideTarget_[model::kLockSlotCount]{};
    float glideCurrent_[model::kLockSlotCount]{};
    int glideRem_[model::kLockSlotCount]{};
};
} // namespace engine::voice
