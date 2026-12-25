#include "engine/mod/MotionPlayer.h"

#include "engine/fx/FxSlotBank.h"
#include "model/MusicTime.h"

#include <algorithm>
#include <memory>
#include <vector>

namespace engine::mod
{
namespace
{
constexpr bool isFiniteD(double x) noexcept
{
    return (x - x) == 0.0;
}

double wrapPatternSteps(double ppqStart, double patternStartPpq, int setLength) noexcept
{
    const double len = setLength > 0 ? static_cast<double>(setLength) : 1.0;
    const double rawSteps = (ppqStart - patternStartPpq) / model::musictime::kQuartersPerStep;
    double steps = rawSteps - static_cast<double>(model::trackloop::floorExact(rawSteps / len)) * len;
    if (steps < 0.0)
        steps += len;
    else if (steps >= len)
        steps = 0.0;
    return steps;
}

double evalLaneStep(const MotionSet& set, const MotionLaneData& lane, double ctxPpqStart, double sharedSteps,
                    double patternStartPpq, const double* trackOriginsPpq) noexcept
{
    double laneStep = sharedSteps;
    if (lane.track < kTracks && ((set.ownGridMask >> lane.track) & 1u) != 0)
    {
        const auto& g = set.grids[lane.track];
        const int gLen = g.len > 0 ? g.len : 1;
        const double stepPpq = g.stepPpq > 0.0 ? g.stepPpq : model::musictime::kQuartersPerStep;
        const double periodPpq = g.periodPpq > 0.0 ? g.periodPpq : static_cast<double>(gLen) * stepPpq;
        const int pts = g.pointsPerPeriod > 0 ? g.pointsPerPeriod : gLen;
        const double origin = trackOriginsPpq != nullptr ? trackOriginsPpq[lane.track] : patternStartPpq;
        const double relPpq = ctxPpqStart - origin;
        const std::int64_t cycle = model::trackloop::floorDivNear(relPpq, periodPpq);
        const double inCycle = relPpq - static_cast<double>(cycle) * periodPpq;
        double stepFloat = inCycle / stepPpq;
        if (stepFloat < 0.0)
            stepFloat = 0.0;
        else if (stepFloat >= static_cast<double>(pts))
            stepFloat = static_cast<double>(pts) - 1e-9;
        const std::int64_t localIdx = model::trackloop::floorExact(stepFloat);
        const double frac = stepFloat - static_cast<double>(localIdx);
        int wrapped = static_cast<int>(localIdx % static_cast<std::int64_t>(gLen));
        if (wrapped < 0)
            wrapped += gLen;
        laneStep = static_cast<double>(g.start + wrapped) + frac;
    }
    return laneStep;
}

// The set and its storage in one allocation owner (message thread only).
struct OwnedMotion final : MotionSet // rt-ok: built and destroyed on the message thread
{
    std::vector<MotionLaneData> laneStore;            // rt-ok: message thread
    std::vector<std::vector<MotionPoint>> pointStore; // rt-ok: message thread
};
} // namespace

const MotionSet* buildMotion(const model::Scene& scene, int pattern) // rt-ok: message thread
{
    const int pi = pattern & (base::kPatterns - 1);
    auto set = std::make_unique<OwnedMotion>(); // rt-ok: message thread
    const auto& pat = scene.patterns[static_cast<std::size_t>(pi)];
    set->length = std::clamp(pat.length, base::kMinPatternSteps, base::kStepsPerPattern);
    set->ownGridMask = 0;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        set->grids[ti] = model::trackloop::makeGrid(pat.trackLoops, t, set->length);
        if (set->grids[ti].isOwn)
            set->ownGridMask = static_cast<std::uint16_t>(set->ownGridMask | (1u << t));
    }
    for (int t = 0; t < kTracks; ++t)
        for (const auto& lane : scene.tracks[static_cast<std::size_t>(t)].motion)
        {
            if (lane.pattern != pi || lane.points.empty())
                continue;
            const params::ParamSpec* spec = params::find(lane.param);
            if (spec == nullptr)
                continue;                    // a key this build does not know: kept in the model, not played
            std::vector<MotionPoint> pts;    // rt-ok: message thread
            pts.reserve(lane.points.size()); // rt-ok: message thread
            for (const auto& p : lane.points)
                if (isFiniteD(p.position) && isFiniteD(p.value))
                {
                    const float norm = static_cast<float>(spec->normalised(spec->clamp(p.value)));
                    pts.push_back({static_cast<float>(p.position), norm}); // rt-ok: message thread
                }
            if (pts.empty())
                continue;
            std::stable_sort(pts.begin(), pts.end(),
                             [](const MotionPoint& a, const MotionPoint& b) { return a.step < b.step; });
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
        matrix.clear(pub_[static_cast<std::size_t>(i)].track, pub_[static_cast<std::size_t>(i)].dest,
                     ModSource::Motion);
    count_ = 0;
}

void MotionPlayer::process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ModMatrix& matrix,
                           const double* trackOriginsPpq) noexcept
{
    const MotionSet* set = ctx.playing && ! timing.preCount ? installed(timing.scene, timing.pattern) : nullptr;
    if (set == nullptr)
    {
        if (count_ > 0)
            releaseAll(matrix);
        return;
    }
    int n = 0;
    const double steps = wrapPatternSteps(ctx.ppqStart, timing.patternStartPpq, set->length);
    playhead_ = steps;
    for (const auto& lane : set->lanes)
    {
        if (n == kMaxPublished)
            break;
        const double laneStep = evalLaneStep(*set, lane, ctx.ppqStart, steps, timing.patternStartPpq, trackOriginsPpq);
        if (matrix.set(lane.track, lane.dest, ModSource::Motion, ModKind::Override, motionValueAt(lane, laneStep)))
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
            kept = next_[static_cast<std::size_t>(j)].track == p.track &&
                   next_[static_cast<std::size_t>(j)].dest == p.dest;
        if (! kept)
            matrix.clear(p.track, p.dest, ModSource::Motion);
    }
    std::copy_n(next_.begin(), n, pub_.begin());
    count_ = n;
}

