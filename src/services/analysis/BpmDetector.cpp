#include "services/analysis/BpmDetector.h"

#include <algorithm>
#include <cmath>

namespace services::analysis
{
BpmDetector::BpmDetector() : BpmDetector(Options {}) {}

BpmDetector::BpmDetector(Options options) : options_(options)
{
    options_.sampleRate = std::max(options_.sampleRate, 8000.0);
    options_.minBpm = std::clamp(options_.minBpm, 20.0, 400.0);
    options_.maxBpm = std::clamp(options_.maxBpm, options_.minBpm + 1.0, 600.0);
    options_.windowSeconds = std::clamp(options_.windowSeconds, 2.0, 30.0);
    envelope_.prepare(options_.sampleRate);
    hop_ = envelope_.hop();
    envHz_ = envelope_.rate();
    minLag_ = static_cast<int>(std::floor(60.0 * envHz_ / options_.maxBpm));
    maxLag_ = static_cast<int>(std::ceil(60.0 * envHz_ / options_.minBpm));
    const auto size = static_cast<std::size_t>(std::lround(options_.windowSeconds * envHz_));
    ring_.assign(std::max(size, static_cast<std::size_t>(maxLag_) * 5), 0.0f);
    linear_.assign(ring_.size(), 0.0f);
}

void BpmDetector::reset() noexcept
{
    std::fill(ring_.begin(), ring_.end(), 0.0f);
    write_ = filled_ = 0;
    envelope_.reset();
}

void BpmDetector::push(const float* mono, std::size_t frames) noexcept
{
    if (mono == nullptr)
        return;
    for (std::size_t i = 0; i < frames; ++i)
        sample(mono[i]);
}

void BpmDetector::pushStereo(const float* left, const float* right, std::size_t frames) noexcept
{
    if (left == nullptr && right == nullptr)
        return;
    for (std::size_t i = 0; i < frames; ++i)
    {
        const float l = left != nullptr ? left[i] : 0.0f, r = right != nullptr ? right[i] : 0.0f;
        sample(left != nullptr && right != nullptr ? 0.5f * (l + r) : l + r);
    }
}

void BpmDetector::sample(float x) noexcept
{
    if (envelope_.sample(x))
        pushOnset(static_cast<float>(envelope_.lowRise() + envelope_.highRise()));
}

void BpmDetector::pushOnset(float value) noexcept
{
    ring_[write_] = std::isfinite(value) ? value : 0.0f;
    write_ = (write_ + 1) % ring_.size();
    filled_ = std::min(filled_ + 1, ring_.size());
}

double BpmDetector::acf(const std::vector<float>& env, int lag) const noexcept
{
    const std::size_t n = filled_, l = static_cast<std::size_t>(lag);
    if (l >= n)
        return 0;
    double s = 0;
    for (std::size_t i = l; i < n; ++i)
        s += static_cast<double>(env[i]) * static_cast<double>(env[i - l]);
    return s / static_cast<double>(n - l); // unbiased: long lags are not penalised for their shorter overlap
}

double BpmDetector::peak(const std::vector<float>& env, int lag) const noexcept
{
    return std::max({acf(env, lag - 1), acf(env, lag), acf(env, lag + 1)});
}

// The lag of the correlation peak near `lag`, to a fraction of a hop (a parabola through the three samples).
double BpmDetector::refinedLag(const std::vector<float>& env, int lag) const noexcept
{
    // The exact peak within ±1 of the expected position first.
    int best = lag;
    double bestV = acf(env, lag);
    for (int d : {-1, 1})
        if (const double v = acf(env, lag + d); v > bestV)
        {
            bestV = v;
            best = lag + d;
        }
    const double a = acf(env, best - 1), b = bestV, c = acf(env, best + 1);
    const double den = a - 2 * b + c;
    const double off = den < 0 ? std::clamp(0.5 * (a - c) / den, -0.5, 0.5) : 0.0;
    return best + off;
}

BpmDetector::Estimate BpmDetector::estimate() const noexcept
{
    Estimate e;
    const std::size_t n = filled_;
    if (n < static_cast<std::size_t>(maxLag_) * 4)
        return e;
    // The window in time order, smoothed (1 4 6 4 1) / 16, mean removed.
    const std::size_t start = (write_ + ring_.size() - n) % ring_.size();
    auto at = [&](std::size_t i) noexcept
    {
        const std::size_t j = std::min(i, n - 1);
        return ring_[(start + j) % ring_.size()];
    };
    double mean = 0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const float a = i >= 2 ? at(i - 2) : at(0), b = i >= 1 ? at(i - 1) : at(0);
        linear_[i] = (a + 4 * b + 6 * at(i) + 4 * at(i + 1) + at(i + 2)) / 16.0f;
        mean += static_cast<double>(linear_[i]);
    }
    mean /= static_cast<double>(n);
    for (std::size_t i = 0; i < n; ++i)
        linear_[i] = static_cast<float>(static_cast<double>(linear_[i]) - mean);
    const double zero = acf(linear_, 0);
    if (zero <= 1e-12)
        return e;

    double best = 0;
    int bestLag = 0;
    for (int lag = minLag_; lag <= maxLag_; ++lag)
        if (const double v = acf(linear_, lag); v > best)
        {
            best = v;
            bestLag = lag;
        }
    if (bestLag == 0)
        return e;
    // The shortest lag (fastest tempo) that is a local peak nearly as strong as the best.
    int lag = bestLag;
    for (int l = minLag_; l < bestLag; ++l)
    {
        const double v = acf(linear_, l);
        if (v >= kOctaveShare * best && v >= acf(linear_, l - 1) && v >= acf(linear_, l + 1))
        {
            lag = l;
            break;
        }
    }
    // Refine on the multiples the window holds (the longest span measures the period best).
    double period = refinedLag(linear_, lag);
    for (int k = 2; k <= 4; ++k)
    {
        const int lagK = static_cast<int>(std::lround(period * k));
        if (static_cast<std::size_t>(lagK + 2) * 2 > n)
            break;
        const double v = peak(linear_, lagK);
        if (v < 0.5 * best)
            break; // the multiple is not a clear peak (swing, tempo drift): keep the shorter measurement
        period = refinedLag(linear_, lagK) / k;
    }
    const double bpm = 60.0 * envHz_ / period;
    e.confidence = std::clamp(peak(linear_, lag) / zero, 0.0, 1.0);
    e.bpm = std::round(bpm * 10.0) / 10.0;
    e.rawBpm = bpm;
    e.valid = e.confidence >= kMinConfidence && e.bpm >= options_.minBpm - 0.05 && e.bpm <= options_.maxBpm + 0.05;
    return e;
}
} // namespace services::analysis
