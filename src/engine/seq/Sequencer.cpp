#include "engine/seq/Sequencer.h"

#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/seq/ScenePatternSwitcher.h"

#include <algorithm>
#include <limits>

namespace engine::seq
{
namespace
{
// Membership tolerance in PPQ: constant, so consecutive blocks ([p0 − e, p1 − e)) still tile the timeline exactly.
// It moves an event that lies within 2·10⁻⁵ frames below a block start (accumulated PPQ rounding) into that block.
constexpr double kEpsPpq = 1e-9;
constexpr int kMaxGridPerSegment = 16; // lint-ok: ≥ (block + early + late window) / step at any tempo up to 999 BPM
constexpr float kMinGateSteps = 0.25f;

int floorDiv(double x) noexcept
{
    return static_cast<int>(model::trackloop::floorExact(x));
}
long long floorDiv(long long a, long long b) noexcept
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}
constexpr bool isFiniteD(double x) noexcept
{
    return (x - x) == 0.0;
}
constexpr bool isFiniteF(float x) noexcept
{
    return (x - x) == 0.0f;
}
int wrapStep(int n, int len) noexcept
{
    const int s = n % len;
    return s < 0 ? s + len : s;
}
bool laterOff(const auto& a, const auto& b) noexcept
{
    return a.at > b.at;
} // min-heap on the frame
} // namespace

// Saturating int64 addition: never overflows (used for clock_/blockStart_ arithmetic).
std::int64_t Sequencer::addSat(std::int64_t a, std::int64_t b) noexcept
{
    if (b > 0 && a > std::numeric_limits<std::int64_t>::max() - b)
        return std::numeric_limits<std::int64_t>::max();
    if (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b)
        return std::numeric_limits<std::int64_t>::min();
    return a + b;
}

// Clamp a positive double frame count to a safe bounded maximum (no int64 overflow / UB / libm).
std::int64_t Sequencer::safeFrameCount(double x) noexcept
{
    constexpr std::int64_t kMaxFrames = (1LL << 40);
    if (! (x > 0.0))
        return 1;
    if (x >= static_cast<double>(kMaxFrames))
        return kMaxFrames;
    const auto r = model::trackloop::floorExact(x + 0.5);
    if (r < 1)
        return 1;
    if (r > kMaxFrames)
        return kMaxFrames;
    return r;
}

Sequencer::Sequencer() noexcept = default;

void Sequencer::clearSuppress() noexcept
{
    for (auto& row : suppress_)
        row.fill(0);
    for (auto& row : suppressNext_)
        row.fill(0);
    for (auto& row : supBase_)
        row.fill(0);
    for (auto& rack : ownSuppress_)
        for (auto& ring : rack)
            ring.clear();
}

void Sequencer::advancePass(int rack, int track, long long pass) noexcept
{
    const auto ri = static_cast<std::size_t>(rack & kSceneMask);
    const auto ti = static_cast<std::size_t>(track & kTrackMask);
    long long& base = supBase_[ri][ti];
    if (pass <= base)
        return;
    if (pass == base + 1)
        suppress_[ri][ti] = suppressNext_[ri][ti];
    else
        suppress_[ri][ti] = 0;
    suppressNext_[ri][ti] = 0;
    base = pass;
}

long long Sequencer::concurrentGridBase(double startPpq) noexcept
{
    const double alignedSteps = startPpq / kStepPpq;
    const auto roundedSteps = model::trackloop::floorExact(alignedSteps + 0.5);
    const double alignDiff = alignedSteps - static_cast<double>(roundedSteps);
    const bool startGridAligned = startPpq >= 0.0 && alignDiff > -1e-6 && alignDiff < 1e-6;
    return startGridAligned ? static_cast<long long>(roundedSteps) : 0LL;
}

void Sequencer::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    clearSuppress();
    hasPrev_ = false;
    startRequest_ = false;
    numOffs_ = 0;
    blockStart_ = clock_ = 0;
    emitRacksMask_ = 0xFFFFu;
    newlyMutedRacksMask_ = 0;
    syncedPatternVersion_ = 0;
    for (auto& row : activeTrackPattern_)
        row.fill(0);
    for (auto& row : prevTrackPattern_)
        row.fill(0);
    for (auto& row : trackOriginPpq_)
        row.fill(0.0);
    for (auto& row : prevTrackOriginPpq_)
        row.fill(0.0);
    livePlayCounter_ = 0;
    activeSeed_ = deterministicRender_ ? renderSeed_ : splitmix32(liveBaseSeed_);
}

void Sequencer::syncPatternsFrom(const ScenePatternSwitcher& switcher) noexcept
{
    const std::uint32_t ver = switcher.patternVersion();
    if (syncedPatternVersion_ == ver)
        return;
    syncedPatternVersion_ = ver;
    for (int r = 0; r < kRacks; ++r)
        for (int t = 0; t < kTracks; ++t)
            activeTrackPattern_[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] =
                switcher.activePatternFor(r, t);
}

void Sequencer::setSwing(int percent) noexcept
{
    // 0 = straight; 50 = the odd step waits half a step (a dotted feel), 75 = three quarters of one.
    swing_ = std::clamp(percent, 0, kMaxSwing) / 100.0 * kStepPpq;
}

