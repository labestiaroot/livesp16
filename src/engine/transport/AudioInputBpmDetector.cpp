#include "engine/transport/AudioInputBpmDetector.h"

#include <algorithm>
#include <cmath>

namespace engine::transport
{
void AudioInputBpmDetector::prepare(double sampleRate) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    reset();
}

void AudioInputBpmDetector::reset() noexcept
{
    sampleCounter_ = 0;
    lastSignalSample_ = 0;
    lastOnsetSample_ = 0;
    fastEnv_ = 0.0f;
    slowEnv_ = 0.0f;
    onsets_.fill(0);
    onsetHead_ = 0;
    onsetCount_ = 0;
    bpm_.store(0.0f, std::memory_order_relaxed);
    confidence_.store(0.0f, std::memory_order_relaxed);
    signalPresent_.store(false, std::memory_order_relaxed);
    peak_.store(0.0f, std::memory_order_relaxed);
}

void AudioInputBpmDetector::process(const float* inL, const float* inR, int frames) noexcept
{
    if (frames <= 0)
        return;

    if (inL == nullptr && inR == nullptr)
    {
        sampleCounter_ += static_cast<std::uint64_t>(frames);
        signalPresent_.store(false, std::memory_order_relaxed);
        peak_.store(0.0f, std::memory_order_relaxed);
        return;
    }

    float blockPeak = 0.0f;
    float sumSq = 0.0f;
    for (int i = 0; i < frames; ++i)
    {
        const float l = inL != nullptr ? inL[i] : 0.0f;
        const float r = inR != nullptr ? inR[i] : l;
        const float mono = 0.5f * (l + r);
        const float a = mono < 0.0f ? -mono : mono;
        if (a > blockPeak)
            blockPeak = a;
        sumSq += mono * mono;
    }
    const float rms = std::sqrt(sumSq / static_cast<float>(frames));
    peak_.store(blockPeak, std::memory_order_relaxed);

    if (blockPeak >= kSignalThreshold)
        lastSignalSample_ = sampleCounter_;

    const std::uint64_t signalHold = static_cast<std::uint64_t>(fs_ * 1.0); // 1 s signal hold
    const bool present =
        (lastSignalSample_ != 0 || blockPeak >= kSignalThreshold) && (sampleCounter_ - lastSignalSample_ <= signalHold);
    signalPresent_.store(present, std::memory_order_relaxed);

    if (! present)
    {
        sampleCounter_ += static_cast<std::uint64_t>(frames);
        confidence_.store(0.0f, std::memory_order_relaxed);
        return;
    }

    // Envelope follower onset detector (minimum 180 ms refractory period ~ 333 BPM max transient).
    fastEnv_ = fastEnv_ * 0.65f + rms * 0.35f;
    slowEnv_ = slowEnv_ * 0.96f + rms * 0.04f;
    const std::uint64_t minGap = static_cast<std::uint64_t>(0.18 * fs_);
    const std::uint64_t midSample = sampleCounter_ + static_cast<std::uint64_t>(frames / 2);

    if (fastEnv_ > slowEnv_ * 1.45f && fastEnv_ >= kSignalThreshold &&
        (lastOnsetSample_ == 0 || (midSample - lastOnsetSample_) >= minGap))
    {
        lastOnsetSample_ = midSample;
        onsets_[static_cast<std::size_t>(onsetHead_)] = midSample;
        onsetHead_ = (onsetHead_ + 1) % kMaxOnsets;
        if (onsetCount_ < kMaxOnsets)
            ++onsetCount_;
        if (onsetCount_ >= 4)
            estimateBpm();
    }

    sampleCounter_ += static_cast<std::uint64_t>(frames);
}

void AudioInputBpmDetector::estimateBpm() noexcept
{
    // Histogram over integer BPM candidates [40..220] from recent onset intervals.
    constexpr int kBins = 181; // 40..220 inclusive
    std::array<float, kBins> scores{};

    const int n = onsetCount_;
    for (int i = 0; i < n; ++i)
    {
        const int idxA = (onsetHead_ - 1 - i + kMaxOnsets) % kMaxOnsets;
        const std::uint64_t tA = onsets_[static_cast<std::size_t>(idxA)];
        for (int j = i + 1; j < n && j <= i + 4; ++j)
        {
            const int idxB = (onsetHead_ - 1 - j + kMaxOnsets) % kMaxOnsets;
            const std::uint64_t tB = onsets_[static_cast<std::size_t>(idxB)];
            if (tA <= tB)
                continue;
            const double dt = static_cast<double>(tA - tB) / fs_;
            if (dt <= 0.0)
                continue;
            double cand = 60.0 / dt;
            // Fold octaves into [80..160] preference band (or [40..220] valid range).
            while (cand < 70.0)
                cand *= 2.0;
            while (cand > 175.0)
                cand *= 0.5;
            if (cand >= kMinBpm && cand <= kMaxBpm)
            {
                const int bin = std::clamp(static_cast<int>(std::llround(cand - kMinBpm)), 0, kBins - 1);
                scores[static_cast<std::size_t>(bin)] += 1.0f;
                if (bin > 0)
                    scores[static_cast<std::size_t>(bin - 1)] += 0.4f;
                if (bin + 1 < kBins)
                    scores[static_cast<std::size_t>(bin + 1)] += 0.4f;
            }
        }
    }

    int bestBin = 0;
    float bestScore = 0.0f;
    float total = 0.0f;
    for (int b = 0; b < kBins; ++b)
    {
        const float s = scores[static_cast<std::size_t>(b)];
        total += s;
        if (s > bestScore)
        {
            bestScore = s;
            bestBin = b;
        }
    }

    if (total > 0.0f && bestScore > 0.0f)
    {
        bpm_.store(static_cast<float>(kMinBpm + bestBin), std::memory_order_relaxed);
        confidence_.store(std::clamp(bestScore / std::max(1.0f, total * 0.35f), 0.0f, 1.0f), std::memory_order_relaxed);
    }
}
} // namespace engine::transport
