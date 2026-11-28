#include "engine/sequencer/Sequencer128.h"

#include <algorithm>
#include <cmath>

namespace engine::sequencer
{
// ================================================================================================ ClipMatrix ====

void ClipMatrix::prepare() noexcept
{
    for (auto& tr : clips_)
        for (auto& c : tr)
            c = {};
    for (auto& tr : launchAtPpq_)
        tr.fill(-1.0);
}

double ClipMatrix::quantizeGrid(LaunchQuantize q) noexcept
{
    switch (q)
    {
    case LaunchQuantize::Free:
        return 0.0;
    case LaunchQuantize::Step16:
        return 0.25;
    case LaunchQuantize::Beat:
        return 1.0;
    case LaunchQuantize::Bar:
        return 4.0;
    case LaunchQuantize::Bar2:
        return 8.0;
    case LaunchQuantize::Bar4:
        return 16.0;
    }
    return 4.0;
}

void ClipMatrix::configureClip(int track, int slot, const ClipSlotState& state) noexcept
{
    if (track < 0 || track >= kTracks || slot < 0 || slot >= kMaxClipsPerTrack)
        return;
    ClipSlotState s = state;
    s.group = slot < kSplitGroupSize ? 0 : 1;
    s.followAfterCycles = static_cast<std::uint8_t>(std::clamp<int>(state.followAfterCycles, 1, 64));
    clips_[static_cast<std::size_t>(track)][static_cast<std::size_t>(slot)] = s;
}

bool ClipMatrix::launchClip(int track, int slot, double currentPpq) noexcept
{
    if (track < 0 || track >= kTracks || slot < 0 || slot >= kMaxClipsPerTrack)
        return false;
    const auto ti = static_cast<std::size_t>(track);
    const auto si = static_cast<std::size_t>(slot);
    auto& c = clips_[ti][si];
    if (! c.populated)
        return false;

    const double grid = quantizeGrid(c.quantize);
    if (grid <= 0.0)
    {
        if (mode_ == MatrixMode::Exclusive)
        {
            for (int k = 0; k < kMaxClipsPerTrack; ++k)
                if (k != slot)
                {
                    if (c.legato && clips_[ti][static_cast<std::size_t>(k)].playing)
                        c.phasePpq = clips_[ti][static_cast<std::size_t>(k)].phasePpq;
                    clips_[ti][static_cast<std::size_t>(k)].playing = false;
                    clips_[ti][static_cast<std::size_t>(k)].queued = false;
                }
        }
        else
        {
            // Split 8+8 polyphonic: at most 8 concurrent active clips per group (8 + 8 = 16).
            int groupPlaying = 0;
            int oldest = -1;
            for (int k = 0; k < kMaxClipsPerTrack; ++k)
            {
                const auto& other = clips_[ti][static_cast<std::size_t>(k)];
                if (other.group == c.group && other.playing)
                {
                    ++groupPlaying;
                    if (oldest < 0)
                        oldest = k;
                }
            }
            if (! c.playing && groupPlaying >= kSplitGroupSize && oldest >= 0)
                clips_[ti][static_cast<std::size_t>(oldest)].playing = false;
        }
        c.playing = true;
        c.queued = false;
        launchAtPpq_[ti][si] = -1.0;
        return true;
    }

    const double nextBoundary = std::ceil((currentPpq + 1e-9) / grid) * grid;
    c.queued = true;
    launchAtPpq_[ti][si] = nextBoundary;
    return true;
}

void ClipMatrix::stopClip(int track, int slot) noexcept
{
    if (track < 0 || track >= kTracks || slot < 0 || slot >= kMaxClipsPerTrack)
        return;
    clips_[static_cast<std::size_t>(track)][static_cast<std::size_t>(slot)].playing = false;
    clips_[static_cast<std::size_t>(track)][static_cast<std::size_t>(slot)].queued = false;
    launchAtPpq_[static_cast<std::size_t>(track)][static_cast<std::size_t>(slot)] = -1.0;
}

void ClipMatrix::advance(double ppqStart, double ppqEnd) noexcept
{
    if (ppqEnd <= ppqStart)
        return;
    const double delta = ppqEnd - ppqStart;
    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        double activePhase = 0.0;
        for (int k = 0; k < kMaxClipsPerTrack; ++k)
            if (clips_[ti][static_cast<std::size_t>(k)].playing)
            {
                activePhase = clips_[ti][static_cast<std::size_t>(k)].phasePpq;
                break;
            }
        for (int s = 0; s < kMaxClipsPerTrack; ++s)
        {
            const auto si = static_cast<std::size_t>(s);
            auto& c = clips_[ti][si];
            if (c.queued && launchAtPpq_[ti][si] >= 0.0 && ppqEnd >= launchAtPpq_[ti][si])
            {
                if (mode_ == MatrixMode::Exclusive)
                    for (int k = 0; k < kMaxClipsPerTrack; ++k)
                        if (k != s)
                            clips_[ti][static_cast<std::size_t>(k)].playing = false;
                if (c.legato)
                    c.phasePpq = activePhase;
                else
                    c.phasePpq = 0.0;
                c.playing = true;
                c.queued = false;
                launchAtPpq_[ti][si] = -1.0;
            }
            if (c.playing)
                c.phasePpq += delta;
        }
    }
}

