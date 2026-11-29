// The offline device: no thread at all. The caller runs periods with render(n) on its own thread, as fast as it likes
// — deterministic tests, bounce/export, golden renders. Optionally keeps every output sample (capture).
#pragma once

#include "hal/Audio.h"
#include "platform/shared/audio/PlanarBuffers.h"

#include <vector>

namespace platform::shared
{
class OfflineAudioDevice final : public hal::AudioDevice
{
public:
    explicit OfflineAudioDevice(hal::AudioFormat format, bool capture = false);

    static hal::AudioDeviceInfo describe();

    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return inputNames_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return outputNames_; }
    base::Result<void> start(hal::AudioCallback& callback) override;
    void stop() override;
    hal::AudioStats stats() const noexcept override;
    bool lost() const noexcept override { return false; }

    // Runs `periods` periods now on the calling thread (under the real-time contract). False if not started.
    bool render(int periods);
    // Planar input for the next period (channel c, periodFrames samples); default silence.
    float* input(int c) noexcept { return buffers_.input(c); }
    // Captured output, one vector per channel (capture = true).
    const std::vector<std::vector<float>>& captured() const noexcept { return captured_; }

private:
    hal::AudioDeviceInfo info_;
    hal::AudioFormat format_;
    std::vector<hal::ChannelInfo> inputNames_, outputNames_;
    bool capture_;
    hal::AudioCallback* callback_ = nullptr;
    PlanarBuffers buffers_;
    std::vector<std::vector<float>> captured_;
    std::uint64_t periods_ = 0;
};
} // namespace platform::shared
