// The null device: a real-time paced period thread whose outputs go nowhere. The engine runs exactly as with a sound
// card (headless smoke tests, a desktop without audio).
#pragma once

#include "platform/shared/audio/PacedAudioDevice.h"

namespace platform::shared
{
class NullAudioDevice final : public PacedAudioDevice
{
public:
    using PacedAudioDevice::PacedAudioDevice;
    ~NullAudioDevice() override { PacedAudioDevice::stop(); }

    static hal::AudioDeviceInfo describe();

protected:
    void deliver(const PlanarBuffers&) noexcept override {}
};
} // namespace platform::shared