int ClipMatrix::activeCount(int track) const noexcept
{
    if (track < 0 || track >= kTracks)
        return 0;
    int count = 0;
    for (const auto& c : clips_[static_cast<std::size_t>(track)])
        if (c.playing)
            ++count;
    return count;
}

bool ClipMatrix::isPlaying(int track, int slot) const noexcept
{
    if (track < 0 || track >= kTracks || slot < 0 || slot >= kMaxClipsPerTrack)
        return false;
    return clips_[static_cast<std::size_t>(track)][static_cast<std::size_t>(slot)].playing;
}

// =============================================================================================== Sequencer128 ====

void Sequencer128::prepare(double sampleRate) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    matrix_.prepare();
    reset();
}

void Sequencer128::reset() noexcept
{
    phasePpq_.fill(0.0);
    stepCursor_.fill(0);
    stepDirSign_.fill(1);
    prevStepFired_.fill(false);
    passCount_.fill(0);
    numEvents_ = 0;
    numMotion_ = 0;
    prng_ = 0xA5A55A5Au;
}

bool Sequencer128::setTrackLength(int track, int length) noexcept
{
    if (track < 0 || track >= kTracks || length < 1 || length > kMaxSteps128)
        return false;
    tracks_[static_cast<std::size_t>(track)].length = static_cast<std::uint8_t>(length);
    return true;
}

bool Sequencer128::setClockScale(int track, float scale) noexcept
{
    if (track < 0 || track >= kTracks || ! std::isfinite(scale) || scale < 0.125f || scale > 4.0f)
        return false;
    tracks_[static_cast<std::size_t>(track)].clockScale = scale;
    return true;
}

void Sequencer128::setDirection(int track, StepDirection dir) noexcept
{
    if (track < 0 || track >= kTracks)
        return;
    tracks_[static_cast<std::size_t>(track)].direction = dir;
}

bool Sequencer128::setStep(int track, int step, const Step128& s) noexcept
{
    if (track < 0 || track >= kTracks || step < 0 || step >= kMaxSteps128)
        return false;
    if (s.velocity > 127 || s.microTiming < -23 || s.microTiming > 23 || s.ratchetCount < 1 || s.ratchetCount > 16 ||
        s.probability > 100 || s.cycleA < 1 || s.cycleB < 1 || s.cycleA > s.cycleB || s.cycleB > 8)
        return false;
    tracks_[static_cast<std::size_t>(track)].steps[static_cast<std::size_t>(step)] = s;
    return true;
}

