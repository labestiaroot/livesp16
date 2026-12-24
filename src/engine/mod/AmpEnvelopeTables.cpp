#include "engine/mod/AmpEnvelopeTables.h"

#include "base/Limits.h"

#include <algorithm>
#include <cmath>

namespace engine::mod
{
namespace
{
using model::ampenv::EnvStage;

std::int32_t framesOf(double seconds, double sampleRate) noexcept
{
    if (std::isinf(seconds))
        return AmpEnvTables::kInfinite;
    const double f = std::floor(seconds * sampleRate + 0.5);
    return f > 2.0e9 ? 2000000000 : static_cast<std::int32_t>(f);
}

double rhoFor(std::int32_t frames, double residual) noexcept
{
    return frames > 0 ? std::exp(std::log(residual) / static_cast<double>(frames)) : 0.0;
}

AmpEnvTables::Segment attackSegment(double seconds, double sampleRate) noexcept
{
    const auto n = framesOf(seconds, sampleRate);
    return {n, rhoFor(n, AmpEnvTables::kAttackResidual)};
}

AmpEnvTables::Segment releaseSegment(double seconds, double sampleRate) noexcept
{
    auto n = framesOf(seconds, sampleRate);
    if (n != AmpEnvTables::kInfinite && n < AmpEnvTables::kDeclickFrames)
        n = AmpEnvTables::kDeclickFrames;
    return {n, n == AmpEnvTables::kInfinite ? 1.0 : rhoFor(n, AmpEnvTables::kReleaseResidual)};
}
} // namespace

void AmpEnvTables::build(Table& t, bool sync, double bpm) const noexcept
{
    for (int i = 0; i < kIndices; ++i)
    {
        const auto idx = static_cast<std::uint8_t>(i);
        const auto k = static_cast<std::size_t>(i);
        t.attack[k] = attackSegment(model::ampenv::envSecondsExact(EnvStage::Attack, idx, sync, bpm), sampleRate_);
        t.hold[k] = framesOf(model::ampenv::envSecondsExact(EnvStage::Hold, idx, sync, bpm), sampleRate_);
        t.release[k] = releaseSegment(model::ampenv::envSecondsExact(EnvStage::Release, idx, sync, bpm), sampleRate_);
    }
}

float AmpEnvTables::velocityLevel(int index) noexcept
{
    if (index <= 0)
        return 0.0f;
    if (index >= 127)
        return 1.0f;
    struct Run
    {
        int to;
        double slope; // per index
    };
    constexpr Run kRuns[] = {{8, 0.001}, {14, 0.003}, {19, 0.006}, {126, 0.008720719}};
    double level = 0.0031622776; // −50 dB at 1
    int at = 1;
    for (const Run& r : kRuns)
    {
        const int n = std::min(index, r.to) - at;
        level += r.slope * std::max(n, 0);
        at += std::max(n, 0);
    }
    return static_cast<float>(level);
}

void AmpEnvTables::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    const auto bf = framesOf(kBypassRampSeconds, sampleRate_);
    bypassFrames_ = bf < 1 ? 1 : bf;
    declickAttack_ = {kDeclickFrames, rhoFor(kDeclickFrames, kAttackResidual)};
    build(free_, false, 120.0);
    bpm_ = 0.0;
    setTempo(120.0);
}

bool AmpEnvTables::setTempo(double bpm) noexcept
{
    if (bpm == bpm_ || ! (bpm > 0.0))
        return false;
    bpm_ = bpm;
    build(sync_, true, bpm);
    return true;
}

AmpEnvTables::Segment AmpEnvTables::attack(std::uint8_t index, bool sync) const noexcept
{
    return table(sync).attack[index > model::ampenv::kMaxFiniteIndex ? model::ampenv::kMaxFiniteIndex : index];
}

std::int32_t AmpEnvTables::hold(std::uint8_t index, bool sync) const noexcept
{
    return index >= model::ampenv::kInfinityIndex ? kInfinite : table(sync).hold[index];
}

AmpEnvTables::Segment AmpEnvTables::decay(std::uint8_t index, bool sync) const noexcept
{
    return table(sync).release[index > model::ampenv::kMaxFiniteIndex ? model::ampenv::kMaxFiniteIndex : index];
}

AmpEnvTables::Segment AmpEnvTables::release(std::uint8_t index, bool sync) const noexcept
{
    return table(sync).release[index >= model::ampenv::kInfinityIndex ? model::ampenv::kInfinityIndex : index];
}
} // namespace engine::mod
