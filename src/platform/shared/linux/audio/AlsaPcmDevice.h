// An audio device on an ALSA PCM opened by name — "default" (the desktop's sound server through its ALSA plugin), a
// card's hw PCM, or the unit's codec. Shared by platform/linux and platform/imx6. Plan §8, §13.2.
//
//  - RW interleaved access (no mmap) so plugin PCMs work; formats tried FLOAT_LE, S32_LE, S24_LE, S16_LE, S24_3LE.
//  - Channels: the request's, or for a hw PCM every channel it has at that rate, for a plugin PCM 2.
//  - Duplex: with inputs, the capture PCM of the same name is opened unlinked (DSI-DEADLOCK safe, slave-first teardown).
//  - The period thread (role from the request: Audio for the master, UsbAudio for a secondary) is paced by the
//    blocking reads/writes. Xruns (-EPIPE, -ESTRPIPE) are recovered and counted; another error marks the device lost
//    (unplugged) and ends the thread — the device manager reopens it.
#pragma once

#include "base/os/Thread.h"
#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"
#include "platform/shared/audio/PlanarBuffers.h"

#include <atomic>
#include <memory>
#include <vector>

namespace platform::shared::linux_alsa
{
class AlsaPcmDevice final : public hal::AudioDevice
{
public:
    // `pcmName` is the ALSA name ("default", "hw:CARD=USB,DEV=0").
    static base::Result<std::unique_ptr<AlsaPcmDevice>> open(hal::AudioDeviceInfo info, const std::string& pcmName,
                                                             const hal::AudioRequest& request,
                                                             const base::threads::ThreadMap& map,
                                                             base::threads::Role role = base::threads::Role::Audio);
    ~AlsaPcmDevice() override;

    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return inputNames_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return outputNames_; }
    base::Result<void> start(hal::AudioCallback& callback) override;
    void stop() override;
    hal::AudioStats stats() const noexcept override;
    float takeLoad() noexcept override { return load_.take(); }
    bool lost() const noexcept override { return lost_.load(std::memory_order_relaxed); }

    struct Pcm; // opaque: snd_pcm_t and its format

private:
    AlsaPcmDevice(hal::AudioDeviceInfo info, const base::threads::ThreadMap& map, base::threads::Role role);
    void run() noexcept;
    bool writePeriod(const void* data) noexcept;
    bool readPeriod() noexcept;
    void prefill() noexcept;

    hal::AudioDeviceInfo info_;
    hal::AudioFormat format_;
    std::vector<hal::ChannelInfo> inputNames_, outputNames_;
    const base::threads::ThreadMap& map_;
    base::threads::Role role_;
    std::unique_ptr<Pcm> playback_, capture_;
    std::vector<std::uint8_t> outBytes_, inBytes_, silence_;
    shared::PlanarBuffers buffers_;
    hal::AudioCallback* callback_ = nullptr;
    base::os::Thread thread_;
    std::atomic<bool> quit_ {false}, lost_ {false};
    std::atomic<std::uint64_t> periods_ {0}, xruns_ {0};
    hal::LoadMeter load_;
    std::int64_t latencyFrames_ = 0;
};
} // namespace platform::shared::linux_alsa
