// Track Machine #0: Nested Multi-Cell Kit & Drum Rack (16 Pads x 4 Banks = 64 Sub-Cells).
//
// Invariants (ADR-024, INV-LTG-05, INV-LTG-09):
//   - Pre-allocated VoicePool48 (48 global voices, 0 RT heap allocation, rt-lint.py = 0).
//   - Idle-Sleep <= -90 dBFS (0% CPU for silent sub-cells).
//   - Independent 1..128 step lanes per sub-cell with deterministic xorshift32 trig probability.
//   - Per-Cell Output Override with strict PFL Cue vs MAIN/OUT isolation (INV-LTG-05).
//   - Rejects heavy machines (#0, #3, #4, #5-poly) via DspBudgetGovernor (ERR_CELL_MACHINE_EXCEEDS_DSP_BUDGET).
#pragma once

#include "engine/DspBudgetGovernor.h"
#include "engine/EngineApi.h"
#include "engine/rack/VoicePool48.h"
#include "engine/stages/BlockBuffers.h"

#include <array>
#include <cstdint>

namespace engine::rack
{
constexpr int kPadsPerBank = 16;
constexpr int kBanks = 4;
constexpr int kCells = kPadsPerBank * kBanks; // 64 sub-cells
constexpr int kMaxCellSteps = 128;

enum class CellEngineKind : std::uint8_t
{
    Empty = 0,
    CellSampler,
    CellDrumSynth,
    CellMidiLane
};

enum class CellOutputTarget : std::uint8_t
{
    RackSubMix = 0,
    Main,
    Out34,
    Out56,
    Out78,
    FilterSend,
    PflCue
};

struct CellMidiOutEvent
{
    std::uint8_t cell = 0;
    std::uint8_t channel = 1;
    std::uint8_t note = 36;
    std::uint8_t velocity = 100;
};

struct NestedCellConfig
{
    CellEngineKind kind = CellEngineKind::Empty;
    SynthKind synth = SynthKind::None;
    VoicePriority priority = VoicePriority::Perc;
    CellOutputTarget outputOverride = CellOutputTarget::RackSubMix;
    std::uint8_t chokeGroup = 0; // 0 = none, 1..16
    bool muted = false;
    bool solo = false;
    bool pflCue = false; // INV-LTG-05: when true, routes to PFL Cue only unless cueAlsoMain is requested
    float gain = 1.0f;
    float pan = 0.0f;
    float pitchSemitones = 0.0f;
    float cutoffHz = 20000.0f;
    float resonance = 0.0f;
    float attackMs = 0.0f;
    float holdMs = 0.0f;
    float releaseMs = 120.0f;
    bool reverse = false;
    std::int64_t startFrame = 0;
    std::int64_t endFrame = 0;
    std::uint8_t midiChannel = 1;
    std::uint8_t midiNote = 36;
    std::uint8_t stepLength = 16;                              // 1..128 independent per-cell lane
    float clockScale = 1.0f;                                   // 0.25..4.0
    std::array<std::uint8_t, kMaxCellSteps> stepVelocity{};    // 0 = empty, 1..127 = velocity
    std::array<std::uint8_t, kMaxCellSteps> stepProbability{}; // 0 = 100% default, else 1..100
};

struct RackRenderOutputs
{
    stages::StereoBlock rackSubMix{};
    stages::StereoBlock main{};
    stages::StereoBlock out34{};
    stages::StereoBlock out56{};
    stages::StereoBlock out78{};
    stages::StereoBlock filterSend{};
    stages::StereoBlock pflCue{};
    std::uint8_t activeMask = 0; // bits: 0=subMix, 1=main, 2=out34, 3=out56, 4=out78, 5=filterSend, 6=pflCue

    void clear() noexcept
    {
        rackSubMix.clear();
        main.clear();
        out34.clear();
        out56.clear();
        out78.clear();
        filterSend.clear();
        pflCue.clear();
        activeMask = 0;
    }
};

class NestedRackEngine
{
public:
    NestedRackEngine() = default;
    NestedRackEngine(const NestedRackEngine&) = delete;
    NestedRackEngine& operator=(const NestedRackEngine&) = delete;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // Pre-swap / configuration guard (INV-LTG-09).
    DspBudgetError setCellMachine(int cell, TrackMachine machine, bool isPolyphonicPlugin = false,
                                  PluginCpuTier tier = PluginCpuTier::S, bool allowInRack64 = true) noexcept;
    void setCellConfig(int cell, const NestedCellConfig& cfg) noexcept;
    void setCellSample(int cell, const core::audio::SampleBuffer* sample) noexcept;
    const NestedCellConfig& cellConfig(int cell) const noexcept { return cells_[static_cast<std::size_t>(cell & 63)]; }

    // Audio thread: triggers & per-cell 1..128 step lanes.
    void triggerCell(int cell, std::uint8_t velocity) noexcept;
    void advanceSequencer(double ppqStart, double ppqEnd, bool playing) noexcept;
    void render(RackRenderOutputs& out, int frames = kBlockFrames) noexcept;

    // Inspection (RT / tests).
    int activeVoices() const noexcept { return pool_.activeCount(); }
    std::uint64_t activeCellMask() const noexcept { return pool_.activeCellMask(); }
    int activeCellCount() const noexcept;
    std::uint8_t currentStep(int cell) const noexcept { return stepPos_[static_cast<std::size_t>(cell & 63)]; }
    int pendingMidiCount() const noexcept { return midiCount_; }
    const CellMidiOutEvent& pendingMidi(int i) const noexcept { return midiEvents_[static_cast<std::size_t>(i)]; }
    const VoicePool48& voicePool() const noexcept { return pool_; }

private:
    bool cellAudible(int cell) const noexcept;
    stages::StereoBlock& targetBuffer(int cell, RackRenderOutputs& out, int& bitOut) const noexcept;

    double fs_ = 44100.0;
    VoicePool48 pool_;
    std::array<NestedCellConfig, kCells> cells_{};
    std::array<const core::audio::SampleBuffer*, kCells> samples_{};
    std::array<double, kCells> stepPhasePpq_{};
    std::array<std::uint8_t, kCells> stepPos_{};
    std::array<CellMidiOutEvent, 32> midiEvents_{};
    int midiCount_ = 0;
    std::uint32_t prng_ = 0x9E3779B9u;
};
} // namespace engine::rack
