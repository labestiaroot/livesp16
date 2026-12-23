// The motion lanes in the engine (freesp16 extra, plan §5.5): recorded parameter automation of a pattern played back
// as ModMatrix Overrides (ModSource::Motion), on the same ParamId space as the LFOs and the strip.
//
//   data       model::Track::motion — lanes {param key, pattern, points (position in steps, native value)} — are
//              compiled off the audio thread (buildMotion) into one immutable MotionSet per (scene, pattern): every
//              lane of the pattern with a known key, its points sorted by position and normalised to the ParamSpec
//              range. The engine installs it like a PatternData (swap protocol: the old one retired after ≥ 2 blocks).
//   playback   at each block start while the transport plays: the playhead in steps of the current pattern
//              ((p0 − timing.patternStartPpq) / 0.25, wrapped to the pattern's length) evaluates every lane — linear
//              between points (our choice), held before the first and after the last point; Enum / Bool destinations
//              step (no interpolation). Block rate, like the LFO; the destination ramps where it is continuous.
//   priority   Motion Overrides sit under the strip's (ModSource order): touching the strip beats the recording.
//   release    transport stopped or paused, another pattern or scene, a lane removed: its contribution is cleared
//              and the destination returns to its stored or locked value (our choice: motion plays only while the
//              pattern runs).
//
// Real-time: process() reads the installed set and a fixed table of what it published; nothing allocates.
#pragma once

#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/mod/ModMatrix.h"
#include "model/Scene.h"
#include "model/TrackLoop.h"

#include <array>
#include <cstdint>
#include <span>

namespace engine::mod
{
struct MotionPoint
{
    float step = 0.0f;    // steps from the pattern start
    float value01 = 0.0f; // normalised to the destination's range
};
struct MotionLaneData
{
    std::uint8_t track = 0;
    params::ParamId dest = kNoDest;
    bool stepped = false; // Enum / Bool destinations: no interpolation
    std::span<const MotionPoint> points;
};
struct MotionSet
{
    int length = 16; // lint-ok: the pattern's steps (model::Pattern::length)
    std::uint16_t ownGridMask = 0;
    std::array<model::trackloop::Grid, kTracks> grids{};
    std::span<const MotionLaneData> lanes;
};

// Message thread: the set of `pattern` in `scene` (null when it has no playable lane); destroyMotion frees it.
const MotionSet* buildMotion(const model::Scene& scene, int pattern);
void destroyMotion(const MotionSet* set) noexcept;
// A lane's value at `step` (exposed for the tests and the MOTION screen's preview).
float motionValueAt(const MotionLaneData& lane, double step) noexcept;

class MotionPlayer
{
public:
    static constexpr int kMaxPublished = kTracks * kModDestsPerTrack;

    // ---- audio thread ----
    void install(int scene, int pattern, const MotionSet* set) noexcept
    {
        sets_[static_cast<std::size_t>(scene & (kScenes - 1))]
             [static_cast<std::size_t>(pattern & (base::kPatterns - 1))] = set;
    }
    const MotionSet* installed(int scene, int pattern) const noexcept
    {
        return sets_[static_cast<std::size_t>(scene & (kScenes - 1))]
                    [static_cast<std::size_t>(pattern & (base::kPatterns - 1))];
    }
    // Before ModMatrix::applyBlock.
    void process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ModMatrix& matrix,
                 const double* trackOriginsPpq = nullptr) noexcept;
    void releaseAll(ModMatrix& matrix) noexcept;

    // ---- inspection ----
    int published() const noexcept { return count_; }
    double playheadSteps() const noexcept { return playhead_; }
    std::uint64_t refused() const noexcept { return refused_; }

private:
    struct Published
    {
        std::uint8_t track = 0;
        params::ParamId dest = kNoDest;
    };
    std::array<std::array<const MotionSet*, base::kPatterns>, kScenes> sets_{};
    std::array<Published, kMaxPublished> pub_{};
    std::array<Published, kMaxPublished> next_{};
    int count_ = 0;
    double playhead_ = 0.0;
    std::uint64_t refused_ = 0;
};
} // namespace engine::mod