void MotionPlayer::releaseBgEntry(int rack, const BgPublished& p, fxbank::FxSlotBank& fx, ParamStateSink& sink) noexcept
{
    const FxKnob knob = fxKnobOf(p.dest);
    if (knob.unit >= 0)
    {
        if (p.fxType >= 0)
        {
            if (knob.scope == FxKnobScope::Track)
                fx.setTrackModulation(rack, p.track, knob.unit, static_cast<int>(p.fxType), knob.k, 0.0f);
            else if (p.fxSlot >= 0)
                fx.setSlotModulation(static_cast<int>(p.fxSlot), static_cast<int>(p.fxType), knob.k, 0.0f);
        }
    }
    else
        sink.releaseRack(rack, p.track, p.dest);
}

void MotionPlayer::releaseBackgroundRack(int rack, fxbank::FxSlotBank& fx, ParamStateSink& sink) noexcept
{
    const int r = rack & (kScenes - 1);
    const auto ri = static_cast<std::size_t>(r);
    for (int i = 0; i < bgCount_[ri]; ++i)
        releaseBgEntry(r, bgPub_[ri][static_cast<std::size_t>(i)], fx, sink);
    bgCount_[ri] = 0;
    bgPublishedMask_ = static_cast<std::uint16_t>(bgPublishedMask_ & ~(1u << r));
}

void MotionPlayer::releaseAllBackground(fxbank::FxSlotBank& fx, ParamStateSink& sink) noexcept
{
    if (bgPublishedMask_ == 0)
        return;
    for (int r = 0; r < kScenes; ++r)
    {
        if (bgCount_[static_cast<std::size_t>(r)] > 0)
            releaseBackgroundRack(r, fx, sink);
    }
}