void Sequencer::setTrackOffset(int scene, int track, int offset24) noexcept
{
    trackOffset_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] =
        static_cast<std::int8_t>(std::clamp(offset24, -kOffsetsPerStep, kOffsetsPerStep));
}

void Sequencer::setGateSteps(int scene, int track, float steps) noexcept
{
    const float g = steps == steps && steps > 0.0f ? std::clamp(steps, kMinGateSteps, kMaxGateSteps) : 0.0f;
    gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(track & kTrackMask)] = g;
}

float Sequencer::gateOf(float trackGate, const notes::LockSet* locks) noexcept
{
    float locked = 0.0f;
    if (trackGate > 0.0f && locks != nullptr && locks->get(static_cast<int>(model::LockSlot::MidiLength), locked))
        return std::clamp(locked, kMinGateSteps, kMaxGateSteps);
    return trackGate;
}

std::int64_t Sequencer::gateFrames(const notes::NoteEvent& step) const noexcept
{
    if (! playing_ || (step.kind != notes::NoteKind::On && step.kind != notes::NoteKind::Half))
        return 0;
    if (! isFiniteD(ppf_) || ppf_ <= 0.0)
        return 0;
    // The pattern that emitted it: the old one before a switch boundary in this block.
    const int scene = concurrentRacks_ ? (step.rack & kSceneMask)
                                       : (boundary_ && step.frame < boundaryFrame_ ? prev_.scene : cur_.scene);
    const float gate =
        gateOf(gate_[static_cast<std::size_t>(scene & kSceneMask)][static_cast<std::size_t>(step.track & kTrackMask)],
               step.locks);
    if (! isFiniteF(gate) || gate <= 0.0f)
        return 0;
    const float clampedGate = gate > kMaxGateSteps ? kMaxGateSteps : (gate < kMinGateSteps ? kMinGateSteps : gate);
    const double framesD = static_cast<double>(clampedGate) * kStepPpq / ppf_;
    return safeFrameCount(framesD);
}

void Sequencer::clampOff(std::int32_t noteId, std::int64_t at) noexcept
{
    for (int i = 0; i < numOffs_; ++i)
    {
        auto& o = offs_[static_cast<std::size_t>(i)];
        if (o.noteId != noteId)
            continue;
        if (o.at > at)
        {
            std::int64_t newAt = at;
            if (newAt < clock_)
                newAt = clock_;
            // Guard against signed overflow: clamp to a safe range.
            if (newAt < std::numeric_limits<std::int64_t>::min() + 1)
                newAt = clock_;
            o.at = newAt;
            if (numOffs_ > 1)
                std::make_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
        }
        return;
    }
}

void Sequencer::setRecordArmed(bool armed) noexcept
{
    if (armed_ != armed)
        clearSuppress();
    armed_ = armed;
}

void Sequencer::setErase(int track, bool held) noexcept
{
    const auto bit = static_cast<std::uint16_t>(1u << (track & kTrackMask));
    erase_ = static_cast<std::uint16_t>(held ? (erase_ | bit) : (erase_ & ~bit));
}

void Sequencer::push(EngineEvent::Kind kind, int track, int step, int value, int offset24, std::uint8_t origin,
                     RecordPitch pitch, int scene, int pattern) noexcept
{
    if (events_ == nullptr)
        return;
    EngineEvent e;
    e.kind = kind;
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.step = static_cast<std::uint8_t>(step & (base::kStepsPerPattern - 1));
    e.value = static_cast<std::int16_t>(value);
    e.offset24 = static_cast<std::int8_t>(offset24);
    e.origin = origin;
    e.semitones = pitch.semitones;
    e.pitched = pitch.pitched;
    e.slice = pitch.slice;
    e.scene = static_cast<std::int8_t>(scene);
    e.pattern = static_cast<std::int8_t>(pattern);
    events_->pushEvent(e); // a full queue counts the drop
}

// ---- pending Offs ----

void Sequencer::heapPush(const PendingOff& o) noexcept
{
    if (numOffs_ >= kMaxPendingOffs)
        return; // never exceed the fixed heap capacity
    offs_[static_cast<std::size_t>(numOffs_++)] = o;
    std::push_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
}

Sequencer::PendingOff Sequencer::heapPop() noexcept
{
    if (numOffs_ <= 0)
        return PendingOff{};
    std::pop_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
    return offs_[static_cast<std::size_t>(--numOffs_)];
}

bool Sequencer::pushOff(int rack, int track, std::int32_t noteId, int frame, notes::NoteRouter& router) noexcept
{
    notes::NoteEvent e{};
    e.rack = static_cast<std::uint8_t>(rack & kSceneMask);
    e.track = static_cast<std::uint8_t>(track & kTrackMask);
    e.kind = notes::NoteKind::Off;
    e.source = notes::NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(std::clamp(frame, 0, kBlockFrames - 1));
    e.noteId = noteId;
    if (router.push(e))
    {
        ++pushed_;
        return true;
    }
    ++routerDropped_;
    return false;
}

