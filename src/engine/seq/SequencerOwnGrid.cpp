// Independent per-track loop (polymeter / polyrhythm / phase-reset) emission and recording for Sequencer (PR-B6A).
// Separated into its own translation unit to keep Sequencer.cpp compact and strictly libm-free in the RT hot-path.
#include "engine/seq/Sequencer.h"

#include "engine/seq/ScenePatternSwitcher.h"

#include <algorithm>

namespace engine::seq
{
namespace
{
constexpr double kEpsPpq = 1e-9;
constexpr int kMaxOwnPointsPerBlock = 64; // lint-ok: bounded per-block own-grid safety cap
constexpr int kMaxRecordedOffset24 = 23;  // [-23, +23] micro-timing units for own-grid recording
} // namespace

void Sequencer::emitOwnTrack(int rack, int pattern, int track, const PatternData& pd, double originPpq, double a,
                             double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept
{
    const int r = rack & kSceneMask;
    const int t = track & kTrackMask;
    const auto ri = static_cast<std::size_t>(r);
    const auto ti = static_cast<std::size_t>(t);
    if (pd.triggerMask[ti] == 0)
        return;

    const auto& g = pd.grids[ti];
    const int len = g.len > 0 ? g.len : 1;
    const double stepPpq = g.stepPpq > 0.0 ? g.stepPpq : kStepPpq;
    const double periodPpq = g.periodPpq > 0.0 ? g.periodPpq : static_cast<double>(len) * stepPpq;
    const int pts = g.pointsPerPeriod > 0 ? g.pointsPerPeriod : len;
    const double swingPpq = g.isTriplet ? 0.0 : (swing_ / kStepPpq) * stepPpq;
    const double offsetPpq = stepPpq / kOffsetsPerStep;

    const double lo = a - kEpsPpq;
    const double hi = b - kEpsPpq;

    const double maxCycleOffset = static_cast<double>(pts - 1) * stepPpq + swingPpq + stepPpq;
    std::int64_t cLo = model::trackloop::floorExact((lo - originPpq - maxCycleOffset) / periodPpq - kEpsPpq);
    if (cLo < 0)
        cLo = 0;
    std::int64_t cHi = model::trackloop::floorExact((hi - originPpq + stepPpq) / periodPpq + kEpsPpq);
    if (cHi < cLo)
        return;
    if (cHi - cLo > kMaxOwnPointsPerBlock)
        cHi = cLo + kMaxOwnPointsPerBlock;

    const double p0 = p0_;
    const double ppf = ppf_;
    const int trackOff = trackOffset_[ri][ti];
    const float trackGate = gate_[ri][ti];
    int scanned = 0;

    for (std::int64_t c = cLo; c <= cHi && scanned < kMaxOwnPointsPerBlock; ++c)
    {
        const double cycleStart = originPpq + static_cast<double>(c) * periodPpq;
        std::int64_t kLo = model::trackloop::ceilExact((lo - cycleStart - swingPpq - stepPpq) / stepPpq - kEpsPpq);
        std::int64_t kHi = model::trackloop::ceilExact((hi - cycleStart + stepPpq) / stepPpq + kEpsPpq);
        if (kLo < 0)
            kLo = 0;
        if (kHi > static_cast<std::int64_t>(pts))
            kHi = static_cast<std::int64_t>(pts);

        for (std::int64_t k = kLo; k < kHi && scanned < kMaxOwnPointsPerBlock; ++k, ++scanned)
        {
            const int localStep = static_cast<int>(k % static_cast<std::int64_t>(len));
            const int s = g.start + localStep;
            if (s < 0 || s >= base::kStepsPerPattern || ((pd.triggerMask[ti] >> s) & 1u) == 0)
                continue;

            const double gridTime = cycleStart + static_cast<double>(k) * stepPpq;
            const double swung = gridTime + (((localStep & 1) != 0 && ! g.isTriplet) ? swingPpq : 0.0);
            const StepCell& cell = pd.cells[static_cast<std::size_t>(s)][ti];
            const int off = cell.ownOffset() ? cell.offset24 : trackOff;
            const double at = swung + static_cast<double>(off) * offsetPpq;
            if (at < lo || at >= hi)
                continue;

            const int perCycle = (localStep < pts) ? ((pts - 1 - localStep) / len + 1) : 0;
            const std::uint64_t passIndex = static_cast<std::uint64_t>(c) * static_cast<std::uint64_t>(perCycle) +
                                            static_cast<std::uint64_t>(k / static_cast<std::int64_t>(len));

            if (current && ownSuppress_[ri][ti].consumeNear(gridTime))
                continue;
            if (current && r == cur_.scene && ((erase_ >> t) & 1u) != 0)
            {
                push(EngineEvent::Kind::ErasedStep, t, s, 0, 0, EngineEvent::kOriginLive, {}, r, pattern);
                continue;
            }
            if (! shouldFireStep(r, t, s, passIndex, 0u, pd.stepProb[static_cast<std::size_t>(s)][ti],
                                 pd.stepCond[static_cast<std::size_t>(s)][ti]))
                continue;

            const int frame = frameAt(at, p0, ppf);
            if (frame < 0 || frame >= frameEnd)
                continue;

            notes::NoteEvent e{};
            e.rack = static_cast<std::uint8_t>(r);
            e.track = static_cast<std::uint8_t>(t);
            e.velocity = cell.velocity;
            e.semitones = 0;
            e.kind = cell.kind;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = cell.kind != notes::NoteKind::LockOnly;
            e.locks = pd.lockOf(cell);
            const float gate = cell.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(trackGate, e.locks);
            if (gate > 0.0f)
                e.noteId = router.newNoteId();
            if (! router.push(e))
            {
                ++routerDropped_;
                continue;
            }
            ++pushed_;
            if (gate > 0.0f)
            {
                const auto gFrames = safeFrameCount(static_cast<double>(gate) * kStepPpq / ppf);
                scheduleOff(r, t, e.noteId, addSat(addSat(blockStart_, frame), gFrames), router);
            }
        }
    }
}

void Sequencer::recordOwn(int track, int velocity, double hitPpq, const Where& w, bool current, std::uint8_t origin,
                          RecordPitch pitch, const PatternData& pd) noexcept
{
    const int r = w.scene & kSceneMask;
    const int t = track & kTrackMask;
    const auto ri = static_cast<std::size_t>(r);
    const auto ti = static_cast<std::size_t>(t);

    const auto& g = pd.grids[ti];
    const int len = g.len > 0 ? g.len : 1;
    const double stepPpq = g.stepPpq > 0.0 ? g.stepPpq : kStepPpq;
    const double periodPpq = g.periodPpq > 0.0 ? g.periodPpq : static_cast<double>(len) * stepPpq;
    const int pts = g.pointsPerPeriod > 0 ? g.pointsPerPeriod : len;
    const double swingPpq = g.isTriplet ? 0.0 : (swing_ / kStepPpq) * stepPpq;
    const double offsetPpq = stepPpq / kOffsetsPerStep;

    const double originPpq = current ? trackOriginPpq_[ri][ti] : prevTrackOriginPpq_[ri][ti];
    const double rel = hitPpq - originPpq;
    if (rel < -stepPpq)
        return;

    std::int64_t cycle = 0;
    std::int64_t k = 0;
    int offset24 = 0;

    if (rel < 0.0)
    {
        if (rel < -0.5 * stepPpq)
            return;
        cycle = 0;
        k = 0;
        if (quantize_ == model::QuantizeUnit::Off)
        {
            const int rawOff = static_cast<int>(model::trackloop::floorExact(rel / offsetPpq + 0.5));
            offset24 = std::clamp(rawOff, -kMaxRecordedOffset24, kMaxRecordedOffset24);
        }
        else
            offset24 = 0;
    }
    else
    {
        cycle = model::trackloop::floorDivNear(rel, periodPpq);
        if (cycle < 0)
            cycle = 0;
        const double inCycle = rel - static_cast<double>(cycle) * periodPpq;

        if (quantize_ == model::QuantizeUnit::Off)
        {
            k = model::trackloop::floorExact(inCycle / stepPpq + 0.5);
            if (k >= static_cast<std::int64_t>(pts))
            {
                const double lastGrid = static_cast<double>(pts - 1) * stepPpq;
                if (inCycle >= 0.5 * (lastGrid + periodPpq))
                {
                    k = 0;
                    ++cycle;
                }
                else
                    k = static_cast<std::int64_t>(pts - 1);
            }
            const double gridTime =
                originPpq + static_cast<double>(cycle) * periodPpq + static_cast<double>(k) * stepPpq;
            const int loc = static_cast<int>(k % static_cast<std::int64_t>(len));
            const double swung = gridTime + (((loc & 1) != 0 && ! g.isTriplet) ? swingPpq : 0.0);
            const int rawOff = static_cast<int>(model::trackloop::floorExact((hitPpq - swung) / offsetPpq + 0.5));
            offset24 = std::clamp(rawOff, -kMaxRecordedOffset24, kMaxRecordedOffset24);
        }
        else if (quantize_ == model::QuantizeUnit::Step)
        {
            k = model::trackloop::floorExact(inCycle / stepPpq + 0.5);
            if (k >= static_cast<std::int64_t>(pts))
            {
                const double lastGrid = static_cast<double>(pts - 1) * stepPpq;
                if (inCycle >= 0.5 * (lastGrid + periodPpq))
                {
                    k = 0;
                    ++cycle;
                }
                else
                    k = static_cast<std::int64_t>(pts - 1);
            }
            offset24 = 0;
        }
        else
        {
            const double qPpq = quantize_ == model::QuantizeUnit::Beat
                                    ? 1.0
                                    : (quantize_ == model::QuantizeUnit::Bar ? 4.0 : periodPpq);
            double snapped = static_cast<double>(model::trackloop::floorExact(inCycle / qPpq + 0.5)) * qPpq;
            if (snapped >= periodPpq - kEpsPpq)
            {
                ++cycle;
                snapped = 0.0;
            }
            k = model::trackloop::floorExact(snapped / stepPpq + kEpsPpq);
            if (k < 0)
                k = 0;
            else if (k >= static_cast<std::int64_t>(pts))
                k = static_cast<std::int64_t>(pts - 1);
            const double rem = snapped - static_cast<double>(k) * stepPpq;
            const int rawOff = static_cast<int>(model::trackloop::floorExact(rem / offsetPpq + 0.5));
            offset24 = std::clamp(rawOff, -kMaxRecordedOffset24, kMaxRecordedOffset24);
        }
    }

    const int localStep = static_cast<int>(k % static_cast<std::int64_t>(len));
    const int step = g.start + localStep;
    if (step < 0 || step >= base::kStepsPerPattern)
        return;

    const double playGridTime = originPpq + static_cast<double>(cycle) * periodPpq + static_cast<double>(k) * stepPpq;
    const int effOff = offset24 != 0 ? offset24 : trackOffset_[ri][ti];
    const double playAt = playGridTime + (((localStep & 1) != 0 && ! g.isTriplet) ? swingPpq : 0.0) +
                          static_cast<double>(effOff) * offsetPpq;
    if (current && playAt > hitPpq + kEpsPpq)
        ownSuppress_[ri][ti].push(playGridTime);

    push(EngineEvent::Kind::RecordedHit, t, step, velocity, offset24, origin, pitch, r, w.pattern);
}
} // namespace engine::seq
