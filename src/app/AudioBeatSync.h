// AUDIO IN sync (v2; SYNC SOURCE = AUDIO IN): the transport follows the beat of the monitored input, a DJ mixer or a
// drum machine on LINE IN (the sampler's SOURCE), through the same correction as PRO DJ LINK.
//
//   thread    Role::BeatSync, while AUDIO IN is the sync source (MidiHost starts and stops it): every kPollNs it reads
//             what the engine's input tap got since (the tap stays on while it runs), feeds
//             services::analysis::BeatTracker and publishes the grid through MidiHub::publishAudioGrid whenever it
//             changed. It falls behind only when it stalls longer than the tap holds (≈ 1.5 s): it then starts over.
//   timing    a beat the tracker heard at tap frame f was processed in the block that rendered engine frame
//             f + Engine::inputTapOrigin(); the frame rendered on it, the one heard at the same time, is earlier by
//             the round trip from render to input: the analog filter loop's measured latency when it has one, else
//             the output latency + one capture period + the engine's one-block input delay. AUDIO IN OFFSET
//             (sync.audioOffset, ms) moves our beat later (+) or earlier (−) on top, for what the estimate misses.
//   bar       BEAT aligns the beats and keeps our bar; markDownbeat() (TAP on BPM/QUANTIZE while following) names the
//             beat heard now the bar's beat 1, and BAR aligns the bar from then on, until the tracker loses the grid
//             and acquires a new one.
//
// Threads: start / stop / settings on the message thread; status() any thread.
#pragma once

#include "base/Result.h"
#include "base/os/Event.h"
#include "base/os/Thread.h"
#include "services/analysis/BeatTracker.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace base::threads
{
class ThreadMap;
}
namespace engine
{
class Engine;
}

namespace app
{
class AudioBeatSync
{
public:
    static constexpr std::int64_t kPollNs = 10'000'000; // 10 ms
    using State = services::analysis::BeatTracker::State;

    AudioBeatSync(engine::Engine& engine, const base::threads::ThreadMap& map) noexcept;
    ~AudioBeatSync(); // stops
    AudioBeatSync(const AudioBeatSync&) = delete;
    AudioBeatSync& operator= (const AudioBeatSync&) = delete;

    base::Result<void> start();
    void stop() noexcept;
    bool running() const noexcept { return thread_.joinable(); }

    void setOffsetMs(int ms) noexcept { offsetMs_.store(ms, std::memory_order_relaxed); }
    void markDownbeat() noexcept { markRequest_.fetch_add(1, std::memory_order_relaxed); }

    struct Status
    {
        State state = State::Searching;
        float bpm = 0;      // the grid's tempo (0 while searching)
        bool bar = false;   // beat 1 is marked (BAR)
    };
    Status status() const noexcept;

    // The engine frame rendered on a beat the tracker heard at its input sample `sample` (exposed for tests).
    struct Timing
    {
        std::int64_t tapBase = 0;    // the tap frame of the tracker's sample 0
        std::int64_t origin = 0;     // Engine::inputTapOrigin()
        double latency = 0;          // render → input, frames
        double offsetFrames = 0;     // AUDIO IN OFFSET
    };
    static double renderFrameOf(double sample, const Timing& t) noexcept
    {
        return static_cast<double>(t.tapBase + t.origin) + sample - t.latency + t.offsetFrames;
    }
    // Render → input (frames): the analog filter loop's measured latency when there is one, else the estimate.
    static double roundTrip(int afsLatency, int leadFrames, int periodFrames) noexcept;

private:
    void loop() noexcept;

    engine::Engine& engine_;
    const base::threads::ThreadMap& map_;
    base::os::Thread thread_;
    base::os::Event stop_;
    std::atomic<bool> stopping_ {false};
    std::unique_ptr<services::analysis::BeatTracker> tracker_;
    std::atomic<int> offsetMs_ {0};
    std::atomic<std::uint32_t> markRequest_ {0};
    std::atomic<std::uint8_t> state_ {0};
    std::atomic<float> bpm_ {0.0f};
    std::atomic<bool> bar_ {false};
};
} // namespace app
