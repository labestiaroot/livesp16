#include "engine/taps/LiveSampler.h"

#include "engine/notes/NoteRouter.h"
#include "engine/voice/PlaybackParams.h"

namespace engine::taps
{
namespace
{
constexpr double kEps = 1e-9;
constexpr double kSecondsPerMinute = 60.0;
constexpr double kFallbackBpm = 120.0; // a context without a tempo (tests)
constexpr std::uint32_t kSeqMask = 0xFFFFFFu; // a take's seq travels as a float-exact 24-bit value

double ceilTo(double x, double unit) noexcept // smallest multiple of unit ≥ x (x ≥ −unit)
{
    const double q = x / unit;
    auto i = static_cast<std::int64_t>(q);
    if (static_cast<double>(i) < q - kEps)
        ++i;
    return static_cast<double>(i) * unit;
}

int frameIn(const BlockContext& ctx, double at) noexcept // the block frame of PPQ `at`, −1 = not in this block
{
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (at >= p1)
        return -1;
    const double ppf = (p1 - p0) / static_cast<double>(ctx.frames > 0 ? ctx.frames : kBlockFrames);
    const double f = (at - p0) / ppf + 1e-6;
    const int frame = f <= 0.0 ? 0 : static_cast<int>(f);
    return frame < kBlockFrames ? frame : -1;
}

double passQuarters(int patternSteps) noexcept
{
    return static_cast<double>(patternSteps > 0 ? patternSteps : seq::kDefaultLength) * seq::kQuartersPerStep;
}
} // namespace

int boundaryFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, seq::SwitchUnit unit,
                  int patternSteps) noexcept
{
    if (! ctx.playing || timing.preCount)
        return -1;
    if (timing.boundary.has) // a queued scene / pattern switch lands in this block: its frame is the boundary
        return timing.boundary.frame;
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (! (p1 > p0))
        return -1;
    if (unit == seq::SwitchUnit::Off)
        return 0;
    const double ps = timing.patternStartPpq;
    const double pass = passQuarters(patternSteps);
    // The pre-roll of a pre-count start (p0 < 0 < p1): the boundary is the pass start.
    const double rel = p0 - ps < 0.0 ? 0.0 : p0 - ps;
    double b = 0.0;
    if (unit == seq::SwitchUnit::Pattern)
        b = rel <= kEps ? 0.0 : pass;
    else
    {
        b = ceilTo(rel, seq::unitQuarters(unit, pass));
        b = b < pass ? b : pass;
    }
    return frameIn(ctx, ps + b);
}

int gridFrame(const BlockContext& ctx, const BlockBuffers::Timing& timing, double beats, int patternSteps,
              double& beatsLeft) noexcept
{
    beatsLeft = -1.0;
    if (! ctx.playing || timing.preCount)
        return -1;
    if (timing.boundary.has)
    {
        beatsLeft = 0.0;
        return timing.boundary.frame;
    }
    const double p0 = ctx.ppqStart, p1 = ctx.ppqEnd;
    if (! (p1 > p0) || beats <= 0.0)
        return -1;
    const double ps = timing.patternStartPpq;
    const double pass = passQuarters(patternSteps);
    const double rel = p0 - ps < 0.0 ? 0.0 : p0 - ps; // a pre-count start's pre-roll: the pass start
    double b = ceilTo(rel, beats);
    b = b < pass ? b : pass;
    const double at = ps + b;
    beatsLeft = at - p0 > 0.0 ? at - p0 : 0.0;
    return frameIn(ctx, at);
}

std::int64_t beatsToFrames(double beats, double bpm, double sampleRate) noexcept
{
    if (bpm <= 0.0 || beats <= 0.0)
        return 0;
    return static_cast<std::int64_t>(beats * kSecondsPerMinute / bpm * sampleRate + 0.5);
}

void LiveSampler::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    maxFrames_ = static_cast<std::int64_t>(kMaxLiveSeconds * sampleRate_);
    reset();
}

void LiveSampler::reset() noexcept
{
    state_ = LiveState::Idle;
    take_ = {};
    loopFrame_ = -1;
    manual_ = false;
    statusDirty_ = true;
}

void LiveSampler::setMode(bool on) noexcept
{
    mode_ = on;
    if (! on && state_ == LiveState::Armed)
    {
        state_ = LiveState::Idle;
        statusDirty_ = true;
    }
}

void LiveSampler::setLengthIndex(int index) noexcept
{
    lengthIndex_ = index < 0 ? 0 : (index > kLiveManual ? kLiveManual : index);
}

void LiveSampler::arm(int scene, int track) noexcept
{
    if (state_ == LiveState::Recording)
        return; // one take at a time (the running one completes first)
    scene_ = scene & (kScenes - 1);
    take_.track = static_cast<std::uint8_t>(track & (kTracks - 1));
    state_ = LiveState::Armed;
    statusDirty_ = true;
}

void LiveSampler::disarm() noexcept
{
    if (state_ == LiveState::Armed)
        state_ = LiveState::Idle;
    else if (state_ == LiveState::Recording)
        take_.length = -1; // afterWrite() ends it at the current head
    statusDirty_ = true;
}

void LiveSampler::stopPlayback() noexcept
{
    if (state_ == LiveState::Looping)
    {
        state_ = LiveState::LoopPending;
        statusDirty_ = true;
    }
}