void MotionPlayer::releaseAll(ModMatrix& matrix, fxbank::FxSlotBank& fx, ParamStateSink& sink) noexcept
{
    releaseAll(matrix);
    releaseAllBackground(fx, sink);
}

void MotionPlayer::reset() noexcept
{
    count_ = 0;
    playhead_ = 0.0;
    refused_ = 0;
    pub_ = {};
    next_ = {};
    bgCount_.fill(0);
    bgPub_ = {};
    bgNext_ = {};
    bgPublishedMask_ = 0;
}

bool MotionPlayer::processBackgroundRacks(const BlockContext& ctx, const BlockBuffers::Timing& timing, int focusedRack,
                                          std::uint16_t emitMask, const std::array<std::uint8_t, kScenes>& rackPatterns,
                                          const std::array<const double*, kScenes>& rackOriginsPpq,
                                          fxbank::FxSlotBank& fx, ParamStateSink& sink,
                                          const std::array<double, kScenes>* rackPatternStartPpq) noexcept
{
    focusedRack &= (kScenes - 1);
    if (bgPublishedMask_ == 0 && (installedRacksMask_ & ~(1u << focusedRack)) == 0)
        return false;

    bool releasedFocused = false;
    if (bgCount_[static_cast<std::size_t>(focusedRack)] > 0)
    {
        releaseBackgroundRack(focusedRack, fx, sink);
        releasedFocused = true;
    }

    for (int r = 0; r < kScenes; ++r)
    {
        if (r == focusedRack)
            continue;
        const auto ri = static_cast<std::size_t>(r);
        const bool active = ctx.playing && ! timing.preCount && ((emitMask >> r) & 1u) != 0;
        const MotionSet* set = active ? installed(r, rackPatterns[ri]) : nullptr;
        if (set == nullptr)
        {
            if (bgCount_[ri] > 0)
                releaseBackgroundRack(r, fx, sink);
            continue;
        }
        const double patStart = rackPatternStartPpq != nullptr ? (*rackPatternStartPpq)[ri] : timing.patternStartPpq;
        const double sharedSteps = wrapPatternSteps(ctx.ppqStart, patStart, set->length);
        const double* origins = rackOriginsPpq[ri];
        int n = 0;
        for (const auto& lane : set->lanes)
        {
            if (lane.track >= kTracks || lane.dest >= kNoDest)
                continue;
            int existingIdx = -1;
            for (int j = 0; j < n; ++j)
            {
                if (bgNext_[static_cast<std::size_t>(j)].track == lane.track &&
                    bgNext_[static_cast<std::size_t>(j)].dest == lane.dest)
                {
                    existingIdx = j;
                    break;
                }
            }
            if (existingIdx < 0 && n == kMaxPublished)
            {
                ++refused_;
                continue;
            }
            const double laneStep = evalLaneStep(*set, lane, ctx.ppqStart, sharedSteps, patStart, origins);
            float val01 = motionValueAt(lane, laneStep);
            if (! (val01 == val01))
                val01 = 0.0f;
            const FxKnob knob = fxKnobOf(lane.dest);
            if (knob.unit >= 0)
            {
                if (knob.scope == FxKnobScope::Track)
                {
                    const int p = fx.insertSlotForRack(r, lane.track, knob.unit);
                    const int type = p >= 0 ? fx.physicalSlot(p).pending() : -1;
                    if (p < 0 || type < 0)
                        continue;
                    const BgPublished* prev = nullptr;
                    for (int j = 0; j < bgCount_[ri]; ++j)
                    {
                        const auto& e = bgPub_[ri][static_cast<std::size_t>(j)];
                        if (e.track == lane.track && e.dest == lane.dest)
                        {
                            prev = &e;
                            break;
                        }
                    }
                    if (prev != nullptr && prev->fxType >= 0 &&
                        (prev->fxType != static_cast<std::int8_t>(type) ||
                         prev->fxSlot != static_cast<std::int16_t>(p)))
                    {
                        fx.setTrackModulation(r, lane.track, knob.unit, static_cast<int>(prev->fxType), knob.k, 0.0f);
                    }
                    const float amount = val01 - fx.effectiveTrack(r, lane.track, knob.unit, knob.k);
                    fx.setTrackModulation(r, lane.track, knob.unit, type, knob.k, amount);
                    const BgPublished rec{lane.track, lane.dest, static_cast<std::int8_t>(type),
                                          static_cast<std::int16_t>(p)};
                    if (existingIdx >= 0)
                        bgNext_[static_cast<std::size_t>(existingIdx)] = rec;
                    else
                        bgNext_[static_cast<std::size_t>(n++)] = rec;
                }
                else
                {
                    int s = -1;
                    if (knob.scope == FxKnobScope::Rack)
                        s = fxbank::rackSlot(r, knob.unit);
                    else if (knob.scope == FxKnobScope::SendA)
                        s = fxbank::sendASlot(knob.unit);
                    else if (knob.scope == FxKnobScope::SendB)
                        s = fxbank::sendBSlot(knob.unit);
                    const int type = s >= 0 ? fx.slot(s).pending() : -1;
                    if (s < 0 || type < 0)
                        continue;
                    const BgPublished* prev = nullptr;
                    for (int j = 0; j < bgCount_[ri]; ++j)
                    {
                        const auto& e = bgPub_[ri][static_cast<std::size_t>(j)];
                        if (e.track == lane.track && e.dest == lane.dest)
                        {
                            prev = &e;
                            break;
                        }
                    }
                    if (prev != nullptr && prev->fxType >= 0 && prev->fxSlot >= 0 &&
                        (prev->fxType != static_cast<std::int8_t>(type) ||
                         prev->fxSlot != static_cast<std::int16_t>(s)))
                    {
                        fx.setSlotModulation(static_cast<int>(prev->fxSlot), static_cast<int>(prev->fxType), knob.k,
                                             0.0f);
                    }
                    const float amount = val01 - fx.effective(s, knob.k);
                    fx.setSlotModulation(s, type, knob.k, amount);
                    const BgPublished rec{lane.track, lane.dest, static_cast<std::int8_t>(type),
                                          static_cast<std::int16_t>(s)};
                    if (existingIdx >= 0)
                        bgNext_[static_cast<std::size_t>(existingIdx)] = rec;
                    else
                        bgNext_[static_cast<std::size_t>(n++)] = rec;
                }
            }
            else
            {
                if (sink.modulateRack(r, lane.track, lane.dest, ModValue{0.0f, val01, true}))
                {
                    const BgPublished rec{lane.track, lane.dest, -1, -1};
                    if (existingIdx >= 0)
                        bgNext_[static_cast<std::size_t>(existingIdx)] = rec;
                    else
                        bgNext_[static_cast<std::size_t>(n++)] = rec;
                }
                else
                    ++refused_;
            }
        }

        for (int i = 0; i < bgCount_[ri]; ++i)
        {
            const BgPublished& p = bgPub_[ri][static_cast<std::size_t>(i)];
            bool kept = false;
            for (int j = 0; j < n && ! kept; ++j)
            {
                kept = bgNext_[static_cast<std::size_t>(j)].track == p.track &&
                       bgNext_[static_cast<std::size_t>(j)].dest == p.dest;
            }
            if (! kept)
                releaseBgEntry(r, p, fx, sink);
        }
        std::copy_n(bgNext_.begin(), n, bgPub_[ri].begin());
        bgCount_[ri] = n;
        if (n > 0)
            bgPublishedMask_ = static_cast<std::uint16_t>(bgPublishedMask_ | (1u << r));
        else
            bgPublishedMask_ = static_cast<std::uint16_t>(bgPublishedMask_ & ~(1u << r));
    }
    return releasedFocused;
}
} // namespace engine::mod
