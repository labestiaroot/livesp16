#include "app/AudioBeatSync.h"

#include "base/Limits.h"
#include "base/os/Poller.h"
#include "base/rt/CaptureHub.h"
#include "base/threads/Spawn.h"
#include "engine/Engine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace app
{
namespace
{
using services::analysis::BeatTracker;
using engine::midi_rt::BeatGrid;
constexpr int kChunk = base::capture::CaptureRing::kMaxWrite; // frames per read
} // namespace

AudioBeatSync::AudioBeatSync(engine::Engine& engine, const base::threads::ThreadMap& map) noexcept
    : engine_(engine), map_(map)
{
}

AudioBeatSync::~AudioBeatSync() { stop(); }

double AudioBeatSync::roundTrip(int afsLatency, int leadFrames, int periodFrames) noexcept
{
    if (afsLatency > 0)
        return afsLatency;
    const int period = periodFrames > 0 ? periodFrames : engine::kBlockFrames;
    const int lead = leadFrames > 0 ? leadFrames : 2 * period; // the MIDI clock's default for an unknown latency
    return static_cast<double>(lead + period + engine::kBlockFrames);
}

base::Result<void> AudioBeatSync::start()
{
    stop();
    BeatTracker::Options o;
    o.sampleRate = base::kEngineRate;
    tracker_ = std::make_unique<BeatTracker>(o);
    stopping_.store(false);
    engine_.acquireInputTap();
    auto t = base::threads::spawn(map_, base::threads::Role::BeatSync, [this] { loop(); }, "beat_sync");
    if (! t.ok())
    {
        engine_.releaseInputTap();
        return base::Result<void>::failure("AUDIO IN sync: cannot start its thread", t.error().detail);
    }
    thread_ = std::move(t.value());
    return {};
}

void AudioBeatSync::stop() noexcept
{
    if (! thread_.joinable())
        return;
    stopping_.store(true, std::memory_order_release);
    stop_.signal();
    thread_.join();
    thread_ = base::os::Thread {};
    engine_.releaseInputTap();
    engine_.midi().hub().publishAudioGrid({}); // nothing followed any more
    state_.store(static_cast<std::uint8_t>(State::Searching), std::memory_order_relaxed);
    bpm_.store(0.0f, std::memory_order_relaxed);
    bar_.store(false, std::memory_order_relaxed);
}

AudioBeatSync::Status AudioBeatSync::status() const noexcept
{
    Status s;
    s.state = static_cast<State>(state_.load(std::memory_order_relaxed));
    s.bpm = bpm_.load(std::memory_order_relaxed);
    s.bar = bar_.load(std::memory_order_relaxed);
    return s;
}

void AudioBeatSync::loop() noexcept
{
    auto& tracker = *tracker_;
    const auto& tap = engine_.inputTap();
    auto& hub = engine_.midi().hub();
    std::vector<float> l(static_cast<std::size_t>(kChunk)), r(static_cast<std::size_t>(kChunk));
    base::os::Poller poller;
    poller.add(stop_.nativeHandle(), base::os::kReadable, 0);
    std::array<base::os::PollReady, 1> ready {};

    Timing timing;
    std::int64_t next = tap.head();
    timing.tapBase = next;
    timing.origin = engine_.inputTapOrigin();
    std::uint32_t seenSeq = tracker.seq() - 1, seenMarks = markRequest_.load(std::memory_order_relaxed);
    double published = -1.0; // the last published beat frame (republished when the timing moves it)
    bool barValid = false;
    std::int64_t barOne = 0; // the beat index of a beat 1
    std::uint32_t barGeneration = 0;
    const auto restart = [&](std::int64_t from)
    {
        tracker.reset();
        next = timing.tapBase = from;
        barValid = false;
    };

    while (! stopping_.load(std::memory_order_acquire))
    {
        poller.wait(ready, kPollNs);
        stop_.consume();
        // What came in since: the tap's frames in order, starting over after a gap.
        for (;;)
        {
            const std::int64_t head = tap.head();
            if (next < tap.oldest())
                restart(tap.oldest()); // stalled longer than the tap holds
            const int n = static_cast<int>(std::min<std::int64_t>(head - next, kChunk));
            if (n <= 0)
                break;
            const std::int64_t origin = engine_.inputTapOrigin();
            if (! tap.read(next, n, l.data(), r.data()))
            {
                restart(tap.oldest());
                continue;
            }
            if (origin != timing.origin)
            {
                timing.origin = origin; // the tap started again (it never stops while we hold it: the first block)
                restart(next);
            }
            tracker.push(l.data(), r.data(), static_cast<std::size_t>(n));
            next += n;
        }

        const auto& g = tracker.grid();
        // TAP while following: the grid beat heard now is beat 1.
        if (const auto marks = markRequest_.load(std::memory_order_relaxed); marks != seenMarks)
        {
            seenMarks = marks;
            if (g.state != State::Searching)
            {
                barValid = true;
                barOne = tracker.beatIndexNear(tracker.samplesPushed());
                barGeneration = g.generation;
                published = -1.0;
            }
        }
        if (barValid && g.generation != barGeneration)
            barValid = false; // a new grid: its beats count from elsewhere

        const auto feed = engine_.uiFeed();
        timing.latency = roundTrip(feed.afsLatency, feed.leadFrames, feed.periodFrames);
        timing.offsetFrames = offsetMs_.load(std::memory_order_relaxed) * base::kEngineRate / 1000.0;
        BeatGrid out;
        if (g.state != State::Searching && g.bpm > 0.0)
        {
            out.valid = true;
            out.bpm = g.bpm;
            out.holding = g.state == State::Holding;
            out.beatFrame = renderFrameOf(g.beatSample, timing);
            out.mode = barValid ? BeatGrid::Bar : BeatGrid::Beat;
            if (barValid)
                out.beatInBar = static_cast<int>(((g.beatIndex - barOne) % 4 + 4) % 4) + 1;
        }
        if (tracker.seq() != seenSeq || out.beatFrame != published)
        {
            seenSeq = tracker.seq();
            published = out.beatFrame;
            hub.publishAudioGrid(out);
        }
        state_.store(static_cast<std::uint8_t>(g.state), std::memory_order_relaxed);
        bpm_.store(out.valid ? static_cast<float>(g.bpm) : 0.0f, std::memory_order_relaxed);
        bar_.store(barValid, std::memory_order_relaxed);
    }
}
} // namespace app
