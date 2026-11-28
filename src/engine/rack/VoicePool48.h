// Global pre-allocated 48-voice pool for Track Machine #0 (NestedRack64) (INV-LTG-09).
//
// Invariants:
//   - Zero heap allocation in RT (48 fixed-size voices, rt-lint.py = 0).
//   - Priority-aware voice stealing protects Kick/Sub voices from lower-priority percussion/cymbals.
//   - Idle-Sleep: voices whose envelope and block peak drop <= -90 dBFS transition immediately to Idle (0% CPU).
#pragma once

#include "core/audio/SampleBuffer.h"
#include "engine/EngineApi.h"

#include <array>
#include <cstdint>

namespace engine::rack
{
constexpr int kPoolVoices = 48;
constexpr float kIdleSleepLinear = 3.16227766e-5f; // -90 dBFS

enum class VoicePriority : std::uint8_t
{
    KickSub = 0, // protected from lower-priority voice stealing
    SnareBass = 1,
    Perc = 2,
    CymbalTail = 3 // stolen first
};

enum class SynthKind : std::uint8_t
{
    None = 0,
    Kick808,
    Kick909,
    Snare,
    Clap,
    Hat,
    FmPerc
};

struct VoiceTrigger
{
    std::uint8_t cell = 0;
    std::uint8_t velocity = 100; // 1..127
    std::uint8_t chokeGroup = 0; // 0 = none, 1..16
    VoicePriority priority = VoicePriority::Perc;
    SynthKind synth = SynthKind::None;
    const core::audio::SampleBuffer* sample = nullptr;
    float gain = 1.0f;
    float pan = 0.0f; // -1..+1
    float pitchSemitones = 0.0f;
    float cutoffHz = 20000.0f;
    float resonance = 0.0f;
    float attackMs = 0.0f;
    float holdMs = 0.0f;
    float releaseMs = 120.0f;
    bool reverse = false;
    std::int64_t startFrame = 0;
    std::int64_t endFrame = 0; // 0 = whole sample
};

class PoolVoice
{
public:
    PoolVoice() = default;
    ~PoolVoice();
    PoolVoice(const PoolVoice&) = delete;
    PoolVoice& operator=(const PoolVoice&) = delete;

    void prepare(double sampleRate) noexcept;
    void trigger(const VoiceTrigger& t, std::uint64_t ageOrder) noexcept;
    void choke() noexcept;
    void killImmediate() noexcept;

    // Adds this voice's rendered stereo output into dstL/dstR. Returns false if Idle-Sleeping (0 CPU cost).
    bool render(float* dstL, float* dstR, int frames) noexcept;

    bool active() const noexcept { return active_; }
    std::uint8_t cell() const noexcept { return cell_; }
    std::uint8_t chokeGroup() const noexcept { return chokeGroup_; }
    VoicePriority priority() const noexcept { return priority_; }
    float envelopeLevel() const noexcept { return env_; }
    std::uint64_t ageOrder() const noexcept { return age_; }

private:
    enum class EnvStage : std::uint8_t
    {
        Idle,
        Attack,
        Hold,
        Release,
        ChokeFade
    };

    void enterIdleSleep() noexcept;
    void setSample(const core::audio::SampleBuffer* s) noexcept;
    float nextSynthSample() noexcept;

    double fs_ = 44100.0;
    bool active_ = false;
    std::uint8_t cell_ = 0;
    std::uint8_t chokeGroup_ = 0;
    VoicePriority priority_ = VoicePriority::Perc;
    SynthKind synth_ = SynthKind::None;
    const core::audio::SampleBuffer* sample_ = nullptr;

    EnvStage stage_ = EnvStage::Idle;
    float env_ = 0.0f;
    float attackStep_ = 1.0f;
    float releaseCoeff_ = 0.999f;
    float chokeStep_ = 1.0f / 88.0f;
    int holdLeft_ = 0;

    float gainL_ = 1.0f;
    float gainR_ = 1.0f;
    double pos_ = 0.0;
    double step_ = 1.0;
    double startPos_ = 0.0;
    double endPos_ = 0.0;
    bool reverse_ = false;

    // Lightweight TPT 1-pole LP filter state (zero denormals under FTZ).
    bool filterOn_ = false;
    float filterG_ = 1.0f;
    float filterS_[2]{};

    // Lightweight algorithmic drum synth state.
    float phase_ = 0.0f;
    float modPhase_ = 0.0f;
    float pitchEnv_ = 0.0f;
    std::uint32_t rng_ = 0x12345678u;

    std::uint64_t age_ = 0;
};

class VoicePool48
{
public:
    VoicePool48() = default;
    VoicePool48(const VoicePool48&) = delete;
    VoicePool48& operator=(const VoicePool48&) = delete;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // Allocates a voice from the 48-voice pool (chokes matching group first; steals lowest-priority non-KickSub).
    // Returns voice index [0..47], or -1 if refused to protect higher-priority voices.
    int trigger(const VoiceTrigger& t) noexcept;
    void chokeGroup(std::uint8_t group) noexcept;
    void chokeCell(std::uint8_t cell) noexcept;

    // Renders a single voice (used by NestedRackEngine per cell output bus) or all voices.
    bool renderVoice(int index, float* dstL, float* dstR, int frames) noexcept;

    const PoolVoice& voice(int index) const noexcept { return voices_[static_cast<std::size_t>(index)]; }
    int activeCount() const noexcept;
    std::uint64_t activeCellMask() const noexcept
    {
        std::uint64_t mask = 0;
        for (const auto& v : voices_)
            if (v.active())
                mask |= std::uint64_t{1} << (v.cell() & 63);
        return mask;
    }
    std::uint64_t stealCount() const noexcept { return steals_; }
    std::uint64_t idleSleepTransitions() const noexcept { return idleSleeps_; }

private:
    std::array<PoolVoice, kPoolVoices> voices_{};
    std::uint64_t nextAge_ = 1;
    std::uint64_t steals_ = 0;
    std::uint64_t idleSleeps_ = 0;
};
} // namespace engine::rack
