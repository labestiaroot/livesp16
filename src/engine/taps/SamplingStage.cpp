#include "engine/taps/SamplingStage.h"

#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/taps/Threshold.h"
#include "model/MusicTime.h"

namespace engine::taps
{
namespace
{
constexpr auto rx = std::memory_order_relaxed;
constexpr double kFallbackBpm = 120.0;
constexpr double kMsPerSecond = 1000.0;
} // namespace

void SamplingStage::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    live_.prepare(sampleRate_);
    state_ = RecState::Idle;
    start_ = end_ = cap_ = -1;
    stopRequested_ = false;
}

void SamplingStage::setSource(int code) noexcept
{
    if (! busy() && live_.state() != LiveState::Recording) // SMP-001: locked while recording
        source_ = static_cast<Source>(model::input::clampCode(code));
}

void SamplingStage::install(CaptureHub* hub) noexcept
{
    if (hub == hub_)
        return;
    const bool replaced = hub_ != nullptr; // the first hub keeps a REC / arm of this same block (same drain)
    hub_ = hub;
    if (replaced || hub == nullptr)
    {
        state_ = busy() ? RecState::Cancelled : state_;
        start_ = end_ = cap_ = -1;
        stopRequested_ = false;
        live_.reset();
    }
    statusDirty_ = true;
}

void SamplingStage::rec(bool on, int scene, int track) noexcept
{
    if (on)
    {
        if (busy())
            return; // (without a hub the take waits in standby: the services post the hub first, same drain)
        ++seq_;
        takeSource_ = live_.state() == LiveState::Recording ? ringSource_ : source_;
        ringSource_ = takeSource_;
        takeThreshold_ = threshold_;
        takeBars_ = lengthBars_;
        takeBeats_ = kQuantizeBeats[static_cast<std::size_t>(quantize_)];
        takeScene_ = scene & (kScenes - 1);
        takeTrack_ = track & (kTracks - 1);
        start_ = end_ = cap_ = -1;
        stopRequested_ = false;
        state_ = RecState::Standby;
        statusDirty_ = true;
        return;
    }
    if (state_ == RecState::Standby)
    {
        state_ = RecState::Cancelled;
        statusDirty_ = true;
    }
    else if (state_ == RecState::Recording)
        stopRequested_ = true;
}

void SamplingStage::drop(int scene, int track) noexcept
{
    if (! busy() || (scene & (kScenes - 1)) != takeScene_ || (track & (kTracks - 1)) != takeTrack_)
        return; // a take that already ended (Done) is kept: the drop came too late
    state_ = RecState::Cancelled;
    stopRequested_ = false;
    statusDirty_ = true;
}

void SamplingStage::publishTake() noexcept
{
    if (hub_ == nullptr)
        return;
    auto& s = hub_->status;
    s.takeStart.store(start_, rx);
    s.takeEnd.store(end_, rx);
    s.takeChannels.store(isMonoSource(takeSource_) ? 1 : 2, rx);
    s.takeTrack.store(takeTrack_, rx);
    s.takeScene.store(takeScene_, rx);
    s.takeBars.store(takeBars_, rx);
    s.takeQuantize.store(takeBeats_, rx);
    s.takeSeq.store(seq_, rx);
    s.state.store(static_cast<std::int32_t>(state_), std::memory_order_release);
    statusDirty_ = false;
}

void SamplingStage::input(BlockBuffers& b) noexcept
{
    input_.process(b);
    // The monitored input (INPUT MONITOR, the input meter, BPM detection): the SOURCE's channels, the unit's LINE IN
    // while it resamples. A mono SOURCE is heard on both sides; a missing channel = no input.
    const auto c = model::input::decode(isResample(source_) ? kSourceLineIn : source_);
    monitorL_ = c.left;
    monitorR_ = c.right;
    b.inputL = b.inputs[static_cast<std::size_t>(c.left)];
    b.inputR = b.inputs[static_cast<std::size_t>(c.right)];
    if (b.inputL == nullptr || b.inputR == nullptr)
        b.inputL = b.inputR = nullptr;
}

void SamplingStage::schedule(const BlockContext& ctx, const BlockBuffers::Timing& timing,
                             const seq::ScenePatternSwitcher& switcher, notes::NoteRouter* router) noexcept
{
    if (hub_ == nullptr)
        return;
    const int frame = boundaryFrame(ctx, timing, switcher.unit(), switcher.currentLength());
    live_.schedule(ctx, frame, hub_->ring.head(), latencyFor(ringSource_), router, &hub_->status);
    // REC QUANTIZE: the take's boundary in this block (capture() starts it there) and the countdown for the UI.
    gridFrame_ = -1;
    if (state_ == RecState::Standby && takeBeats_ > 0)
    {
        double left = -1.0;
        gridFrame_ = gridFrame(ctx, timing, static_cast<double>(takeBeats_), switcher.currentLength(), left);
        const float leftF = static_cast<float>(left);
        if (hub_->status.startInBeats.load(rx) != leftF)
            hub_->status.startInBeats.store(leftF, rx);
    }
}