void Sequencer::scheduleOff(int track, std::int32_t noteId, std::int64_t at, notes::NoteRouter& router) noexcept
{
    scheduleOff(cur_.scene, track, noteId, at, router);
}

void Sequencer::scheduleOff(int rack, int track, std::int32_t noteId, std::int64_t at,
                            notes::NoteRouter& router) noexcept
{
    const int r = rack & kSceneMask;
    const int t = track & kTrackMask;
    if (at < clock_)
    {
        std::int64_t diff = 0;
        if (at > blockStart_)
        {
            const std::int64_t d = at - blockStart_;
            if (d < 0) // overflow guard
                diff = kBlockFrames - 1;
            else
                diff = d > kBlockFrames - 1 ? kBlockFrames - 1 : d;
        }
        if (pushOff(r, t, noteId, static_cast<int>(diff), router))
            return; // inside this block
    }
    if (at < clock_)
        at = clock_; // refused: retried at the next block start
    // Guard the stored absolute frame against overflow.
    if (at < std::numeric_limits<std::int64_t>::min() + 1)
        at = clock_;
    const int cap = pendingOffCap();
    if (cap < 0)
        return;
    if (cap > kMaxPendingOffs)
        return; // safety: never exceed the heap capacity
    if (numOffs_ >= cap)
    {
        const PendingOff first = heapPop(); // the earliest one goes now: never lose an Off
        if (pushOff(first.rack, first.track, first.noteId, 0, router))
            ++offsForced_;
        else
            heapPush(first); // the router is full too: this one waits (the new one replaces nothing)
        if (numOffs_ >= cap)
        {
            pushOff(r, t, noteId, kBlockFrames - 1, router); // no room at all: end it with this block
            return;
        }
    }
    if (numOffs_ < kMaxPendingOffs)
        heapPush({at, noteId, static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(t)});
}

void Sequencer::flushOffs(notes::NoteRouter& router, std::int64_t until, bool all) noexcept
{
    while (numOffs_ > 0 && (all || offs_[0].at < until))
    {
        const PendingOff& o = offs_[0];
        int frame = 0;
        if (! all)
        {
            std::int64_t diff = 0;
            if (o.at > blockStart_)
            {
                const std::int64_t d = o.at - blockStart_;
                if (d < 0)
                    diff = 0;
                else
                    diff = d > kBlockFrames - 1 ? kBlockFrames - 1 : d;
            }
            frame = static_cast<int>(diff);
        }
        if (! pushOff(o.rack, o.track, o.noteId, frame, router))
            return; // the router is full: the rest go at the next block start
        heapPop();
    }
}

void Sequencer::flushMutedRackOffs(notes::NoteRouter& router) noexcept
{
    if (newlyMutedRacksMask_ == 0 || numOffs_ == 0)
    {
        newlyMutedRacksMask_ = 0;
        return;
    }
    int kept = 0;
    bool heapDirty = false;
    for (int i = 0; i < numOffs_; ++i)
    {
        const PendingOff o = offs_[static_cast<std::size_t>(i)];
        if (((newlyMutedRacksMask_ >> (o.rack & kSceneMask)) & 1u) != 0)
        {
            if (pushOff(o.rack, o.track, o.noteId, 0, router))
            {
                heapDirty = true;
                continue;
            }
        }
        offs_[static_cast<std::size_t>(kept++)] = o;
    }
    numOffs_ = kept;
    if (heapDirty && numOffs_ > 1)
        std::make_heap(offs_.begin(), offs_.begin() + numOffs_, laterOff<PendingOff, PendingOff>);
    std::uint16_t stillPending = 0;
    for (int i = 0; i < numOffs_; ++i)
        stillPending =
            static_cast<std::uint16_t>(stillPending | (1u << (offs_[static_cast<std::size_t>(i)].rack & kSceneMask)));
    newlyMutedRacksMask_ &= stillPending;
}

// ---- playback ----

