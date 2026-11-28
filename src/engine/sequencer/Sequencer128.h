// Standalone MC-707 128-step sequencer, 8x Motion Designer, Trig Conditions, Ratchets & Split 8+8 Clip Matrix.
//
// Real-time safe (tools/rt-lint.py = 0): fixed-size arrays, deterministic xorshift32 PRNG (no Math.random()/rand()),
// boundary-validated indices/ranges (INV-LTG-03).
#pragma once

#include "core/params/ParamId.h"
#include "engine/EngineApi.h"
#include "engine/trigger/TriggerEvent.h"

#include <array>
#include <cstdint>

namespace engine::sequencer
{
constexpr int kMaxSteps128 = 128;
constexpr int kMotionLanes = 8;
constexpr int kMaxClipsPerTrack = 16;
constexpr int kSplitGroupSize = 8;

enum class StepDirection : std::uint8_t
{
    Forward = 0,
    Reverse,
    Pendulum,
    Random
};

enum class TrigCondition : std::uint8_t
{
    Always = 0,
    Probability, // 1..100%
    CycleAofB,   // fires on cycle A of every B passes (1..8 : 1..8)
    Fill,        // fires only when fillActive == true
    NotFill,     // fires only when fillActive == false
    First,       // fires only on pass == 0
    NotFirst,    // fires on pass > 0
    Pre,         // fires if previous step fired
    NotPre       // fires if previous step did not fire
};

enum class MotionInterp : std::uint8_t
{
    StepSnap = 0,
    LinearSlide
};

struct Step128
{
    std::uint8_t velocity = 0; // 0 = empty, 1..127 = trigger
    trigger::TriggerKind kind = trigger::TriggerKind::Full;
    std::int8_t microTiming = 0;      // -23..+23 ticks @ 96 PPQN
    std::uint8_t ratchetCount = 1;    // 1..16
    std::int8_t ratchetPitchStep = 0; // semitones per ratchet
    TrigCondition condition = TrigCondition::Always;
    std::uint8_t probability = 100; // 1..100
    std::uint8_t cycleA = 1;        // 1..8
    std::uint8_t cycleB = 1;        // 1..8
    std::int8_t noteSemitones = 0;
};

struct MotionLane128
{
    core::ParamId targetParam{};
    MotionInterp interp = MotionInterp::StepSnap;
    bool enabled = false;
    std::array<float, kMaxSteps128> values{}; // normalised 0..1
    std::array<bool, kMaxSteps128> active{};
};

struct TrackPattern128
{
    std::uint8_t length = 64; // 1..128
    float clockScale = 1.0f;  // 0.125..4.0
    StepDirection direction = StepDirection::Forward;
    std::array<Step128, kMaxSteps128> steps{};
    std::array<MotionLane128, kMotionLanes> motion{};
};

struct Sequencer128Event
{
    std::uint8_t track = 0;
    std::uint8_t step = 0;
    std::uint8_t frame = 0;
    std::uint8_t velocity = 100;
    trigger::TriggerKind kind = trigger::TriggerKind::Full;
    std::int8_t semitones = 0;
    bool isRatchet = false;
};

struct MotionOutput
{
    core::ParamId param{};
    std::uint8_t track = 0;
    float value01 = 0.0f;
};

// Split 8+8 Polyphonic Clip Matrix (ADR-024 §3.3.A).
enum class MatrixMode : std::uint8_t
{
    Exclusive = 0,
    Split8x8
};
enum class LaunchQuantize : std::uint8_t
{
    Free = 0,
    Step16,
    Beat,
    Bar,
    Bar2,
    Bar4
};
enum class FollowAction : std::uint8_t
{
    None = 0,
    Stop,
    PlayAgain,
    Next,
    Previous,
    First,
    Last
};

struct ClipSlotState
{
    bool populated = false;
    bool playing = false;
    bool queued = false;
    bool legato = false;
    std::uint8_t group = 0; // 0 = Group A (slots 0..7), 1 = Group B (slots 8..15)
    std::uint8_t followAfterCycles = 1;
    FollowAction followAction = FollowAction::None;
    LaunchQuantize quantize = LaunchQuantize::Bar;
    double phasePpq = 0.0;
};

class ClipMatrix
{
public:
    void prepare() noexcept;
    void setMode(MatrixMode mode) noexcept { mode_ = mode; }
    MatrixMode mode() const noexcept { return mode_; }