bool Sequencer128::setMotionLane(int track, int lane, const MotionLane128& m) noexcept
{
    if (track < 0 || track >= kTracks || lane < 0 || lane >= kMotionLanes)
        return false;
    MotionLane128 sanitized = m;
    for (float& v : sanitized.values)
    {
        if (! std::isfinite(v))
            return false;
        v = std::clamp(v, 0.0f, 1.0f);
    }
    tracks_[static_cast<std::size_t>(track)].motion[static_cast<std::size_t>(lane)] = sanitized;
    return true;
}

bool Sequencer128::generateEuclidean(int track, int pulses, int steps, int rotation, std::uint8_t velocity) noexcept
{
    if (track < 0 || track >= kTracks || steps < 1 || steps > kMaxSteps128 || pulses < 0 || pulses > steps ||
        velocity > 127)
        return false;
    auto& pat = tracks_[static_cast<std::size_t>(track)];
    pat.length = static_cast<std::uint8_t>(steps);
    for (int i = 0; i < steps; ++i)
    {
        // Bresenham Euclidean distribution rotated by `rotation` without heap allocation.
        const int shifted = ((i - rotation) % steps + steps) % steps;
        const bool hit = pulses > 0 && ((shifted * pulses) % steps) < pulses;
        auto& cell = pat.steps[static_cast<std::size_t>(i)];
        cell.velocity = hit ? velocity : 0;
        cell.kind = trigger::TriggerKind::Full;
        cell.ratchetCount = 1;
        cell.condition = TrigCondition::Always;
        cell.probability = 100;
    }
    return true;
}

bool Sequencer128::evaluateCondition(const Step128& s, int track, long long pass) noexcept
{
    const auto ti = static_cast<std::size_t>(track);
    switch (s.condition)
    {
    case TrigCondition::Always:
        return true;
    case TrigCondition::Probability:
    {
        if (s.probability >= 100)
            return true;
        if (s.probability == 0)
            return false;
        prng_ ^= prng_ << 13;
        prng_ ^= prng_ >> 17;
        prng_ ^= prng_ << 5;
        return static_cast<int>(prng_ % 100u) < static_cast<int>(s.probability);
    }
    case TrigCondition::CycleAofB:
    {
        const int b = std::clamp<int>(s.cycleB, 1, 8);
        const int a = std::clamp<int>(s.cycleA, 1, b);
        return static_cast<int>(pass % b) + 1 == a;
    }
    case TrigCondition::Fill:
        return fillActive_;
    case TrigCondition::NotFill:
        return ! fillActive_;
    case TrigCondition::First:
        return pass == 0;
    case TrigCondition::NotFirst:
        return pass > 0;
    case TrigCondition::Pre:
        return prevStepFired_[ti];
    case TrigCondition::NotPre:
        return ! prevStepFired_[ti];
    }
    return true;
}

int Sequencer128::nextDirectionalStep(int track, int length) noexcept
{
    const auto ti = static_cast<std::size_t>(track);
    const int cur = stepCursor_[ti];
    switch (tracks_[ti].direction)
    {
    case StepDirection::Forward:
    {
        const int next = (cur + 1) % length;
        if (next == 0)
            ++passCount_[ti];
        stepCursor_[ti] = next;
        return cur;
    }
    case StepDirection::Reverse:
    {
        const int next = (cur - 1 + length) % length;
        if (cur == 0)
            ++passCount_[ti];
        stepCursor_[ti] = next;
        return cur;
    }
    case StepDirection::Pendulum:
    {
        if (length <= 1)
            return 0;
        int next = cur + stepDirSign_[ti];
        if (next >= length)
        {
            stepDirSign_[ti] = -1;
            next = length - 2;
        }
        else if (next < 0)
        {
            stepDirSign_[ti] = 1;
            next = 1;
            ++passCount_[ti];
        }
        stepCursor_[ti] = next;
        return cur;
    }
    case StepDirection::Random:
    {
        prng_ ^= prng_ << 13;
        prng_ ^= prng_ >> 17;
        prng_ ^= prng_ << 5;
        const int next = static_cast<int>(prng_ % static_cast<std::uint32_t>(length));
        stepCursor_[ti] = next;
        return cur;
    }
    }
    return cur;
}

