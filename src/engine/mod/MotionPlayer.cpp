#include "engine/mod/MotionPlayer.h"

#include "engine/fx/FxSlotBank.h"
#include "model/MusicTime.h"

#include <algorithm>
#include <bit>
#include <memory>
#include <vector>

namespace engine::mod
{
namespace
{
constexpr int sendAccumKey(int logicalSlot, int knob) noexcept
{
    const int si = logicalSlot - fxbank::kSendASlotBase;
    if (si < 0 || si >= (fxbank::kSendBuses * fxbank::kSendUnits) || knob < 0 || knob >= base::kKnobs)
        return -1;
    return si * base::kKnobs + knob;
}
static_assert(fxbank::kSendBuses * fxbank::kSendUnits == base::kSendBuses * base::kSendChainMax);
static_assert(fxbank::kSendBuses * fxbank::kSendUnits * base::kKnobs <= 32, "send mask fits in uint32_t");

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
    focusedSendMask_ = 0;
    focusedSendOverride01_.fill(0.0f);
    focusedSendRack_ = -1;
}

void MotionPlayer::process(const BlockContext& ctx, const BlockBuffers::Timing& timing, ModMatrix& matrix,
                           const double* trackOriginsPpq,
                           const std::array<std::uint8_t, kTracks>* activeTrackPatterns) noexcept
{
    if (! ctx.playing || timing.preCount)
    {
        if (count_ > 0)
            releaseAll(matrix);
        return;
    }

    int n = 0;
    std::uint32_t nextFocusedSendMask = 0;
    std::array<float, kGlobalSendKeys> nextFocusedSendOverride{};
    bool playheadUpdated = false;

    if (activeTrackPatterns == nullptr)
    {
        const MotionSet* set = installed(timing.scene, timing.pattern);
        if (set == nullptr)
        {
            if (count_ > 0)
                releaseAll(matrix);
            return;
        }
        const double steps = wrapPatternSteps(ctx.ppqStart, timing.patternStartPpq, set->length);
        playhead_ = steps;
        playheadUpdated = true;
        for (const auto& lane : set->lanes)
        {
            if (n == kMaxPublished)
                break;
            const double laneStep =
                evalLaneStep(*set, lane, ctx.ppqStart, steps, timing.patternStartPpq, trackOriginsPpq);
            const float val01 = motionValueAt(lane, laneStep);
            if (matrix.set(lane.track, lane.dest, ModSource::Motion, ModKind::Override, val01))
            {
                next_[static_cast<std::size_t>(n++)] = {lane.track, lane.dest};
                const FxKnob knob = fxKnobOf(lane.dest);
                if (knob.unit >= 0 && (knob.scope == FxKnobScope::SendA || knob.scope == FxKnobScope::SendB))
                {
                    const int ls =
                        knob.scope == FxKnobScope::SendA ? fxbank::sendASlot(knob.unit) : fxbank::sendBSlot(knob.unit);
                    const int key = sendAccumKey(ls, knob.k);
                    if (key >= 0)
                    {
                        nextFocusedSendOverride[static_cast<std::size_t>(key)] = val01;
                        nextFocusedSendMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
                    }
                }
            }
            else
                ++refused_;
        }
    }
    else
    {
        std::uint16_t remaining = static_cast<std::uint16_t>((1u << kTracks) - 1u);
        while (remaining != 0)
        {
            const int t0 = std::countr_zero(remaining);
            const std::uint8_t pat = static_cast<std::uint8_t>((*activeTrackPatterns)[static_cast<std::size_t>(t0)] &
                                                               (base::kPatterns - 1));
            std::uint16_t groupMask = 0;
            for (std::uint16_t m = remaining; m != 0; m = static_cast<std::uint16_t>(m & (m - 1u)))
            {
                const int t = std::countr_zero(m);
                const std::uint8_t tp = static_cast<std::uint8_t>(
                    (*activeTrackPatterns)[static_cast<std::size_t>(t)] & (base::kPatterns - 1));
                if (tp == pat)
                    groupMask = static_cast<std::uint16_t>(groupMask | (1u << t));
            }
            remaining = static_cast<std::uint16_t>(remaining & ~groupMask);

            const MotionSet* set = installed(timing.scene, pat);
            if (set == nullptr)
                continue;
            const double steps = wrapPatternSteps(ctx.ppqStart, timing.patternStartPpq, set->length);
            if (! playheadUpdated || (groupMask & 1u) != 0)
            {
                playhead_ = steps;
                playheadUpdated = true;
            }
            for (const auto& lane : set->lanes)
            {
                if (lane.track >= kTracks || ((groupMask >> lane.track) & 1u) == 0)
                    continue;
                if (n == kMaxPublished)
                    break;
                const double laneStep =
                    evalLaneStep(*set, lane, ctx.ppqStart, steps, timing.patternStartPpq, trackOriginsPpq);
                const float val01 = motionValueAt(lane, laneStep);
                if (matrix.set(lane.track, lane.dest, ModSource::Motion, ModKind::Override, val01))
                {
                    next_[static_cast<std::size_t>(n++)] = {lane.track, lane.dest};
                    const FxKnob knob = fxKnobOf(lane.dest);
                    if (knob.unit >= 0 && (knob.scope == FxKnobScope::SendA || knob.scope == FxKnobScope::SendB))
                    {
                        const int ls = knob.scope == FxKnobScope::SendA ? fxbank::sendASlot(knob.unit)
                                                                        : fxbank::sendBSlot(knob.unit);
                        const int key = sendAccumKey(ls, knob.k);
                        if (key >= 0)
                        {
                            nextFocusedSendOverride[static_cast<std::size_t>(key)] = val01;
                            nextFocusedSendMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
                        }
                    }
                }
                else
                    ++refused_;
            }
        }
        if (n == 0 && count_ == 0)
        {
            focusedSendMask_ = 0;
            focusedSendOverride01_.fill(0.0f);
            focusedSendRack_ = timing.scene & (kScenes - 1);
            return;
        }
    }

    focusedSendMask_ = nextFocusedSendMask;
    focusedSendOverride01_ = nextFocusedSendOverride;
    focusedSendRack_ = timing.scene & (kScenes - 1);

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

void MotionPlayer::commitAccumulatedSend(fxbank::FxSlotBank& fx, const SendModAccum& nextSend) noexcept
{
    for (std::uint32_t m = nextSend.activeMask; m != 0; m &= m - 1u)
    {
        const int key = std::countr_zero(m);
        const auto ki = static_cast<std::size_t>(key);
        const int ls = fxbank::kSendASlotBase + (key / base::kKnobs);
        const int knob = key % base::kKnobs;
        if (nextSend.type[ki] >= 0)
            fx.setSlotModulation(ls, static_cast<int>(nextSend.type[ki]), knob, nextSend.amount[ki]);
    }
    for (std::uint32_t m = bgSendPrevMask_ & ~nextSend.activeMask; m != 0; m &= m - 1u)
    {
        const int key = std::countr_zero(m);
        const auto ki = static_cast<std::size_t>(key);
        const int ls = fxbank::kSendASlotBase + (key / base::kKnobs);
        const int knob = key % base::kKnobs;
        if (bgSendPrevType_[ki] >= 0)
            fx.setSlotModulation(ls, static_cast<int>(bgSendPrevType_[ki]), knob, 0.0f);
    }
    bgSendPrevMask_ = nextSend.activeMask;
    bgSendPrevType_ = nextSend.type;
}

void MotionPlayer::releaseBgEntry(int rack, const BgPublished& p, fxbank::FxSlotBank& fx, ParamStateSink& sink,
                                  bool deferSendRelease) noexcept
{
    const FxKnob knob = fxKnobOf(p.dest);
    if (knob.unit >= 0)
    {
        if (p.fxType >= 0)
        {
            if (knob.scope == FxKnobScope::Track)
                fx.setTrackModulation(rack, p.track, knob.unit, static_cast<int>(p.fxType), knob.k, 0.0f);
            else if (knob.scope == FxKnobScope::SendA || knob.scope == FxKnobScope::SendB)
            {
                if (! deferSendRelease && p.fxSlot >= 0)
                    fx.setSlotModulation(static_cast<int>(p.fxSlot), static_cast<int>(p.fxType), knob.k, 0.0f);
            }
            else if (p.fxSlot >= 0)
                fx.setSlotModulation(static_cast<int>(p.fxSlot), static_cast<int>(p.fxType), knob.k, 0.0f);
        }
    }
    else
        sink.releaseRack(rack, p.track, p.dest);
}

void MotionPlayer::releaseBackgroundRackInternal(int rack, fxbank::FxSlotBank& fx, ParamStateSink& sink,
                                                 bool deferSendRelease) noexcept
{
    const int r = rack & (kScenes - 1);
    const auto ri = static_cast<std::size_t>(r);
    for (int i = 0; i < bgCount_[ri]; ++i)
        releaseBgEntry(r, bgPub_[ri][static_cast<std::size_t>(i)], fx, sink, true);
    bgCount_[ri] = 0;
    bgRackSendMask_[ri] = 0;
    bgRackSendAmt_[ri].fill(0.0f);
    bgPublishedMask_ = static_cast<std::uint16_t>(bgPublishedMask_ & ~(1u << r));
    if (! deferSendRelease && bgSendPrevMask_ != 0)
    {
        SendModAccum nextSend{};
        nextSend.type = bgSendPrevType_;
        for (int other = 0; other < kScenes; ++other)
        {
            const auto oi = static_cast<std::size_t>(other);
            for (std::uint32_t m = bgRackSendMask_[oi]; m != 0; m &= m - 1u)
            {
                const int key = std::countr_zero(m);
                const auto ki = static_cast<std::size_t>(key);
                if (bgSendPrevType_[ki] >= 0)
                {
                    nextSend.amount[ki] += bgRackSendAmt_[oi][ki];
                    nextSend.activeMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
                }
            }
        }
        commitAccumulatedSend(fx, nextSend);
    }
}

void MotionPlayer::releaseBackgroundRack(int rack, fxbank::FxSlotBank& fx, ParamStateSink& sink) noexcept
{
    releaseBackgroundRackInternal(rack, fx, sink, false);
}

void MotionPlayer::releaseAllBackground(fxbank::FxSlotBank& fx, ParamStateSink& sink) noexcept
{
    if (bgPublishedMask_ == 0 && bgSendPrevMask_ == 0)
        return;
    for (int r = 0; r < kScenes; ++r)
    {
        if (bgCount_[static_cast<std::size_t>(r)] > 0)
            releaseBackgroundRackInternal(r, fx, sink, true);
    }
    if (bgSendPrevMask_ != 0)
    {
        SendModAccum empty{};
        empty.type.fill(-1);
        commitAccumulatedSend(fx, empty);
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
    bgNextSendAmt_.fill(0.0f);
    for (auto& row : bgRackSendAmt_)
        row.fill(0.0f);
    bgRackSendMask_.fill(0);
    bgSendPrevType_.fill(-1);
    bgSendPrevMask_ = 0;
    focusedSendOverride01_.fill(0.0f);
    focusedSendMask_ = 0;
    focusedSendRack_ = -1;
    bgPublishedMask_ = 0;
}

bool MotionPlayer::processBackgroundRacks(const BlockContext& ctx, const BlockBuffers::Timing& timing, int focusedRack,
                                          std::uint16_t emitMask, const std::array<std::uint8_t, kScenes>& rackPatterns,
                                          const std::array<const double*, kScenes>& rackOriginsPpq,
                                          fxbank::FxSlotBank& fx, ParamStateSink& sink,
                                          const std::array<double, kScenes>* rackPatternStartPpq) noexcept
{
    std::array<std::array<std::uint8_t, kTracks>, kScenes> rackTrackPatterns{};
    for (int r = 0; r < kScenes; ++r)
        rackTrackPatterns[static_cast<std::size_t>(r)].fill(rackPatterns[static_cast<std::size_t>(r)]);
    return processBackgroundRacks(ctx, timing, focusedRack, emitMask, rackTrackPatterns, rackOriginsPpq, fx, sink,
                                  rackPatternStartPpq);
}

bool MotionPlayer::processBackgroundRacks(
    const BlockContext& ctx, const BlockBuffers::Timing& timing, int focusedRack, std::uint16_t emitMask,
    const std::array<std::array<std::uint8_t, kTracks>, kScenes>& rackTrackPatterns,
    const std::array<const double*, kScenes>& rackOriginsPpq, fxbank::FxSlotBank& fx, ParamStateSink& sink,
    const std::array<double, kScenes>* rackPatternStartPpq) noexcept
{
    focusedRack &= (kScenes - 1);
    if (bgPublishedMask_ == 0 && bgSendPrevMask_ == 0 && (installedRacksMask_ & ~(1u << focusedRack)) == 0)
        return false;

    bool releasedFocused = false;
    if (bgCount_[static_cast<std::size_t>(focusedRack)] > 0)
    {
        releaseBackgroundRackInternal(focusedRack, fx, sink, true);
        releasedFocused = true;
    }

    SendModAccum nextSend{};
    nextSend.type.fill(-1);

    for (int r = 0; r < kScenes; ++r)
    {
        if (r == focusedRack)
            continue;
        const auto ri = static_cast<std::size_t>(r);
        const bool active = ctx.playing && ! timing.preCount && ((emitMask >> r) & 1u) != 0;
        if (! active)
        {
            if (bgCount_[ri] > 0)
                releaseBackgroundRackInternal(r, fx, sink, true);
            continue;
        }
        const double patStart = rackPatternStartPpq != nullptr ? (*rackPatternStartPpq)[ri] : timing.patternStartPpq;
        const double* origins = rackOriginsPpq[ri];
        int n = 0;
        std::uint16_t remaining = static_cast<std::uint16_t>((1u << kTracks) - 1u);
        while (remaining != 0)
        {
            const int t0 = std::countr_zero(remaining);
            const std::uint8_t pat = static_cast<std::uint8_t>(rackTrackPatterns[ri][static_cast<std::size_t>(t0)] &
                                                               (base::kPatterns - 1));
            std::uint16_t groupMask = 0;
            for (std::uint16_t m = remaining; m != 0; m = static_cast<std::uint16_t>(m & (m - 1u)))
            {
                const int t = std::countr_zero(m);
                const std::uint8_t tp = static_cast<std::uint8_t>(rackTrackPatterns[ri][static_cast<std::size_t>(t)] &
                                                                  (base::kPatterns - 1));
                if (tp == pat)
                    groupMask = static_cast<std::uint16_t>(groupMask | (1u << t));
            }
            remaining = static_cast<std::uint16_t>(remaining & ~groupMask);

            const MotionSet* set = installed(r, pat);
            if (set == nullptr)
                continue;
            const double sharedSteps = wrapPatternSteps(ctx.ppqStart, patStart, set->length);
            for (const auto& lane : set->lanes)
            {
                if (lane.track >= kTracks || lane.dest >= kNoDest || ((groupMask >> lane.track) & 1u) == 0)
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
                            fx.setTrackModulation(r, lane.track, knob.unit, static_cast<int>(prev->fxType), knob.k,
                                                  0.0f);
                        }
                        const float amount = val01 - fx.effectiveTrack(r, lane.track, knob.unit, knob.k);
                        fx.setTrackModulation(r, lane.track, knob.unit, type, knob.k, amount);
                        const BgPublished rec{lane.track, lane.dest, static_cast<std::int8_t>(type),
                                              static_cast<std::int16_t>(p)};
                        const int outIdx = existingIdx >= 0 ? existingIdx : n++;
                        bgNext_[static_cast<std::size_t>(outIdx)] = rec;
                        bgNextSendAmt_[static_cast<std::size_t>(outIdx)] = 0.0f;
                    }
                    else
                    {
                        const bool isGlobalSend = knob.scope == FxKnobScope::SendA || knob.scope == FxKnobScope::SendB;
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
                        if (! isGlobalSend && prev != nullptr && prev->fxType >= 0 && prev->fxSlot >= 0 &&
                            (prev->fxType != static_cast<std::int8_t>(type) ||
                             prev->fxSlot != static_cast<std::int16_t>(s)))
                        {
                            fx.setSlotModulation(static_cast<int>(prev->fxSlot), static_cast<int>(prev->fxType), knob.k,
                                                 0.0f);
                        }
                        const float amount = val01 - fx.effective(s, knob.k);
                        if (! isGlobalSend)
                            fx.setSlotModulation(s, type, knob.k, amount);
                        const BgPublished rec{lane.track, lane.dest, static_cast<std::int8_t>(type),
                                              static_cast<std::int16_t>(s)};
                        const int outIdx = existingIdx >= 0 ? existingIdx : n++;
                        bgNext_[static_cast<std::size_t>(outIdx)] = rec;
                        bgNextSendAmt_[static_cast<std::size_t>(outIdx)] = isGlobalSend ? amount : 0.0f;
                    }
                }
                else
                {
                    if (sink.modulateRack(r, lane.track, lane.dest, ModValue{0.0f, val01, true}))
                    {
                        const BgPublished rec{lane.track, lane.dest, -1, -1};
                        const int outIdx = existingIdx >= 0 ? existingIdx : n++;
                        bgNext_[static_cast<std::size_t>(outIdx)] = rec;
                        bgNextSendAmt_[static_cast<std::size_t>(outIdx)] = 0.0f;
                    }
                    else
                        ++refused_;
                }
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
                releaseBgEntry(r, p, fx, sink, true);
        }
        std::copy_n(bgNext_.begin(), n, bgPub_[ri].begin());
        bgCount_[ri] = n;
        bgRackSendMask_[ri] = 0;
        bgRackSendAmt_[ri].fill(0.0f);
        for (int j = 0; j < n; ++j)
        {
            const auto& rec = bgNext_[static_cast<std::size_t>(j)];
            const FxKnob knob = fxKnobOf(rec.dest);
            if (knob.unit >= 0 && (knob.scope == FxKnobScope::SendA || knob.scope == FxKnobScope::SendB) &&
                rec.fxType >= 0)
            {
                const int key = sendAccumKey(static_cast<int>(rec.fxSlot), knob.k);
                if (key >= 0)
                {
                    const auto ki = static_cast<std::size_t>(key);
                    const float amt = bgNextSendAmt_[static_cast<std::size_t>(j)];
                    bgRackSendAmt_[ri][ki] += amt;
                    bgRackSendMask_[ri] |= (std::uint32_t{1} << static_cast<unsigned>(key));
                    nextSend.amount[ki] += amt;
                    nextSend.type[ki] = rec.fxType;
                    nextSend.activeMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
                }
            }
        }
        if (n > 0)
            bgPublishedMask_ = static_cast<std::uint16_t>(bgPublishedMask_ | (1u << r));
        else
            bgPublishedMask_ = static_cast<std::uint16_t>(bgPublishedMask_ & ~(1u << r));
    }

    if (ctx.playing && ! timing.preCount && focusedSendRack_ == focusedRack && focusedSendMask_ != 0 &&
        (bgSendPrevMask_ != 0 || nextSend.activeMask != 0))
    {
        for (std::uint32_t m = focusedSendMask_; m != 0; m &= m - 1u)
        {
            const int key = std::countr_zero(m);
            const auto ki = static_cast<std::size_t>(key);
            const int ls = fxbank::kSendASlotBase + (key / base::kKnobs);
            const int knob = key % base::kKnobs;
            const int type = fx.slot(ls).pending();
            if (type >= 0)
            {
                nextSend.amount[ki] += focusedSendOverride01_[ki] - fx.effective(ls, knob);
                nextSend.type[ki] = static_cast<std::int8_t>(type);
                nextSend.activeMask |= (std::uint32_t{1} << static_cast<unsigned>(key));
            }
        }
    }

    if (bgSendPrevMask_ != 0 || nextSend.activeMask != 0)
        commitAccumulatedSend(fx, nextSend);
    return releasedFocused;
}
} // namespace engine::mod
