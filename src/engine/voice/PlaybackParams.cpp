#include "engine/voice/PlaybackParams.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::voice
{
namespace
{
constexpr float kMaxPitchUnits = kMaxPitchCents / kPitchCentsPerUnit;
constexpr float kGlideDenormalFloor = 1.0e-30f;

float sanitizePitchUnits(float v) noexcept
{
    if (! (v == v) || v > kMaxPitchUnits || v < -kMaxPitchUnits)
    {
        if (! (v == v))
            return 0.0f;
        return v > kMaxPitchUnits ? kMaxPitchUnits : -kMaxPitchUnits;
    }
    return v;
}

float flushGlideDenormal(float v) noexcept
{
    return (v > -kGlideDenormalFloor && v < kGlideDenormalFloor) ? 0.0f : v;
}

bool isGlidableSlot(int slot) noexcept
{
    return slot == lockslot::Pitch;
}

std::int64_t toFrames(float v) noexcept
{
    if (! std::isfinite(v) || v <= 0.0f)
        return 0;
    constexpr double kMaxFrames = 9223372036854774784.0; // largest double < 2^63
    const double d = static_cast<double>(v);
    if (d >= kMaxFrames)
        return std::numeric_limits<std::int64_t>::max();
    return static_cast<std::int64_t>(std::llround(d));
}

PlaybackField fieldOfSlot(int slot) noexcept
{
    switch (slot)
    {
    case lockslot::Start:
        return PlaybackField::Start;
    case lockslot::LoopStart:
        return PlaybackField::LoopStart;
    case lockslot::Length:
        return PlaybackField::Length;
    case lockslot::Pitch:
        return PlaybackField::Pitch;
    case lockslot::TimeStretch:
        return PlaybackField::TimeStretch;
    case lockslot::Loop:
        return PlaybackField::Loop;
    case lockslot::Reverse:
        return PlaybackField::Reverse;
    default:
        return PlaybackField::Count;
    }
}
} // namespace

PlaybackField playbackFieldOf(params::ParamId id) noexcept
{
    using params::ParamId;
    switch (id)
    {
    case ParamId::PlaybackPitch:
        return PlaybackField::Pitch;
    case ParamId::PlaybackStart:
        return PlaybackField::Start;
    case ParamId::PlaybackLoopStart:
        return PlaybackField::LoopStart;
    case ParamId::PlaybackLength:
        return PlaybackField::Length;
    case ParamId::PlaybackLoop:
        return PlaybackField::Loop;
    case ParamId::PlaybackStretch:
        return PlaybackField::TimeStretch;
    case ParamId::PlaybackReverse:
        return PlaybackField::Reverse;
    case ParamId::PlaybackBypass:
        return PlaybackField::Bypass;
    default:
        return PlaybackField::Count;
    }
}

void setField(PlaybackParams& p, PlaybackField field, float value) noexcept
{
    switch (field)
    {
    case PlaybackField::Pitch:
    {
        const float c = sanitizePitchUnits(value) * kPitchCentsPerUnit;
        p.pitchCents = c < -kMaxPitchCents ? -kMaxPitchCents : (c > kMaxPitchCents ? kMaxPitchCents : c);
        break;
    }
    case PlaybackField::Start:
        p.region.start = toFrames(value);
        break;
    case PlaybackField::LoopStart:
        p.region.loopStart = toFrames(value);
        break;
    case PlaybackField::Length:
        p.region.length = toFrames(value);
        break;
    case PlaybackField::Loop:
        p.region.loop = value >= 0.5f;
        break;
    case PlaybackField::Reverse:
        p.region.reverse = value >= 0.5f;
        break;
    case PlaybackField::Bypass:
        p.bypass = value >= 0.5f;
        break;
    case PlaybackField::TimeStretch:
    {
        if (! std::isfinite(value))
        {
            p.stretch = StretchMode::Off;
            break;
        }
        const long m = std::lround(std::clamp(static_cast<double>(value), 0.0, 2.0));
        p.stretch = m <= 0 ? StretchMode::Off : (m == 1 ? StretchMode::Resample : StretchMode::MasterTempo);
        break;
    }
    case PlaybackField::Count:
        break;
    }
}

bool PlaybackParamBlock::set(PlaybackField field, std::uint16_t scope, float value) noexcept
{
    if (field == PlaybackField::Count || scope > 0xFF)
        return false;
    setField(params_[(scope / kTracks) & (kScenes - 1)][scope % kTracks], field, value);
    return true;
}

PlaybackParams PlaybackLocks::resolve(const PlaybackParams& base, std::uint64_t mask, const float* values,
                                      const std::uint8_t* change) noexcept
{
    PlaybackParams p = base;
    if (values == nullptr)
        mask = 0;
    for (const int slot : lockslot::kPlaybackSlots)
    {
        const std::uint64_t bit = std::uint64_t{1} << slot;
        if ((mask & bit) != 0)
        {
            const float v = values[slot];
            setField(p, fieldOfSlot(slot), v);
            glideMask_ &= ~bit;
            glideRem_[slot] = 0;
            const auto kind = change != nullptr ? static_cast<LockChange>(change[slot]) : LockChange::Revert;
            const bool isHold = (kind == LockChange::Hold || kind == LockChange::Glide);
            if (! isHold) // LockChange::Revert, LockChange::Ring (voice has no FX tail -> Revert), or invalid
            {
                held_ &= ~bit;
                revertMask_ |= bit;
                revertValue_[slot] = isGlidableSlot(slot) ? sanitizePitchUnits(v) : v;
            }
            else
            {
                held_ |= bit;
                heldValue_[slot] = v;
                revertMask_ &= ~bit;
            }
        }
        else if ((held_ & bit) != 0)
        {
            setField(p, fieldOfSlot(slot), heldValue_[slot]);
        }
        else if ((revertMask_ & bit) != 0)
        {
            revertMask_ &= ~bit;
            if (isGlidableSlot(slot))
            {
                const float startVal = sanitizePitchUnits(revertValue_[slot]);
                const float targetVal = sanitizePitchUnits(base.pitchCents * (1.0f / kPitchCentsPerUnit));
                if (startVal != targetVal)
                {
                    glideMask_ |= bit;
                    glideRem_[slot] = kStepRevertGlideFrames;
                    glideStart_[slot] = startVal;
                    glideTarget_[slot] = targetVal;
                    glideCurrent_[slot] = startVal;
                }
                else
                {
                    glideMask_ &= ~bit;
                    glideRem_[slot] = 0;
                }
            }
        }
    }
    return p;
}

PlaybackParams PlaybackLocks::resolveWithGlide(const PlaybackParams& base, std::uint64_t mask, const float* values,
                                               const std::uint8_t* change, int advanceFrames) noexcept
{
    PlaybackParams p = resolve(base, mask, values, change);
    advanceGlide(p, advanceFrames);
    return p;
}

PlaybackParams PlaybackLocks::applyHeld(const PlaybackParams& base) const noexcept
{
    PlaybackParams p = base;
    if (held_ == 0)
        return p;
    for (const int slot : lockslot::kPlaybackSlots)
    {
        const std::uint64_t bit = std::uint64_t{1} << slot;
        if ((held_ & bit) != 0)
            setField(p, fieldOfSlot(slot), heldValue_[slot]);
    }
    return p;
}

bool PlaybackLocks::advanceGlide(PlaybackParams& params, int frames) noexcept
{
    if (glideMask_ == 0)
        return false;
    const int step = frames > 0 ? frames : 0;
    bool applied = false;
    for (const int slot : lockslot::kPlaybackSlots)
    {
        if (! isGlidableSlot(slot))
            continue;
        const std::uint64_t bit = std::uint64_t{1} << slot;
        if ((glideMask_ & bit) == 0)
            continue;
        applied = true;
        const int rem = glideRem_[slot];
        const int nextRem = rem > step ? (rem - step) : 0;
        glideRem_[slot] = nextRem;
        const float target = sanitizePitchUnits(params.pitchCents * (1.0f / kPitchCentsPerUnit));
        glideTarget_[slot] = target;
        if (nextRem > 0)
        {
            const float alpha =
                static_cast<float>(kStepRevertGlideFrames - nextRem) / static_cast<float>(kStepRevertGlideFrames);
            const float cur = flushGlideDenormal(glideStart_[slot] + (target - glideStart_[slot]) * alpha);
            glideCurrent_[slot] = cur;
            setField(params, fieldOfSlot(slot), cur);
        }
        else
        {
            glideCurrent_[slot] = target;
            glideMask_ &= ~bit;
            setField(params, fieldOfSlot(slot), target);
        }
    }
    return applied;
}

void PlaybackLocks::clearGlides() noexcept
{
    revertMask_ = 0;
    glideMask_ = 0;
    for (int i = 0; i < model::kLockSlotCount; ++i)
    {
        revertValue_[i] = 0.0f;
        glideStart_[i] = 0.0f;
        glideTarget_[i] = 0.0f;
        glideCurrent_[i] = 0.0f;
        glideRem_[i] = 0;
    }
}

void PlaybackLocks::reset() noexcept
{
    held_ = 0;
    for (int i = 0; i < model::kLockSlotCount; ++i)
        heldValue_[i] = 0.0f;
    clearGlides();
}

int PlaybackLocks::glideRemaining(int slot) const noexcept
{
    if (slot < 0 || slot >= model::kLockSlotCount)
        return 0;
    const std::uint64_t bit = std::uint64_t{1} << slot;
    return (glideMask_ & bit) != 0 ? glideRem_[slot] : 0;
}

float PlaybackLocks::glideValue(int slot, float fallback) const noexcept
{
    if (slot < 0 || slot >= model::kLockSlotCount)
        return fallback;
    const std::uint64_t bit = std::uint64_t{1} << slot;
    return (glideMask_ & bit) != 0 ? glideCurrent_[slot] : fallback;
}
} // namespace engine::voice