void Sequencer::collect(const BlockContext& ctx, const BlockBuffers::Timing& timing, notes::NoteRouter& router) noexcept
{
    pushed_ = 0;
    const int frames = ctx.frames > 0 ? ctx.frames : kBlockFrames;
    blockStart_ = clock_;
    clock_ = addSat(clock_, frames);
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    const bool willPlay = ctx.playing && p1 > p0;
    if (! willPlay && ! playing_ && hasPrev_ && newlyMutedRacksMask_ == 0 && numOffs_ == 0 && ! ctx.playing &&
        ! timing.preCount && cur_.scene == timing.scene && cur_.pattern == timing.pattern &&
        cur_.start == timing.patternStartPpq)
    {
        hasOlder_ = false;
        preCount_ = false;
        p0_ = p0;
        ppf_ = ctx.bpm / (60.0 * sampleRate_);
        boundary_ = false;
        return;
    }
    const Where now = follow(ctx, timing);
    if (ctx.startedThisBlock)
    {
        activeSeed_ = deterministicRender_ ? renderSeed_ : splitmix32(liveBaseSeed_ ^ ++livePlayCounter_);
        for (auto& row : trackOriginPpq_)
            row.fill(now.start);
        for (auto& row : prevTrackOriginPpq_)
            row.fill(now.start);
    }
    else if (! hasPrev_)
    {
        for (auto& row : trackOriginPpq_)
            row.fill(now.start);
        for (auto& row : prevTrackOriginPpq_)
            row.fill(now.start);
    }
    // The run before a pattern switch, for hits heard before it and taken after it (onLiveHit).
    if (ctx.startedThisBlock || ! ctx.playing)
        hasOlder_ = false;
    else if (hasPrev_ && now.first &&
             (now.scene != cur_.scene || now.pattern != cur_.pattern || now.start != cur_.start))
    {
        older_ = cur_;
        hasOlder_ = true;
    }
    // A new run (another pattern, a locate) drops the "recorded this pass" bits of the one that was recording; a start
    // edge keeps them (stopping cleared them; PAD STARTS SEQ set step 1's while stopped).
    const bool newRun = hasPrev_ && (now.scene != cur_.scene || now.pattern != cur_.pattern ||
                                     (now.first && ! ctx.startedThisBlock && now.start != cur_.start));
    if (newRun)
    {
        clearSuppress();
        if (! concurrentRacks_ && ! ctx.startedThisBlock)
        {
            prevTrackOriginPpq_[static_cast<std::size_t>(cur_.scene)] =
                trackOriginPpq_[static_cast<std::size_t>(cur_.scene)];
            trackOriginPpq_[static_cast<std::size_t>(now.scene)].fill(now.start);
        }
        else if (concurrentRacks_ && ! ctx.startedThisBlock && now.first && now.start != cur_.start &&
                 now.scene == cur_.scene && now.pattern == cur_.pattern)
        {
            prevTrackOriginPpq_ = trackOriginPpq_;
            for (auto& row : trackOriginPpq_)
                row.fill(now.start);
        }
    }
    prev_ = cur_;
    const bool hadPrev = hasPrev_;
    cur_ = now;
    hasPrev_ = true;

    preCount_ = timing.preCount;
    p0_ = p0;
    ppf_ = willPlay ? (p1 - p0) / frames : ctx.bpm / (60.0 * sampleRate_);
    playing_ = willPlay;
    boundary_ = false;
    if (! playing_)
    {
        flushOffs(router, 0, true); // stop / pause: every note the sequencer started ends now
        newlyMutedRacksMask_ = 0;
        prevTrackPattern_ = activeTrackPattern_;
        if (! ctx.playing && ! preCount_)
        {
            clearSuppress(); // stop ends the pass (the count-in keeps a hit recorded onto step 1)
            for (auto& row : trackOriginPpq_)
                row.fill(0.0);
            for (auto& row : prevTrackOriginPpq_)
                row.fill(0.0);
        }
        return;
    }
    flushOffs(router, clock_, false);
    flushMutedRackOffs(router);

    if (const auto* pd = installed(cur_.scene, cur_.pattern))
    {
        const int len = pd->length > 0 ? pd->length : 1;
        const int n = floorDiv((p0 - cur_.start + kEpsPpq) / kStepPpq);
        playStep_ = n >= 0 ? n % len : (cur_.first ? 0 : wrapStep(n, len));
    }
    else
        playStep_ = 0;

    if (preCount_)
    {
        prevTrackPattern_ = activeTrackPattern_;
        return; // the transport plays the count-in, no pattern (SEQ-044)
    }

    const auto& b = timing.boundary;
    const bool hasSplit = b.has && hadPrev && b.ppq > p0 && b.ppq < p1;
    if (concurrentRacks_ && ! ctx.startedThisBlock && hadPrev)
    {
        const double switchPpq = hasSplit ? b.ppq : p0;
        for (int r = 0; r < kRacks; ++r)
        {
            const auto ri = static_cast<std::size_t>(r);
            for (int t = 0; t < kTracks; ++t)
            {
                const auto ti = static_cast<std::size_t>(t);
                if (activeTrackPattern_[ri][ti] != prevTrackPattern_[ri][ti])
                {
                    prevTrackOriginPpq_[ri][ti] = trackOriginPpq_[ri][ti];
                    trackOriginPpq_[ri][ti] = switchPpq;
                    suppress_[ri][ti] = 0;
                    suppressNext_[ri][ti] = 0;
                    supBase_[ri][ti] = 0;
                }
            }
        }
    }
    if (hasSplit)
    {
        // Old pattern: [p0, B) and frames [0, boundary.frame); new pattern: [B, p1), from boundary.frame on.
        boundary_ = true;
        boundaryFrame_ = b.frame;
        if (concurrentRacks_)
        {
            emitConcurrent(prev_, p0, b.ppq, false, router, b.frame);
            emitConcurrent(cur_, b.ppq, p1, true, router, kBlockFrames);
        }
        else
        {
            emit(prev_, p0, b.ppq, false, router, b.frame);
            emit(cur_, b.ppq, p1, true, router, kBlockFrames);
        }
    }
    else
    {
        if (concurrentRacks_)
            emitConcurrent(cur_, p0, p1, true, router, kBlockFrames);
        else
            emit(cur_, p0, p1, true, router, kBlockFrames);
    }
    prevTrackPattern_ = activeTrackPattern_;
}

