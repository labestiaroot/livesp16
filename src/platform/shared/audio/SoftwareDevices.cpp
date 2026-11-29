#include "platform/shared/audio/SoftwareDevices.h"

#include "platform/shared/audio/FileAudioDevice.h"
#include "platform/shared/audio/NullAudioDevice.h"
#include "platform/shared/audio/OfflineAudioDevice.h"

namespace platform::shared
{
namespace
{
constexpr int kMinPeriodFrames = 16, kMaxPeriodFrames = 8192;
} // namespace

std::vector<hal::AudioDeviceInfo> softwareDevices()
{
    return {NullAudioDevice::describe(), OfflineAudioDevice::describe(), FileAudioDevice::describe()};
}

bool isSoftwareDevice(const std::string& id) noexcept
{
    return id == "null" || id == "offline" || id.starts_with("file:");
}

base::Result<std::unique_ptr<hal::AudioDevice>> openSoftwareDevice(const hal::AudioRequest& rq,
                                                                   const base::threads::ThreadMap& map)
{
    using R = base::Result<std::unique_ptr<hal::AudioDevice>>;
    if (rq.periodFrames < kMinPeriodFrames || rq.periodFrames > kMaxPeriodFrames || rq.rate < 8000.0 ||
        rq.rate > 384000.0)
        return R::failure("Unsupported audio format", "rate/period out of range");
    hal::AudioFormat f;
    f.rate = rq.rate;
    f.periodFrames = rq.periodFrames;
    f.periods = rq.periods;
    f.inputChannels = rq.inputChannels < 0 ? 0 : rq.inputChannels;
    f.outputChannels = rq.outputChannels < 0 ? 2 : rq.outputChannels;
    f.format = hal::SampleFormat::F32;
    if (rq.id == "null")
        return std::unique_ptr<hal::AudioDevice>(
            std::make_unique<NullAudioDevice>(NullAudioDevice::describe(), f, map));
    if (rq.id == "offline")
        return std::unique_ptr<hal::AudioDevice>(std::make_unique<OfflineAudioDevice>(f));
    if (rq.id.starts_with("file:"))
    {
        auto path = rq.id.substr(5);
        if (path.empty())
            return R::failure("No file name for the file audio device");
        const auto sf = path.ends_with(".f32.wav") ? WavSampleFormat::Float32 : WavSampleFormat::Pcm16;
        f.format = sf == WavSampleFormat::Float32 ? hal::SampleFormat::F32 : hal::SampleFormat::S16;
        return std::unique_ptr<hal::AudioDevice>(std::make_unique<FileAudioDevice>(std::move(path), f, map, sf));
    }
    return R::failure("Audio device not found", rq.id);
}
} // namespace platform::shared
