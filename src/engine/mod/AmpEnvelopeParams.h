// The amp envelope's parameter block (ENV-011 defaults) and how parameter changes reach it. The engine keeps one
// AmpEnvParams per [scene][track] (a scene switch is an index change, never a copy); the parameter drain maps a
// catalogue id to its field once (ampEnvFieldOf) and calls applyParam() + AmpEnvelopeBank::setParams().
//
// Units (the catalogue's parameter units, not the model's 0–1): display indices 0–127, hold and release 0–128
// (128 = INFINITY), the flags 0 / 1, the curves 0 LINEAR / 1 CURVE.
#pragma once

#include "model/EnvTime.h"
#include "model/Enums.h"
#include "params/Params.h"

#include <cstdint>

namespace engine::mod
{
using model::ampenv::EnvCurve;

struct AmpEnvParams // [scene][track] block; parameter-change target
{
    std::uint8_t attack = 0, hold = 128, release = 0; // display index; 128 = INFINITY (hold, release), ENV-011 defaults
    std::uint8_t velocity = 127;
    bool velocitySensitive = true, retrigger = false, sync = false, bypass = false;
    EnvCurve attackCurve = EnvCurve::Linear, releaseCurve = EnvCurve::Linear;
    friend bool operator== (const AmpEnvParams&, const AmpEnvParams&) = default;
};

enum class AmpEnvField : std::uint8_t
{
    Velocity,          // env.velocity   0–127 (the envelope's maximum level: AmpEnvTables::velocityLevel)
    Attack,            // env.attack     0–127
    Hold,              // env.hold       0–128 (128 = INFINITY)
    Release,           // env.release    0–128 (128 = INFINITY)
    Sync,              // env.sync       0/1
    AttackCurve,       // env.attackCurve  0 LINEAR, 1 CURVE
    ReleaseCurve,      // env.releaseCurve 0 LINEAR, 1 CURVE
    Retrigger,         // env.retrigger  0/1 (ENV-007)
    Bypass,            // env.bypass     0/1 (ENV-009)
    VelocitySensitive, // env.velocitySensitive 0/1 (TRK-032 / ENV-006)
    Count
};

// The field a catalogue parameter writes; Count = not an envelope parameter.
AmpEnvField ampEnvFieldOf(params::ParamId) noexcept;

// Lock slots of the envelope (model::LockSlot; parameter units, hold and release 128 = INFINITY). Applied at the
// trigger, reverted at the next trigger (ENV-010).
inline constexpr int kLockSlotVelocity = static_cast<int>(model::LockSlot::Velocity);
inline constexpr int kLockSlotAttack = static_cast<int>(model::LockSlot::Attack);
inline constexpr int kLockSlotHold = static_cast<int>(model::LockSlot::Hold);
inline constexpr int kLockSlotRelease = static_cast<int>(model::LockSlot::Release);

// Writes one parameter value into the block. Real-time safe. Returns false when nothing changed (the caller may
// skip setParams()).
bool applyParam(AmpEnvParams& p, AmpEnvField field, float value) noexcept;
} // namespace engine::mod
