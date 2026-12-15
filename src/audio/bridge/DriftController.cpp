#include "audio/bridge/DriftController.h"

#include <cmath>

namespace audio::bridge
{
namespace
{
std::int64_t periodsIn(double seconds, int period, double rate) noexcept
{
    return static_cast<std::int64_t>(seconds * rate / (period > 0 ? period : 1) + 0.5);
}
double clampTo(double x, double limit) noexcept
{
    if (std::isnan(x))
        return 0.0;
    return x > limit ? limit : (x < -limit ? -limit : x);
}
} // namespace

void DriftController::reset(int masterPeriod, double masterRate, bool seeded, double seedPpm,
                            const DriftTuning& tuning) noexcept
{
    t_ = tuning;
    seeded_ = seeded;
    period_ = masterPeriod > 0 ? masterPeriod : 1;
    rate_ = (std::isfinite(masterRate) && masterRate > 0.0) ? masterRate : 44100.0;
    burst_ = t_.minBurst;
    target_ = period_ + burst_ + t_.jitterSeconds * rate_;
    m_ = 0.0;
    integral_ = std::isfinite(seedPpm) ? clampTo(seedPpm * 1e-6, t_.clamp) : 0.0;
    u_ = integral_;
    primed_ = false;
    stage_ = Stage::Acquire;
    periods_ = calmPeriods_ = pinnedPeriods_ = blendPeriods_ = observed_ = 0;
    calmRef_ = integral_;
    acquirePeriods_ = periodsIn(t_.acquireSeconds, period_, rate_);
    lockPeriods_ = periodsIn(t_.lockSeconds, period_, rate_);
    learnPeriods_ = periodsIn(t_.learnSeconds, period_, rate_);
    pinnedLimit_ = periodsIn(t_.pinnedSeconds, period_, rate_);
}

void DriftController::observeBurst(double frames) noexcept
{
    if (observed_ >= learnPeriods_)
        return;
    ++observed_;
    if (! std::isfinite(frames) || frames <= burst_)
        return;
    burst_ = frames;
    target_ = period_ + burst_ + t_.jitterSeconds * rate_;
}

void DriftController::relearn() noexcept
{
    observed_ = 0;
    burst_ = t_.minBurst;
    target_ = period_ + burst_ + t_.jitterSeconds * rate_;
}

double DriftController::update(double fill) noexcept
{
    if (! std::isfinite(fill))
        return u_;
    const double e = fill - target_;
    m_ = primed_ ? m_ + t_.alpha * (e - m_) : e;
    primed_ = true;
    ++periods_;

    if (stage_ == Stage::Acquire)
    {
        // Calm: the error is small and the integrator (the clock offset found so far) has stopped moving.
        const bool calm = std::fabs(m_) < 0.25 * period_ && std::fabs(integral_ - calmRef_) < t_.settledPpm * 1e-6;
        if (calm)
            ++calmPeriods_;
        else
        {
            calmPeriods_ = 0;
            calmRef_ = integral_;
        }
        if (periods_ >= acquirePeriods_ || (seeded_ && calmPeriods_ >= lockPeriods_))
        {
            stage_ = Stage::Track;
            blendPeriods_ = lockPeriods_;
        }
    }
    // The gains are stated for a 256-frame period; scaled so the loop's time constants (seconds) do not depend on P.
    // Leaving acquisition, they glide to the tracking gains over lockSeconds: a step in Kp would step the ratio by
    // ΔKp · error at once, a phase jump the converter makes audible.
    double w = stage_ == Stage::Acquire ? 1.0 : 0.0;
    if (blendPeriods_ > 0 && lockPeriods_ > 0)
        w = static_cast<double>(blendPeriods_--) / static_cast<double>(lockPeriods_);
    const double g = period_ / t_.referencePeriod;
    const double kp = (t_.kpTrack + w * (t_.kpAcquire - t_.kpTrack)) * g;
    const double ki = (t_.kiTrack + w * (t_.kiAcquire - t_.kiTrack)) * g * g;

    const double dz = t_.deadZone * burst_;
    const double mp = m_ > dz ? m_ - dz : (m_ < -dz ? m_ + dz : 0.0);
    integral_ = clampTo(integral_ + ki * m_ / period_, t_.clamp);
    const double raw = kp * mp / period_ + integral_;
    u_ = clampTo(raw, t_.clamp);
    pinnedPeriods_ = std::fabs(raw) >= t_.clamp ? pinnedPeriods_ + 1 : 0;
    return u_;
}
} // namespace audio::bridge
