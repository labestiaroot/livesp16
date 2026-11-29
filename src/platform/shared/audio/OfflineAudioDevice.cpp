#include "platform/shared/audio/OfflineAudioDevice.h"

#include "base/os/Fpu.h"
#include "base/rt/RealtimeContract.h"

namespace platform::shared
{
hal::AudioDeviceInfo OfflineAudioDevice::describe()
{
    hal::AudioDeviceInfo i;
    i.id = "offline";
    i.name = "Offline (driven by the caller)";
    i.kind = hal::AudioDeviceKind::Virtual;
    for (double r : {44100.0, 48000.0, 88200.0, 96000.0})
        i.layouts.push_back({r, 2, 2, {hal::SampleFormat::F32}});
    return i;
}

OfflineAudioDevice::OfflineAudioDevice(hal::AudioFormat format, bool capture)
    : info_(describe()), format_(format), inputNames_(numberedChannels("In", format.inputChannels)),
      outputNames_(numberedChannels("Out", format.outputChannels)), capture_(capture)
{
    format_.format = hal::SampleFormat::F32;
}

base::Result<void> OfflineAudioDevice::start(hal::AudioCallback& callback)
{
    callback_ = &callback;
    callback.prepare(format_);
    buffers_.allocate(format_.inputChannels, format_.outputChannels, format_.periodFrames);
    captured_.assign(static_cast<std::size_t>(format_.outputChannels), {});
    return {};
}

void OfflineAudioDevice::stop()
{
    if (callback_ != nullptr)
        callback_->stopped();
    callback_ = nullptr;
}

hal::AudioStats OfflineAudioDevice::stats() const noexcept
{
    hal::AudioStats s;
    s.periods = periods_;
    return s;
}

bool OfflineAudioDevice::render(int periods)
{
    if (callback_ == nullptr)
        return false;
    for (int p = 0; p < periods; ++p)
    {
        {
            base::os::ScopedDenormalsOff ftz;
            base::rt::ScopedRealtimeThread realtime;
            callback_->process(buffers_.io(periods_, 0));
        }
        ++periods_;
        buffers_.clearInputs();
        if (capture_)
            for (int c = 0; c < buffers_.outputCount(); ++c)
            {
                const float* s = buffers_.output(c);
                captured_[static_cast<std::size_t>(c)].insert(captured_[static_cast<std::size_t>(c)].end(), s,
                                                              s + buffers_.frames());
            }
    }
    return true;
}
} // namespace platform::shared
