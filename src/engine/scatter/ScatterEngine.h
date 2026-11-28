// Scatter Performance Engine (ADR-024 §3.3.F, INV-LTG-02).
//
// Invariants:
//   - Pre-allocated 2-bar stereo ring buffer <= 1.75 MiB (<= 229,376 stereo f32 frames = 1,835,008 bytes) in
//     prepare(), zero RT heap allocation (rt-lint.py = 0).
//   - 16 phase-locked rhythmic/temporal patterns (Stutter, Reverse, Shuffle, Gate, Pitch/Tape, Granular Freeze).
//   - Phase-locked return: releasing Scatter crossfades (2 ms) back to the continuous absolute bar/beat stream
//     with zero phase drift.
#pragma once

#include "engine/EngineApi.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace engine::scatter
{
enum class ScatterPattern : std::uint8_t
{
    Stutter8th = 0,
    Stutter16th,
    Stutter32nd,
    Triplet16,
    Reverse8th,
    Reverse16th,
    ShuffleFwdBack,
    GateChop,
    TapeStop,
    PitchUp,
    PitchDown,
    GranularFreeze,
    RollAccel,
    SwingStutter,
    HalfTime,
    DoubleTime,
    Count
};

class ScatterEngine
{
public:
    static constexpr std::size_t kMaxRingBytes = 1835008u; // exact 1.75 MiB ceiling (1.75 * 1024 * 1024)
    static constexpr int kMaxRingFrames = static_cast<int>(kMaxRingBytes / (2u * sizeof(float))); // 229,376 frames

    void prepare(double sampleRate, int maxBlock = kBlockFrames) noexcept;
    void reset() noexcept;

    void setPattern(ScatterPattern p) noexcept { pattern_ = p; }
    void setPad(int pad0to15, bool pressed, bool hold = false) noexcept;
    void setDepth(float depth01) noexcept;
    void setTempo(double bpm) noexcept;

    // Processes `frames` stereo samples in-place, maintaining phase-locked continuous capture in background.
    void process(float* l, float* r, int frames, double bpm, bool playing) noexcept;

    bool active() const noexcept { return active_ || crossfadeLeft_ > 0; }
    bool engaged() const noexcept { return active_; }
    int ringFrames() const noexcept { return ringFrames_; }
    std::size_t ringBytes() const noexcept { return (ringL_.size() + ringR_.size()) * sizeof(float); }
    std::uint64_t absoluteFrame() const noexcept { return absFrame_; }
    ScatterPattern pattern() const noexcept { return pattern_; }

private:
    int sliceLengthSamples(double bpm) const noexcept;

    double fs_ = 44100.0;
    double bpm_ = 120.0;
    int ringFrames_ = kMaxRingFrames;
    std::vector<float> ringL_{};
    std::vector<float> ringR_{};
    int writePos_ = 0;
    std::uint64_t absFrame_ = 0;

    ScatterPattern pattern_ = ScatterPattern::Stutter16th;
    float depth_ = 1.0f;
    bool active_ = false;
    bool hold_ = false;
    std::uint64_t triggerFrame_ = 0;
    double playCursor_ = 0.0;
    int fadeTotal_ = 88;
    int crossfadeLeft_ = 0;
};
} // namespace engine::scatter
