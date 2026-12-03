#include "engine/mod/MotionPlayer.h"

#include "model/MusicTime.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace engine::mod
{
namespace
{
// The set and its storage in one allocation owner (message thread only).
struct OwnedMotion final : MotionSet // rt-ok: built and destroyed on the message thread
{
    std::vector<MotionLaneData> laneStore;              // rt-ok: message thread
    std::vector<std::vector<MotionPoint>> pointStore;   // rt-ok: message thread
};
} // namespace

const MotionSet* buildMotion(const model::Scene& scene, int pattern) // rt-ok: message thread
{
    const int pi = pattern & (base::kPatterns - 1);
    auto set = std::make_unique<OwnedMotion>(); // rt-ok: message thread
    set->length = std::clamp(scene.patterns[static_cast<std::size_t>(pi)].length, base::kMinPatternSteps,
                             base::kStepsPerPattern);
    for (int t = 0; t < kTracks; ++t)
        for (const auto& lane : scene.tracks[static_cast<std::size_t>(t)].motion)
        {
            if (lane.pattern != pi || lane.points.empty())
                continue;
            const params::ParamSpec* spec = params::find(lane.param);
            if (spec == nullptr)
                continue; // a key this build does not know: kept in the model, not played
            std::vector<MotionPoint> pts; // rt-ok: message thread
            pts.reserve(lane.points.size()); // rt-ok: message thread
            for (const auto& p : lane.points)
                if (std::isfinite(p.position) && std::isfinite(p.value))
                    pts.push_back({static_cast<float>(p.position), static_cast<float>(spec->normalised(spec->clamp(p.value)))}); // rt-ok: message thread
            if (pts.empty())
                continue;
            std::stable_sort(pts.begin(), pts.end(), [](const MotionPoint& a, const MotionPoint& b) { return a.step < b.step; });
            MotionLaneData d;
            d.track = static_cast<std::uint8_t>(t);
            d.dest = spec->id;
            d.stepped = spec->type == params::ParamType::Enum || spec->type == params::ParamType::Bool;
            set->pointStore.push_back(std::move(pts)); // rt-ok: message thread
            d.points = set->pointStore.back();
            set->laneStore.push_back(d); // rt-ok: message thread
        }
    if (set->laneStore.empty())
        return nullptr;
    // pointStore's inner vectors never move their buffers once filled (moved, not copied): the spans stay valid.
    set->lanes = set->laneStore;
    return set.release();
}

void destroyMotion(const MotionSet* set) noexcept
{
    delete static_cast<const OwnedMotion*>(set); // rt-ok: message thread
}

float motionValueAt(const MotionLaneData& lane, double step) noexcept
{
    const auto& pts = lane.points;
    if (pts.empty())
        return 0.0f;
    const auto s = static_cast<float>(step);
    if (s <= pts.front().step)
        return pts.front().value01;
    if (s >= pts.back().step)
        return pts.back().value01;
    // The last point at or before s (binary search over a sorted, fixed span).
    std::size_t lo = 0, hi = pts.size() - 1;
    while (hi - lo > 1)
    {
        const std::size_t mid = (lo + hi) / 2;
        (pts[mid].step <= s ? lo : hi) = mid;
    }
    const MotionPoint& a = pts[lo];
    const MotionPoint& b = pts[hi];
    if (lane.stepped || b.step <= a.step)
        return a.value01;
    const float f = (s - a.step) / (b.step - a.step);
    return a.value01 + (b.value01 - a.value01) * f;
}

void MotionPlayer::releaseAll(ModMatrix& matrix) noexcept
{
    for (int i = 0; i < count_; ++i)
        matrix.clear(pub_[static_cast<std::size_t>(i)].track, pub_[static_cast<std::size_t>(i)].dest, ModSource::Motion);
    count_ = 0;
}

void MotionPlayer::process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ModMatrix& matrix) noexcept
{
    const MotionSet* set = ctx.playing && ! timing.preCount ? installed(timing.scene, timing.pattern) : nullptr;
    if (set == nullptr)
    {
        if (count_ > 0)
            releaseAll(matrix);
        return;
    }
    int n = 0;
    const double len = set->length > 0 ? set->length : 1;
    double steps = (ctx.ppqStart - timing.patternStartPpq) / model::musictime::kQuartersPerStep;
    steps = std::fmod(steps, len);
    if (steps < 0.0)
        steps += len;
    playhead_ = steps;
    for (const auto& lane : set->lanes)
    {
        if (n == kMaxPublished)
            break;
        if (matrix.set(lane.track, lane.dest, ModSource::Motion, ModKind::Override, motionValueAt(lane, steps)))
            next_[static_cast<std::size_t>(n++)] = {lane.track, lane.dest};
        else
            ++refused_;
    }
    // Released: what was published last block and is not any more.
    for (int i = 0; i < count_; ++i)
    {
        const Published& p = pub_[static_cast<std::size_t>(i)];
        bool kept = false;
        for (int j = 0; j < n && ! kept; ++j)
            kept = next_[static_cast<std::size_t>(j)].track == p.track && next_[static_cast<std::size_t>(j)].dest == p.dest;
        if (! kept)
            matrix.clear(p.track, p.dest, ModSource::Motion);
    }
    std::copy_n(next_.begin(), n, pub_.begin());
    count_ = n;
}
} // namespace engine::mod
