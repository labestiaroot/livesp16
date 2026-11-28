// Real-time BPM detector consuming AudioIO::in channels 0/1 (IC5203 AK5386VT Line In, RED-03, WF-02).
//
// Invariants:
//   - Zero heap allocation in RT (fixed-size onset ring, rt-lint.py = 0).
//   - Signal threshold -45 dBFS (0.0056234f): reports signalPresent() == false below threshold ("NO SIGNAL").
//   - Clamped BPM range [40.0 .. 220.0] using onset flux + inter-onset interval histogram.
#pragma once

#include "engine/EngineApi.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace engine::transport
{
class AudioInputBpmDetector
{
public:
    static constexpr float kSignalThreshold = 0.005623413f; // -45 dBFS
    static constexpr double kMinBpm = 40.0;
    static constexpr double kMaxBpm = 220.0;
    static constexpr int kMaxOnsets = 32;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // Audio thread: feeds planar stereo Line In (ch 0/1) for `frames` samples.
    void process(const float* inL, const float* inR, int frames = kBlockFrames) noexcept;

    // Lock-free readers (UI / app / tests).
    float bpm() const noexcept { return bpm_.load(std::memory_order_relaxed); }
    float confidence() const noexcept { return confidence_.load(std::memory_order_relaxed); }
    bool signalPresent() const noexcept { return signalPresent_.load(std::memory_order_relaxed); }
    bool hasLock() const noexcept { return signalPresent() && confidence() >= 0.35f; }
    float peakLevel() const noexcept { return peak_.load(std::memory_order_relaxed); }

private:
    void estimateBpm() noexcept;

    double fs_ = 44100.0;
    std::uint64_t sampleCounter_ = 0;
    std::uint64_t lastSignalSample_ = 0;
    std::uint64_t lastOnsetSample_ = 0;

    float fastEnv_ = 0.0f;
    float slowEnv_ = 0.0f;
    std::array<std::uint64_t, kMaxOnsets> onsets_{};
    int onsetHead_ = 0;
    int onsetCount_ = 0;

    std::atomic<float> bpm_{0.0f};
    std::atomic<float> confidence_{0.0f};
    std::atomic<bool> signalPresent_{false};
    std::atomic<float> peak_{0.0f};
};
} // namespace engine::transport