void SamplingStage::capture(const BlockContext& ctx, const BlockBuffers& b, const float* tapL, const float* tapR,
                            int startFrame) noexcept
{
    if (hub_ == nullptr)
        return;
    // The SOURCE block (SMP-001): fixed while a take records (sampling or live).
    if (! busy() && live_.state() != LiveState::Recording)
        ringSource_ = source_;
    const float* l = zeros_.data();
    const float* r = zeros_.data();
    if (isResample(ringSource_))
    {
        if (tapL != nullptr)
        {
            l = tapL;
            r = tapR != nullptr ? tapR : tapL;
        }
    }
    else
    {
        // The SOURCE's channels (both the same for a mono one); a missing channel records silence.
        const auto c = model::input::decode(ringSource_);
        const float* inL = b.inputs[static_cast<std::size_t>(c.left)];
        const float* inR = b.inputs[static_cast<std::size_t>(c.right)];
        if (inL != nullptr && inR != nullptr)
        {
            l = inL;
            r = inR;
        }
    }
    auto& ring = hub_->ring;
    const std::int64_t head = ring.head(); // ring index of this block's frame 0
    ring.write(l, r, kBlockFrames);
    const std::int64_t after = head + kBlockFrames;
    const double bpm = ctx.bpm > 0.0 ? ctx.bpm : kFallbackBpm;

    if (state_ == RecState::Standby)
    {
        std::int64_t start = -1;
        if (takeBeats_ > 0)
        {
            if (gridFrame_ >= 0)
                start = head + gridFrame_ + latencyFor(takeSource_);
        }
        else if (takeThreshold_ == kThresholdOff)
            start = head;
        else if (takeThreshold_ == kThresholdPlay)
        {
            if (ctx.startedThisBlock && ctx.playing)
                start = head + startFrame + latencyFor(takeSource_);
        }
        else if (const int f = firstAbove(l, r, kBlockFrames, thresholdGain(takeThreshold_)); f >= 0)
        {
            const auto pre = static_cast<std::int64_t>(preRollMs_ * sampleRate_ / kMsPerSecond + 0.5);
            start = head + f - pre;
            const std::int64_t oldest = ring.oldest();
            start = start < oldest ? oldest : start;
        }
        if (start >= 0)
        {
            start_ = start;
            state_ = RecState::Recording;
            const auto maxEnd = start_ + static_cast<std::int64_t>(kMaxTakeSeconds * sampleRate_);
            if (takeBars_ > 0)
            {
                const double beats = takeBars_ * model::musictime::kQuartersPerBar;
                end_ = start_ + beatsToFrames(beats, bpm, sampleRate_);
                end_ = end_ < maxEnd ? end_ : maxEnd;
                cap_ = end_;
            }
            else
                cap_ = start_ + static_cast<std::int64_t>(kOffSeconds * sampleRate_);
            hub_->status.takeBpm.store(static_cast<float>(bpm), rx);
            statusDirty_ = true;
        }
    }
    if (state_ == RecState::Recording)
    {
        if (stopRequested_)
        {
            const bool synced = takeThreshold_ == kThresholdPlay || takeBeats_ > 0; // a synced start's latency
            const std::int64_t now = head + (synced ? latencyFor(takeSource_) : 0);
            const std::int64_t end = now > start_ ? now : start_ + 1;
            end_ = end_ >= 0 && end_ < end ? end_ : end;
            stopRequested_ = false;
            statusDirty_ = true;
        }
        if (end_ < 0 && cap_ >= 0 && after >= cap_) // REC LENGTH OFF ran to its limit
        {
            end_ = cap_;
            statusDirty_ = true;
        }
        if (end_ >= 0 && after >= end_)
        {
            state_ = RecState::Done;
            statusDirty_ = true;
        }
    }
    if (statusDirty_)
        publishTake();
    live_.afterWrite(after, &hub_->status);

    // Meters and liveness (SMP-003).
    auto& s = hub_->status;
    const float peakL = input_.peak(monitorL_);
    const float peakR = input_.peak(monitorR_);
    if (s.peakL.load(rx) != peakL)
        s.peakL.store(peakL, rx);
    if (s.peakR.load(rx) != peakR)
        s.peakR.store(peakR, rx);
    if (input_.clipped(monitorL_) || input_.clipped(monitorR_))
        s.clips.store(s.clips.load(rx) + 1, rx);
    const std::int32_t lat = latencyFor(ringSource_);
    if (s.latency.load(rx) != lat)
        s.latency.store(lat, rx);
    const std::int32_t ringCh = isMonoSource(ringSource_) ? 1 : 2;
    if (s.ringChannels.load(rx) != ringCh)
        s.ringChannels.store(ringCh, rx);
    s.blocks.store(s.blocks.load(rx) + 1, std::memory_order_release);
}
} // namespace engine::taps
