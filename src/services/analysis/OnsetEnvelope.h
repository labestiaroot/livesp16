// The onset envelope of an audio signal (shared by AUDIO INPUT BPM's BpmDetector and the AUDIO IN sync's BeatTracker):
// one value per hop of ~5 ms (kEnvelopeHz), the rise of two band levels.
//
//   - two bands split at 150 Hz: low = kicks and bass, high = the rest (12 dB/oct, so a sustained bass tone barely
//     reaches it);
//   - each band's RMS level from smoothed energies (two 10 ms one-poles for the low band, so a sustained 40 Hz tone
//     does not ripple; two of 3 ms for the high band);
//   - per hop, each band's rise beyond 5 % of the previous total level (transients count, decays, the residual ripple
//     of tones and the jitter of noise do not; a hit counts by its level, so quiet hats weigh less than the kick).
//
// No allocation; any thread (one at a time).
#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

namespace services::analysis
{
class OnsetEnvelope
{
public:
    static constexpr double kEnvelopeHz = 200.0;

    explicit OnsetEnvelope(double sampleRate = 44100.0) noexcept { prepare(sampleRate); }

    void prepare(double sampleRate) noexcept
    {
        sampleRate_ = std::max(sampleRate, 8000.0);
        hop_ = std::max(1, static_cast<int>(std::lround(sampleRate_ / kEnvelopeHz)));
        hpCoeff_ = static_cast<float>(std::exp(-2.0 * std::numbers::pi * 150.0 / sampleRate_));
        lowCoeff_ = 1.0 - std::exp(-1.0 / (0.010 * sampleRate_));
        highCoeff_ = 1.0 - std::exp(-1.0 / (0.003 * sampleRate_));
        reset();
    }

    void reset() noexcept
    {
        low1_ = low2_ = high1_ = high_ = 0;
        hpPrevIn_ = hpPrevOut_ = hp2PrevIn_ = hp2PrevOut_ = 0;
        count_ = 0;
        prevLow_ = prevHigh_ = 0;
        havePrev_ = false;
        lowRise_ = highRise_ = 0;
    }

    // One input sample; true when it ended a hop (lowRise() / highRise() hold that hop's values).
    bool sample(float x) noexcept
    {
        if (! std::isfinite(x))
            x = 0.0f;
        // Two one-pole high-passes: the first splits off the low band (x - y1), both make the high band.
        const float y1 = hpCoeff_ * (hpPrevOut_ + x - hpPrevIn_);
        hpPrevIn_ = x;
        hpPrevOut_ = std::abs(y1) < 1e-20f ? 0.0f : y1; // no denormals
        const float y = hpCoeff_ * (hp2PrevOut_ + y1 - hp2PrevIn_);
        hp2PrevIn_ = y1;
        hp2PrevOut_ = std::abs(y) < 1e-20f ? 0.0f : y;
        const double low = static_cast<double>(x) - static_cast<double>(y1);
        high1_ += highCoeff_ * (static_cast<double>(y) * static_cast<double>(y) - high1_);
        high_ += highCoeff_ * (high1_ - high_);
        low1_ += lowCoeff_ * (low * low - low1_);
        low2_ += lowCoeff_ * (low1_ - low2_);
        if (++count_ < hop_)
            return false;
        endHop();
        return true;
    }

    double lowRise() const noexcept { return lowRise_; }
    double highRise() const noexcept { return highRise_; }
    int hop() const noexcept { return hop_; }                          // input samples per envelope value
    double rate() const noexcept { return sampleRate_ / hop_; }        // envelope values per second (≈ kEnvelopeHz)
    double sampleRate() const noexcept { return sampleRate_; }

private:
    void endHop() noexcept
    {
        const double low = std::sqrt(low2_), high = std::sqrt(high_);
        const double dead = 0.05 * (prevLow_ + prevHigh_);
        lowRise_ = havePrev_ ? std::max(0.0, low - prevLow_ - dead) : 0.0;
        highRise_ = havePrev_ ? std::max(0.0, high - prevHigh_ - dead) : 0.0;
        prevLow_ = low;
        prevHigh_ = high;
        havePrev_ = true;
        count_ = 0;
    }

    double sampleRate_ = 44100.0;
    int hop_ = 1;
    float hpCoeff_ = 0;
    double lowCoeff_ = 0, highCoeff_ = 0;
    double low1_ = 0, low2_ = 0, high1_ = 0, high_ = 0; // smoothed band energies
    float hpPrevIn_ = 0, hpPrevOut_ = 0, hp2PrevIn_ = 0, hp2PrevOut_ = 0;
    int count_ = 0;
    double prevLow_ = 0, prevHigh_ = 0;
    bool havePrev_ = false;
    double lowRise_ = 0, highRise_ = 0;
};
} // namespace services::analysis
