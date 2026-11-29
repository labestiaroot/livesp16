// A delay-locked loop that maps an audio device's period starts to the monotonic clock (plan §9.1): given the
// (noisy) wake-up time of each period, it estimates the true time of each period start and the true length of a
// frame in nanoseconds. Second-order loop (F. Adriaensen, "Using a DLL to filter time", 2005). Bandwidth ≈ 0.25 Hz
// by default: jitter of a few hundred microseconds becomes a smooth time line within a few seconds.
//
// One thread (the audio thread) updates; others read the published anchor through a SeqLock.
#pragma once

#include <cmath>
#include <cstdint>

namespace base::time
{
class Dll
{
public:
    // periodFrames at `rate` frames/s, first period observed at t0Ns.
    void reset(std::int64_t t0Ns, int periodFrames, double rate, double bandwidthHz = 0.25) noexcept
    {
        periodFrames_ = periodFrames;
        const double periodS = periodFrames / rate;
        const double omega = 2.0 * 3.14159265358979323846 * bandwidthHz * periodS;
        b_ = std::sqrt(2.0) * omega;
        c_ = omega * omega;
        e2_ = periodS * 1e9;
        t0_ = static_cast<double>(t0Ns);
        t1_ = t0_ + e2_;
        frames0_ = 0;
        running_ = true;
    }

    // Called once per period with the observed time of the new period start. Returns the filtered time of it.
    std::int64_t update(std::int64_t observedNs) noexcept
    {
        const double e = static_cast<double>(observedNs) - t1_;
        // A gap of several periods (an xrun, a debugger): restart instead of slewing for seconds.
        if (std::fabs(e) > 4.0 * e2_)
        {
            const double nominal = e2_;
            t0_ = static_cast<double>(observedNs);
            t1_ = t0_ + nominal;
            frames0_ += periodFrames_;
            return observedNs;
        }
        t0_ = t1_;
        t1_ += b_ * e + e2_;
        e2_ += c_ * e;
        frames0_ += periodFrames_;
        return static_cast<std::int64_t>(t0_);
    }

    bool running() const noexcept { return running_; }
    // Filtered time of the current period start, its frame index and the estimated frame length.
    std::int64_t periodStartNs() const noexcept { return static_cast<std::int64_t>(t0_); }
    std::int64_t periodStartFrame() const noexcept { return frames0_; }
    // The loop's smoothed period estimate (not t1 − t0, which carries the proportional correction of the last error).
    double nsPerFrame() const noexcept { return e2_ / periodFrames_; }

    // Time of an engine frame (may lie before or after the current period).
    std::int64_t timeOfFrame(std::int64_t frame) const noexcept
    {
        return static_cast<std::int64_t>(t0_ + static_cast<double>(frame - frames0_) * nsPerFrame());
    }

private:
    double b_ = 0, c_ = 0, e2_ = 0, t0_ = 0, t1_ = 0;
    std::int64_t frames0_ = 0;
    int periodFrames_ = 1;
    bool running_ = false;
};
} // namespace base::time
