#include "engine/mod/AmpEnvelopeParams.h"

namespace engine::mod
{
namespace
{
template <typename T> bool store(T& field, T value) noexcept
{
    if (field == value)
        return false;
    field = value;
    return true;
}
} // namespace

AmpEnvField ampEnvFieldOf(params::ParamId id) noexcept
{
    using params::ParamId;
    switch (id)
    {
    case ParamId::EnvVelocity:
        return AmpEnvField::Velocity;
    case ParamId::EnvAttack:
        return AmpEnvField::Attack;
    case ParamId::EnvHold:
        return AmpEnvField::Hold;
    case ParamId::EnvRelease:
        return AmpEnvField::Release;
    case ParamId::EnvSync:
        return AmpEnvField::Sync;
    case ParamId::EnvAttackCurve:
        return AmpEnvField::AttackCurve;
    case ParamId::EnvReleaseCurve:
        return AmpEnvField::ReleaseCurve;
    case ParamId::EnvRetrigger:
        return AmpEnvField::Retrigger;
    case ParamId::EnvBypass:
        return AmpEnvField::Bypass;
    case ParamId::EnvVelocitySensitive:
        return AmpEnvField::VelocitySensitive;
    case ParamId::EnvDecay:
        return AmpEnvField::Decay;
    case ParamId::EnvSustain:
        return AmpEnvField::Sustain;
    default:
        return AmpEnvField::Count;
    }
}

bool applyParam(AmpEnvParams& p, AmpEnvField field, float v) noexcept
{
    using model::ampenv::clampIndex;
    using model::ampenv::EnvStage;
    const bool on = v >= 0.5f;
    const auto curve = on ? EnvCurve::Curve : EnvCurve::Linear;
    switch (field)
    {
    case AmpEnvField::Velocity:
        return store(p.velocity, clampIndex(EnvStage::Attack, v));
    case AmpEnvField::Attack:
        return store(p.attack, clampIndex(EnvStage::Attack, v));
    case AmpEnvField::Hold:
        return store(p.hold, clampIndex(EnvStage::Hold, v));
    case AmpEnvField::Release:
        return store(p.release, clampIndex(EnvStage::Release, v));
    case AmpEnvField::Sync:
        return store(p.sync, on);
    case AmpEnvField::AttackCurve:
        return store(p.attackCurve, curve);
    case AmpEnvField::ReleaseCurve:
        return store(p.releaseCurve, curve);
    case AmpEnvField::Retrigger:
        return store(p.retrigger, on);
    case AmpEnvField::Bypass:
        return store(p.bypass, on);
    case AmpEnvField::VelocitySensitive:
        return store(p.velocitySensitive, on);
    case AmpEnvField::Decay:
        return store(p.decay, clampIndex(EnvStage::Attack, v));
    case AmpEnvField::Sustain:
        return store(p.sustain, clampIndex(EnvStage::Attack, v));
    case AmpEnvField::Count:
        break;
    }
    return false;
}
} // namespace engine::mod
