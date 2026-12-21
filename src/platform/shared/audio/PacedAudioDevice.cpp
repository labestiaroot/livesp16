#include "platform/shared/audio/PacedAudioDevice.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "base/rt/RealtimeContract.h"
#include "base/threads/Spawn.h"

namespace platform::shared
{
PacedAudioDevice::PacedAudioDevice(hal::AudioDeviceInfo info, hal::AudioFormat format,
                                   const base::threads::ThreadMap& map, base::threads::Role role)
    : inputNames_(numberedChannels("In", format.inputChannels)),
      outputNames_(numberedChannels("Out", format.outputChannels)), info_(std::move(info)), format_(format), map_(map),
      role_(role)
{
}

PacedAudioDevice::~PacedAudioDevice()
{
    if (! thread_.joinable())
        return;
    quit_.store(true, std::memory_order_relaxed);
    thread_.join();
    if (callback_ != nullptr)
        callback_->stopped();
}

base::Result<void> PacedAudioDevice::start(hal::AudioCallback& callback)
{
    if (thread_.joinable())
        return base::Result<void>::failure("The audio device is already running");
    if (auto r = opened(); ! r)
        return r;
    callback_ = &callback;
    callback.prepare(format_);
    buffers_.allocate(format_.inputChannels, format_.outputChannels, format_.periodFrames);
    periods_.store(0, std::memory_order_relaxed);
    xruns_.store(0, std::memory_order_relaxed);
    late_.store(0, std::memory_order_relaxed);
    quit_.store(false, std::memory_order_relaxed);
    auto thread = base::threads::spawn(map_, role_, [this] { run(); });
    if (! thread)
    {
        closed();
        return thread.error();
    }
    thread_ = std::move(thread.value());
    return {};
}

void PacedAudioDevice::stop()
{
    if (! thread_.joinable())
        return;
    quit_.store(true, std::memory_order_relaxed);
    thread_.join();
    if (callback_ != nullptr)
        callback_->stopped();
    closed();
}

hal::AudioStats PacedAudioDevice::stats() const noexcept
{
    hal::AudioStats s;
    s.periods = periods_.load(std::memory_order_relaxed);
    s.xruns = xruns_.load(std::memory_order_relaxed);
    s.outputLatencyFrames = format_.periodFrames;
    s.load = load_.last();
    return s;
}

void PacedAudioDevice::run() noexcept
{
    base::rt::ScopedRealtimeThread realtime;
    const auto periodNs =
        static_cast<std::int64_t>(static_cast<double>(format_.periodFrames) * 1e9 / format_.rate + 0.5);
    auto next = base::os::monotonicNs();
    std::uint64_t index = 0;
    while (! quit_.load(std::memory_order_relaxed))
    {
        next += periodNs;
        base::os::sleepUntilNs(next);
        const auto woke = base::os::monotonicNs();
        if (woke - next > periodNs)
        {
            late_.fetch_add(1, std::memory_order_relaxed);
            next = woke; // re-anchor
        }
        fillInputs(buffers_);
        callback_->process(buffers_.io(index++, woke));
        deliver(buffers_);
        const auto spent = base::os::monotonicNs() - woke;
        load_.record(spent, periodNs);
        periods_.fetch_add(1, std::memory_order_relaxed);
    }
}
} // namespace platform::shared
