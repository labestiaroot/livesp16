// An audio device without hardware: a period thread paced by the monotonic clock (sleepUntilNs) calls the callback
// once per period and hands the outputs to deliver() — nothing (null device), a WAV file (file device). A wake-up more
// than one period late re-anchors the clock and counts as a late period, not an xrun (nothing ran dry).
//
// The period thread runs with the role given (Audio for a master), under the real-time contract.
#pragma once

#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"
#include "platform/shared/audio/PlanarBuffers.h"

#include <atomic>
#include <vector>

namespace platform::shared
{
class PacedAudioDevice : public hal::AudioDevice
{
public:
    PacedAudioDevice(hal::AudioDeviceInfo info, hal::AudioFormat format, const base::threads::ThreadMap& map,
                     base::threads::Role role = base::threads::Role::Audio);
    ~PacedAudioDevice() override;

    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return inputNames_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return outputNames_; }
    base::Result<void> start(hal::AudioCallback& callback) override;
    void stop() override;
    hal::AudioStats stats() const noexcept override;
    float takeLoad() noexcept override { return load_.take(); }
    bool lost() const noexcept override { return lost_.load(std::memory_order_relaxed); }

    std::uint64_t latePeriods() const noexcept { return late_.load(std::memory_order_relaxed); }

protected:
    // [message] before the period thread starts / after it stopped.
    virtual base::Result<void> opened() { return {}; }
    virtual void closed() {}
    // [rt] fill the inputs (default: silence) and take the outputs of one period.
    virtual void fillInputs(PlanarBuffers& buffers) noexcept { buffers.clearInputs(); }
    virtual void deliver(const PlanarBuffers& buffers) noexcept = 0;

    void countXrun() noexcept { xruns_.fetch_add(1, std::memory_order_relaxed); }
    void markLost() noexcept { lost_.store(true, std::memory_order_relaxed); }

    std::vector<hal::ChannelInfo> inputNames_, outputNames_;

private:
    void run() noexcept;

    hal::AudioDeviceInfo info_;
    hal::AudioFormat format_;
    const base::threads::ThreadMap& map_;
    base::threads::Role role_;
    hal::AudioCallback* callback_ = nullptr;
    PlanarBuffers buffers_;
    base::os::Thread thread_;
    std::atomic<bool> quit_ {false}, lost_ {false};
    std::atomic<std::uint64_t> periods_ {0}, xruns_ {0}, late_ {0};
    hal::LoadMeter load_;
};
} // namespace platform::shared