void Sequencer128::process(double ppqStart, double ppqEnd, double bpm, bool playing) noexcept
{
    numEvents_ = 0;
    numMotion_ = 0;
    if (! playing || ppqEnd <= ppqStart)
        return;

    matrix_.advance(ppqStart, ppqEnd);
    const double deltaPpq = ppqEnd - ppqStart;
    constexpr double kStepPpq = 0.25;
    (void)bpm;

    for (int t = 0; t < kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        const auto& pat = tracks_[ti];
        const int len = std::clamp<int>(pat.length, 1, kMaxSteps128);
        const double oldP = phasePpq_[ti];
        const double newP = oldP + deltaPpq * static_cast<double>(pat.clockScale);
        phasePpq_[ti] = newP;

        const long long prevIdx = oldP == 0.0 ? -1 : static_cast<long long>(std::floor(oldP / kStepPpq));
        const long long nextIdx = static_cast<long long>(std::floor((newP - 1e-12) / kStepPpq));

        for (long long idx = prevIdx + 1; idx <= nextIdx; ++idx)
        {
            const long long passBefore = passCount_[ti];
            const int step = nextDirectionalStep(t, len);
            const Step128& cell = pat.steps[static_cast<std::size_t>(step)];

            // Emit Motion lanes for this step.
            const int nextStep = (step + 1) % len;
            for (int l = 0; l < kMotionLanes; ++l)
            {
                const auto& lane = pat.motion[static_cast<std::size_t>(l)];
                if (! lane.enabled || ! lane.targetParam.valid() || ! lane.active[static_cast<std::size_t>(step)])
                    continue;
                float val = lane.values[static_cast<std::size_t>(step)];
                if (lane.interp == MotionInterp::LinearSlide && lane.active[static_cast<std::size_t>(nextStep)])
                    val = 0.5f * (val + lane.values[static_cast<std::size_t>(nextStep)]);
                if (numMotion_ < kMaxMotionPerBlock)
                    motionOut_[static_cast<std::size_t>(numMotion_++)] = {lane.targetParam,
                                                                          static_cast<std::uint8_t>(t), val};
            }

            if (cell.velocity == 0)
            {
                prevStepFired_[ti] = false;
                continue;
            }
            const bool fired = evaluateCondition(cell, t, passBefore);
            prevStepFired_[ti] = fired;
            if (! fired)
                continue;

            const int ratchets = std::clamp<int>(cell.ratchetCount, 1, 16);
            const int baseFrame =
                std::clamp(static_cast<int>(std::llround(static_cast<double>(cell.microTiming) * 64.0 / 96.0)), 0,
                           kBlockFrames - 1);
            for (int r = 0; r < ratchets && numEvents_ < kMaxEventsPerBlock; ++r)
            {
                const int frame =
                    std::clamp(baseFrame + (r * (kBlockFrames - baseFrame)) / ratchets, 0, kBlockFrames - 1);
                const int vel = std::clamp(static_cast<int>(cell.velocity) - r * 4, 1, 127);
                const int semis = std::clamp(static_cast<int>(cell.noteSemitones) + r * cell.ratchetPitchStep, -48, 48);
                events_[static_cast<std::size_t>(numEvents_++)] = {static_cast<std::uint8_t>(t),
                                                                   static_cast<std::uint8_t>(step),
                                                                   static_cast<std::uint8_t>(frame),
                                                                   static_cast<std::uint8_t>(vel),
                                                                   cell.kind,
                                                                   static_cast<std::int8_t>(semis),
                                                                   r > 0};
            }
        }
    }
}
} // namespace engine::sequencer