// The switcher's pass start moves forward by whole passes at every wrap (ScenePatternSwitcher.h, boundary contract):
// the same run, one pass number further per pass. Anything else — another scene or pattern, a start edge, a locate
// backwards, a pass start that is not whole passes later (a length edit the switcher saw first) — begins a new run.
Sequencer::Where Sequencer::follow(const BlockContext& ctx, const BlockBuffers::Timing& timing) const noexcept
{
    Where w{timing.scene & kSceneMask, timing.pattern & kPatternMask, timing.patternStartPpq, 0, true};
    if (! hasPrev_ || w.scene != cur_.scene || w.pattern != cur_.pattern || ctx.startedThisBlock)
        return w;
    if (w.start == cur_.start)
    {
        w.pass = cur_.pass;
        w.first = cur_.first;
        return w;
    }
    const PatternData* pd = installed(w.scene, w.pattern);
    const double passPpq = (pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength) * kStepPpq;
    const double passes = (w.start - cur_.start) / passPpq;
    const auto wholeInt = model::trackloop::floorExact(passes + 0.5);
    const double diff = passes - static_cast<double>(wholeInt);
    if (wholeInt >= 1 && diff > -1e-6 && diff < 1e-6)
    {
        w.pass = cur_.pass + static_cast<long long>(wholeInt);
        w.first = false;
    }
    return w;
}

bool Sequencer::shouldFireStep(int rack, int track, int step, std::uint64_t passIndex, std::uint32_t occurrence,
                               std::uint8_t baseProb, model::StepCondition cond) const noexcept
{
    if (! model::trackloop::evalStepCondition(passIndex, cond))
        return false;

    float probDelta = 0.0f;
    bool stepMuted = false;
    if (lfoStage_ != nullptr && lfoStage_->hasSeqMod(rack, track))
        lfoStage_->evalSeqMod(rack, track, probDelta, stepMuted);
    if (modMatrix_ != nullptr && (rack & kSceneMask) == cur_.scene)
    {
        const auto pv = modMatrix_->value(track, params::ParamId::SeqStepProb);
        if (pv.hasOverride || pv.offset01 != 0.0f)
        {
            const float mmDelta =
                pv.hasOverride ? ((pv.override01 * 200.0f - 100.0f) + pv.offset01 * 100.0f) : (pv.offset01 * 100.0f);
            if (isFiniteF(mmDelta))
                probDelta += mmDelta;
        }
        const auto mv = modMatrix_->value(track, params::ParamId::SeqStepMute);
        if (mv.hasOverride ? ((mv.override01 + mv.offset01) >= 0.5f) : (mv.offset01 > 0.0f))
            stepMuted = true;
    }

    if (stepMuted)
        return false;

    if (! isFiniteF(probDelta))
        probDelta = 0.0f;
    const float clampedDelta = std::clamp(probDelta, -200.0f, 200.0f);
    const int delta = static_cast<int>(model::trackloop::floorExact(static_cast<double>(clampedDelta) + 0.5));
    const int eff = static_cast<int>(baseProb) + delta;
    if (eff <= 0)
        return false;
    if (eff >= 100)
        return true;
    return (stepProbHash(activeSeed_, passIndex, rack, track, step, occurrence) % 100u) <
           static_cast<std::uint32_t>(eff);
}