void LiveSampler::setNudge(std::int32_t frames) noexcept
{
    pendingNudge_ = frames;
    const std::int32_t m = margin_;
    const std::int32_t n = frames < -m ? -m : (frames > m ? m : frames);
    if (n != take_.nudge)
    {
        take_.nudge = n;
        if (state_ == LiveState::Looping)
            state_ = LiveState::LoopPending; // the loop restarts with the moved window at the next boundary
    }
    statusDirty_ = true;
}

void LiveSampler::takeReady(int track, std::uint32_t seq) noexcept
{
    if ((seq & kSeqMask) != (seq_ & kSeqMask) || (track & (kTracks - 1)) != take_.track)
        return;
    if (state_ == LiveState::Done && take_.loopAfterRec)
    {
        state_ = LiveState::LoopPending;
        statusDirty_ = true;
    }
}

void LiveSampler::unload(int track) noexcept
{
    if ((track & (kTracks - 1)) != take_.track)
        return;
    if (state_ == LiveState::LoopPending || state_ == LiveState::Looping)
    {
        state_ = LiveState::Done;
        statusDirty_ = true;
    }
}

void LiveSampler::schedule(const BlockContext& ctx, int frame, std::int64_t head, int latency,
                           notes::NoteRouter* router, CaptureStatus* status) noexcept
{
    if (frame >= 0 && state_ == LiveState::Armed && mode_)
    {
        bpm_ = ctx.bpm > 0.0 ? ctx.bpm : kFallbackBpm;
        manual_ = lengthIndex_ == kLiveManual && ! retro_;
        const double beats = lengthIndex_ < kLiveManual ? kLiveBeats[static_cast<std::size_t>(lengthIndex_)]
                                                        : kLiveBeats.back();
        bars_ = manual_ ? 0.0f : static_cast<float>(beats / model::musictime::kQuartersPerBar);
        const std::int64_t at = head + frame + latency;
        take_.length = manual_ ? maxFrames_ : beatsToFrames(beats, bpm_, sampleRate_);
        take_.start = retro_ ? at - take_.length : at;
        if (take_.start < 0)
            take_.start = 0;
        take_.loopAfterRec = loopAfterRec_;
        margin_ = static_cast<std::int32_t>(kSecondsPerMinute / bpm_ * sampleRate_ + 0.5);
        const std::int32_t m = margin_;
        take_.nudge = pendingNudge_ < -m ? -m : (pendingNudge_ > m ? m : pendingNudge_);
        ++seq_;
        state_ = LiveState::Recording;
        statusDirty_ = true;
    }
    else if (frame >= 0 && state_ == LiveState::LoopPending && router != nullptr)
    {
        // The window inside the take buffer, looped (the voice's playback lock slots).
        namespace ls = voice::lockslot;
        const auto start = static_cast<float>(margin_ + take_.nudge);
        lockValues_[ls::Start] = start;
        lockValues_[ls::LoopStart] = start;
        lockValues_[ls::Length] = static_cast<float>(take_.length);
        lockValues_[ls::Pitch] = 0.0f;
        lockValues_[ls::TimeStretch] = 0.0f;
        lockValues_[ls::Loop] = 1.0f;
        lockValues_[ls::Reverse] = 0.0f;
        locks_.mask = 0;
        for (const int s : ls::kPlaybackSlots)
            locks_.mask |= std::uint64_t {1} << s;
        locks_.values = lockValues_.data();
        locks_.change = lockChange_.data(); // Revert: the values belong to the loop note only
        notes::NoteEvent e;
        e.track = take_.track;
        e.velocity = 127; // lint-ok: full MIDI velocity
        e.kind = notes::NoteKind::On;
        e.source = notes::NoteSource::Sequencer;
        e.frame = static_cast<std::uint8_t>(frame);
        e.locks = &locks_;
        if (router->push(e))
        {
            loopFrame_ = head + frame;
            state_ = LiveState::Looping;
            statusDirty_ = true;
        }
    }
    if (statusDirty_)
    {
        publish(status);
        statusDirty_ = false;
    }
}

void LiveSampler::afterWrite(std::int64_t head, CaptureStatus* status) noexcept
{
    if (state_ != LiveState::Recording)
        return;
    if (take_.length < 0) // disarmed while recording: the take ends at the head (≥ 1 frame)
    {
        take_.length = head > take_.start ? head - take_.start : 1;
        if (manual_)
        {
            const double beats = static_cast<double>(take_.length) * bpm_ / (kSecondsPerMinute * sampleRate_);
            bars_ = static_cast<float>(beats / model::musictime::kQuartersPerBar);
        }
    }
    if (head >= take_.start + take_.length)
    {
        state_ = LiveState::Done;
        publish(status);
    }
}

void LiveSampler::publish(CaptureStatus* s) const noexcept
{
    if (s == nullptr)
        return;
    constexpr auto rx = std::memory_order_relaxed;
    s->liveStart.store(take_.start, rx);
    s->liveLength.store(take_.length, rx);
    s->liveTrack.store(take_.track, rx);
    s->liveScene.store(scene_, rx);
    s->liveNudge.store(take_.nudge, rx);
    s->liveMargin.store(margin_, rx);
    s->liveBpm.store(static_cast<float>(bpm_), rx);
    s->liveBars.store(bars_, rx);
    s->loopStartFrame.store(loopFrame_, rx);
    s->liveSeq.store(seq_, rx);
    s->liveState.store(static_cast<std::int32_t>(state_), std::memory_order_release);
}
} // namespace engine::taps