    void configureClip(int track, int slot, const ClipSlotState& state) noexcept;
    bool launchClip(int track, int slot, double currentPpq) noexcept;
    void stopClip(int track, int slot) noexcept;
    void advance(double ppqStart, double ppqEnd) noexcept;

    int activeCount(int track) const noexcept;
    bool isPlaying(int track, int slot) const noexcept;
    const ClipSlotState& clip(int track, int slot) const noexcept
    {
        return clips_[static_cast<std::size_t>(track & 15)][static_cast<std::size_t>(slot & 15)];
    }

private:
    static double quantizeGrid(LaunchQuantize q) noexcept;

    MatrixMode mode_ = MatrixMode::Exclusive;
    std::array<std::array<ClipSlotState, kMaxClipsPerTrack>, kTracks> clips_{};
    std::array<std::array<double, kMaxClipsPerTrack>, kTracks> launchAtPpq_{};
};

class Sequencer128
{
public:
    static constexpr int kMaxEventsPerBlock = 64;
    static constexpr int kMaxMotionPerBlock = 64;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    // Boundary-validated setters (INV-LTG-03: reject NaN/out-of-range safely).
    bool setTrackLength(int track, int length) noexcept;
    bool setClockScale(int track, float scale) noexcept;
    void setDirection(int track, StepDirection dir) noexcept;
    bool setStep(int track, int step, const Step128& s) noexcept;
    bool setMotionLane(int track, int lane, const MotionLane128& m) noexcept;
    void setFillActive(bool active) noexcept { fillActive_ = active; }

    // Euclidean generator (Bjorklund pattern into track steps 0..steps-1, zero allocation).
    bool generateEuclidean(int track, int pulses, int steps, int rotation = 0, std::uint8_t velocity = 100) noexcept;

    void process(double ppqStart, double ppqEnd, double bpm, bool playing) noexcept;

    int eventCount() const noexcept { return numEvents_; }
    const Sequencer128Event& event(int i) const noexcept { return events_[static_cast<std::size_t>(i)]; }
    int motionCount() const noexcept { return numMotion_; }
    const MotionOutput& motion(int i) const noexcept { return motionOut_[static_cast<std::size_t>(i)]; }
    int currentStep(int track) const noexcept { return stepCursor_[static_cast<std::size_t>(track & 15)]; }
    const TrackPattern128& track(int t) const noexcept { return tracks_[static_cast<std::size_t>(t & 15)]; }

    ClipMatrix& matrix() noexcept { return matrix_; }
    const ClipMatrix& matrix() const noexcept { return matrix_; }

private:
    bool evaluateCondition(const Step128& s, int track, long long pass) noexcept;
    int nextDirectionalStep(int track, int length) noexcept;

    double fs_ = 44100.0;
    bool fillActive_ = false;
    std::array<TrackPattern128, kTracks> tracks_{};
    std::array<double, kTracks> phasePpq_{};
    std::array<int, kTracks> stepCursor_{};
    std::array<int, kTracks> stepDirSign_{};
    std::array<bool, kTracks> prevStepFired_{};
    std::array<long long, kTracks> passCount_{};
    std::array<Sequencer128Event, kMaxEventsPerBlock> events_{};
    int numEvents_ = 0;
    std::array<MotionOutput, kMaxMotionPerBlock> motionOut_{};
    int numMotion_ = 0;
    std::uint32_t prng_ = 0xA5A55A5Au;
    ClipMatrix matrix_;
};
} // namespace engine::sequencer