void Sequencer::emit(const Where& w, double a, double b, bool current, notes::NoteRouter& router, int frameEnd) noexcept
{
    if (rackMutedAndSettled(w.scene))
        return;
    const PatternData* pd = installed(w.scene, w.pattern);
    if (pd == nullptr)
        return;
    const auto ri = static_cast<std::size_t>(w.scene & kSceneMask);
    if (pd->ownGridMask != 0)
    {
        for (int t = 0; t < kTracks; ++t)
        {
            if (((pd->ownGridMask >> t) & 1u) == 0)
                continue;
            const auto ti = static_cast<std::size_t>(t);
            const double origin = current ? trackOriginPpq_[ri][ti] : prevTrackOriginPpq_[ri][ti];
            emitOwnTrack(w.scene, w.pattern, t, *pd, origin, a, b, current, router, frameEnd);
        }
        if (pd->ownGridMask == 0xFFFFu)
            return;
    }
    const int len = pd->length > 0 ? pd->length : 1;
    const double lo = a - kEpsPpq, hi = b - kEpsPpq;
    // Grid steps that can land in [lo, hi): a step fires at most 1 step early (offset −24) and swing + 1 step late.
    int nLo = static_cast<int>(model::trackloop::ceilExact((lo - w.start - swing_ - kStepPpq) / kStepPpq));
    int nHi = static_cast<int>(model::trackloop::ceilExact((hi - w.start + kStepPpq) / kStepPpq)); // exclusive
    const int nMin = w.first ? 0 : -len; // nothing fires before the run's first pass; else the previous pass's tail
    if (nLo < nMin)
        nLo = nMin;
    if (static_cast<long long>(nHi) - static_cast<long long>(nLo) > kMaxGridPerSegment)
        nHi = nLo + kMaxGridPerSegment;
    if (current)
    {
        const long long passLo = w.pass + floorDiv(static_cast<long long>(nLo), len);
        for (int t = 0; t < kTracks; ++t)
            if (((pd->ownGridMask >> t) & 1u) == 0)
                advancePass(w.scene, t, passLo); // the oldest grid pass that can still fire
    }
    const double p0 = p0_, ppf = ppf_;
    const double offsetPpq = kStepPpq / kOffsetsPerStep;
    const auto& offsets = trackOffset_[ri];
    const auto& gates = gate_[ri];
    std::uint64_t noBits = 0;

    for (int n = nLo; n < nHi; ++n)
    {
        const int s = wrapStep(n, len);
        const double grid = w.start + n * kStepPpq + ((s & 1) != 0 ? swing_ : 0.0);
        const auto& row = pd->cells[static_cast<std::size_t>(s)];
        const long long pass = w.pass + floorDiv(static_cast<long long>(n), len);
        const auto passIndex = static_cast<std::uint64_t>(pass >= 0 ? pass : 0);
        for (int t = 0; t < kTracks; ++t)
        {
            if (((pd->ownGridMask >> t) & 1u) != 0)
                continue;
            const auto ti = static_cast<std::size_t>(t);
            if ((pd->triggerMask[ti] >> s & 1u) == 0)
                continue;
            const StepCell& c = row[ti];
            const int off = c.ownOffset() ? c.offset24 : offsets[ti];
            const double at = grid + off * offsetPpq;
            if (at < lo || at >= hi)
                continue;
            if (current)
            {
                const long long supBase = supBase_[ri][ti];
                auto& rec = pass == supBase ? suppress_[ri][ti] : pass == supBase + 1 ? suppressNext_[ri][ti] : noBits;
                if ((rec >> s & 1u) != 0)
                {
                    rec &= ~(std::uint64_t{1} << s); // the live hit already sounded this pass
                    continue;
                }
                if ((erase_ >> t & 1u) != 0)
                {
                    push(EngineEvent::Kind::ErasedStep, t, s, 0, 0);
                    continue;
                }
            }
            if (! shouldFireStep(w.scene, t, s, passIndex, 0u, pd->stepProb[static_cast<std::size_t>(s)][ti],
                                 pd->stepCond[static_cast<std::size_t>(s)][ti]))
                continue;
            const int frame = frameAt(at, p0, ppf); // the switcher's rounding (boundary contract)
            if (frame < 0 || frame >= frameEnd)
                continue; // the old pattern's events stop before the boundary frame
            notes::NoteEvent e{};
            e.rack = static_cast<std::uint8_t>(w.scene & kSceneMask);
            e.track = static_cast<std::uint8_t>(t);
            e.velocity = c.velocity;
            e.semitones = 0;
            e.kind = c.kind;
            e.source = notes::NoteSource::Sequencer;
            e.frame = static_cast<std::uint8_t>(frame);
            e.ducks = c.kind != notes::NoteKind::LockOnly;
            e.locks = pd->lockOf(c);
            // The step's gate: its LENGTH lock, else the track's; a gated note carries its own id for the Off.
            const float gate = c.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(gates[ti], e.locks);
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
                scheduleOff(w.scene, t, e.noteId, addSat(addSat(blockStart_, frame), gFrames), router);
            }
        }
    }
}

