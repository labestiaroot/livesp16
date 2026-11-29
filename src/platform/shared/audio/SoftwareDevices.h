// The audio devices every platform offers besides its hardware: "null", "offline" and "file:<path.wav>".
#pragma once

#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"

#include <optional>

namespace platform::shared
{
std::vector<hal::AudioDeviceInfo> softwareDevices();
bool isSoftwareDevice(const std::string& id) noexcept;
// Opens one of them (the format follows the request: 2 outputs, no inputs by default).
base::Result<std::unique_ptr<hal::AudioDevice>> openSoftwareDevice(const hal::AudioRequest& request,
                                                                   const base::threads::ThreadMap& map);
} // namespace platform::shared