void Sequencer::emitConcurrent(const Where& w, double a, double b, bool current, notes::NoteRouter& router,
                               int frameEnd) noexcept
{
    const double lo = a - kEpsPpq, hi = b - kEpsPpq;
    const double p0 = p0_, ppf = ppf_;
    const double offsetPpq = kStepPpq / kOffsetsPerStep;
    const auto& patTable = current ? activeTrackPattern_ : prevTrackPattern_;
    std::uint64_t noBits = 0;
    const long long baseStep = concurrentGridBase(w.start);

    for (int r = 0; r < kRacks; ++r)
    {
        if (rackMutedAndSettled(r))
            continue; // Muted-Rack Zero-Cost Gate: 0 NoteEvents, 0 voices stolen
        const auto ri = static_cast<std::size_t>(r);
        const auto& offsets = trackOffset_[ri];
        const auto& gates = gate_[ri];
        for (int t = 0; t < kTracks; ++t)
        {
            const auto ti = static_cast<std::size_t>(t);
            const int pat = patTable[ri][ti] & kPatternMask;
            const PatternData* pd = installed(r, pat);
            if (pd == nullptr || pd->triggerMask[ti] == 0)
                continue;
            if (((pd->ownGridMask >> t) & 1u) != 0)
            {
                const double origin = current ? trackOriginPpq_[ri][ti] : prevTrackOriginPpq_[ri][ti];
                emitOwnTrack(r, pat, t, *pd, origin, a, b, current, router, frameEnd);
                continue;
            }
            const int len = pd->length > 0 ? pd->length : 1;
            int nLo = static_cast<int>(model::trackloop::ceilExact((lo - w.start - swing_ - kStepPpq) / kStepPpq));
            int nHi = static_cast<int>(model::trackloop::ceilExact((hi - w.start + kStepPpq) / kStepPpq));
            const int nMin = w.first ? 0 : -len;
            if (nLo < nMin)
                nLo = nMin;
            if (static_cast<long long>(nHi) - static_cast<long long>(nLo) > kMaxGridPerSegment)
                nHi = nLo + kMaxGridPerSegment;
            const bool isBg = (r != w.scene || pat != w.pattern);
            const long long gridBase = isBg ? baseStep : 0LL;
            if (current)
            {
                const long long passLo = isBg ? floorDiv(gridBase + static_cast<long long>(nLo), len)
                                              : (w.pass + floorDiv(static_cast<long long>(nLo), len));
                advancePass(r, t, passLo);
            }

            for (int n = nLo; n < nHi; ++n)
            {
                long long idx = gridBase + n;
                int s = static_cast<int>(idx % len);
                if (s < 0)
                    s += len;
                if ((pd->triggerMask[ti] >> s & 1u) == 0)
                    continue;
                const double grid = w.start + n * kStepPpq + ((s & 1) != 0 ? swing_ : 0.0);
                const StepCell& c = pd->cells[static_cast<std::size_t>(s)][ti];
                const int off = c.ownOffset() ? c.offset24 : offsets[ti];
                const double at = grid + off * offsetPpq;
                if (at < lo || at >= hi)
                    continue;
                const long long pass = isBg ? floorDiv(idx, len) : (w.pass + floorDiv(static_cast<long long>(n), len));
                const auto passIndex = static_cast<std::uint64_t>(pass >= 0 ? pass : 0);
                if (current)
                {
                    const long long supBase = supBase_[ri][ti];
                    auto& rec = pass == supBase       ? suppress_[ri][ti]
                                : pass == supBase + 1 ? suppressNext_[ri][ti]
                                                      : noBits;
                    if ((rec >> s & 1u) != 0)
                    {
                        rec &= ~(std::uint64_t{1} << s);
                        continue;
                    }
                    if (r == w.scene && (erase_ >> t & 1u) != 0)
                    {
                        push(EngineEvent::Kind::ErasedStep, t, s, 0, 0, EngineEvent::kOriginLive, {}, r, pat);
                        continue;
                    }
                }
                if (! shouldFireStep(r, t, s, passIndex, 0u, pd->stepProb[static_cast<std::size_t>(s)][ti],
                                     pd->stepCond[static_cast<std::size_t>(s)][ti]))
                    continue;
                const int frame = frameAt(at, p0, ppf);
                if (frame < 0 || frame >= frameEnd)
                    continue;
                notes::NoteEvent e{};
                e.rack = static_cast<std::uint8_t>(r);
                e.track = static_cast<std::uint8_t>(t);
                e.velocity = c.velocity;
                e.semitones = 0;
                e.kind = c.kind;
                e.source = notes::NoteSource::Sequencer;
                e.frame = static_cast<std::uint8_t>(frame);
                e.ducks = c.kind != notes::NoteKind::LockOnly;
                e.locks = pd->lockOf(c);
                const float gate = c.kind == notes::NoteKind::LockOnly ? 0.0f : gateOf(gates[ti], e.locks);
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
}

// ---- recording ----

void Sequencer::onLiveHit(const notes::NoteEvent& e, bool pitched) noexcept
{
    if (! armed_ || e.kind != notes::NoteKind::On)
        return;
    const bool repeat = e.source == notes::NoteSource::Repeat;
    if (e.source != notes::NoteSource::Pad && e.source != notes::NoteSource::Midi && ! repeat)
        return; // SEQ-016: pad and MIDI hits are recorded, and the touch strip's REPEAT hits (ours, RIB-008)
    const int rack = e.rack & kSceneMask;
    const int track = e.track & kTrackMask;
    // A pitched hit (a MIDI note, a SCALE pad or the touch strip's REPEAT of a held SCALE pad) keeps its semitones;
    // a SLICE-mode hit keeps its slice lock index.
    std::int8_t slice = -1;
    constexpr int kSliceSlot = static_cast<int>(model::LockSlot::Slice);
    if (e.locks != nullptr && (e.locks->mask & (std::uint64_t{1} << kSliceSlot)) != 0 && e.locks->values != nullptr)
    {
        const float raw = e.locks->values[kSliceSlot];
        if (raw >= -0.5f && raw <= static_cast<float>(base::kStepsPerPattern))
        {
            const int s = static_cast<int>(model::trackloop::floorExact(static_cast<double>(raw) + 0.5));
            if (s >= 0 && s < base::kStepsPerPattern)
                slice = static_cast<std::int8_t>(s);
        }
    }
    const RecordPitch pitch{pitched, pitched ? e.semitones : std::int8_t{0}, slice};
    // A repeat is recorded into the running pass only: it never starts the transport or fills a count-in. Its
    // recordFrames is 0, or (a quantised pad press played late) back to the grid line it belongs to.
    if (repeat && (! playing_ || preCount_))
        return;
    const std::uint8_t origin = repeat ? EngineEvent::kOriginRepeat : EngineEvent::kOriginLive;
    const int recScene = concurrentRacks_ ? rack : cur_.scene;
    const int recPattern = concurrentRacks_ ? activePattern(rack, track) : cur_.pattern;
    if (preCount_)
    {
        // SEQ-044 (our choice): a hit late in the count-in (closer to step 1 than to the count-in's last grid point) is
        // recorded onto step 1 of the first pass, which starts at PPQ 0.
        const Where first{recScene, recPattern, 0.0, 0, true};
        const double hit = p0_ + (e.frame + e.recordFrames) * ppf_; // where it was heard
        record(track, e.velocity, hit, first, true, EngineEvent::kOriginLive, pitch);
        return;
    }
    if (! playing_)
    {
        if (! padStarts_)
            return;
        // SEQ-047: the first hit while stopped starts the transport and is recorded on step 1 (it sounded now, so
        // step 1 must not sound again when the pass starts).
        startRequest_ = true;
        suppress_[static_cast<std::size_t>(recScene & kSceneMask)][static_cast<std::size_t>(track)] |= 1u;
        push(EngineEvent::Kind::RecordedHit, track, 0, e.velocity, 0, EngineEvent::kOriginLive, pitch, recScene,
             recPattern);
        return;
    }
    // Where the hit was heard (a pad's recordFrames: the output latency back, Engine::heardOffset), not where the
    // render is when the engine takes it.
    const int at = e.frame + e.recordFrames;
    const double hit = p0_ + at * ppf_;
    const bool before = boundary_ && at < boundaryFrame_; // recorded into the old pattern's grid
    if (! before && hasOlder_ && cur_.first && hit < cur_.start - kEpsPpq)
    {
        record(track, e.velocity, hit, older_, false, origin, pitch); // heard before the switch
        return;
    }
    Where target = before ? prev_ : cur_;
    if (concurrentRacks_)
    {
        const int targetPat =
            before ? prevTrackPattern_[static_cast<std::size_t>(rack)][static_cast<std::size_t>(track)] : recPattern;
        target.concurrentBg = (recScene != target.scene || targetPat != target.pattern);
        target.scene = recScene;
        target.pattern = targetPat;
    }
    record(track, e.velocity, hit, target, ! before, origin, pitch);
}

void Sequencer::record(int track, int velocity, double hitPpq, const Where& w, bool current, std::uint8_t origin,
                       RecordPitch pitch) noexcept
{
    const PatternData* pd = installed(w.scene, w.pattern);
    if (pd != nullptr && ((pd->ownGridMask >> (track & kTrackMask)) & 1u) != 0)
    {
        recordOwn(track, velocity, hitPpq, w, current, origin, pitch, *pd);
        return;
    }
    const int len = pd != nullptr && pd->length > 0 ? pd->length : kDefaultLength;
    const long long gridBase = w.concurrentBg ? concurrentGridBase(w.start) : 0LL;
    const double steps = static_cast<double>(gridBase) + (hitPpq - w.start) / kStepPpq;
    // Before the run's first step (the count-in's end, the sub-frame before a RESTART boundary): quantised as the end
    // of a "pass −1", kept only when it lands on step 1 (wrapped); up to one step early. In a later pass a hit before
    // the pass start (heard before the wrap, taken after it) is the previous pass's: the grid continues.
    const bool early = steps < 0.0 && w.first;
    if (early && steps < -1.0)
        return;
    const long long passStartIdx =
        early ? -static_cast<long long>(len) : model::trackloop::floorExact(steps / len) * static_cast<long long>(len);
    const double pos = steps - static_cast<double>(passStartIdx); // 0 ≤ pos < len
    const double swingSteps = swing_ / kStepPpq;
    const auto q = quantizeHit(pos, len, gridIn24ths(quantize_, len), swingSteps);
    if (early && ! q.wrapped)
        return; // closer to the count-in than to step 1: nothing to record into

    // When does the stored trigger play? (in steps from this pass's start; a wrapped one in the next pass)
    const bool offsetLocked = q.offset24 != 0; // the recorder writes an OFF SET lock only for a non-zero offset
    const auto ri = static_cast<std::size_t>(w.scene & kSceneMask);
    const auto ti = static_cast<std::size_t>(track & kTrackMask);
    const auto& offsets = trackOffset_[ri];
    const int off = offsetLocked ? q.offset24 : offsets[ti];
    const double plays = (q.wrapped ? len : 0) + q.step + ((q.step & 1) != 0 ? swingSteps : 0.0) +
                         static_cast<double>(off) / kOffsetsPerStep;
    if (current && plays > pos + 1e-9 && ! (early && plays < len)) // (early: a negative offset never plays in pass 0)
    {
        const long long n = passStartIdx + q.step + (q.wrapped ? len : 0); // its grid index
        const long long hitPass = w.concurrentBg ? floorDiv(passStartIdx, len) : (w.pass + floorDiv(passStartIdx, len));
        const long long pass = w.concurrentBg ? floorDiv(n, len) : (w.pass + floorDiv(n, len));
        advancePass(w.scene, track, hitPass);
        const long long supBase = supBase_[ri][ti];
        if (q.step < 0 || q.step >= 64)
            return;
        const auto bit = std::uint64_t{1} << q.step;
        if (pass == supBase)
            suppress_[ri][ti] |= bit;
        else if (pass == supBase + 1)
            suppressNext_[ri][ti] |= bit;
    }
    push(EngineEvent::Kind::RecordedHit, track, q.step, velocity, q.offset24, origin, pitch, w.scene, w.pattern);
}
} // namespace engine::seq
