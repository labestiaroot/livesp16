#include "platform/headless/HeadlessPlatform.h"

#include "base/os/Paths.h"
#include "platform/shared/Settings.h"
#include "platform/shared/audio/SoftwareDevices.h"
#include "platform/shared/system/VirtualClock.h"

namespace platform::headless
{
namespace
{
constexpr hal::BoardProfile kBoard {
    "headless", "Headless",
    hal::bit(hal::OutputPort::Main) | hal::bit(hal::OutputPort::Out34) | hal::bit(hal::OutputPort::Out56) |
        hal::bit(hal::OutputPort::Out78) | hal::bit(hal::OutputPort::Phones),
    hal::bit(hal::InputPort::LineIn), false};
} // namespace

std::vector<hal::AudioDeviceInfo> HeadlessAudioSystem::list() { return shared::softwareDevices(); }

base::Result<std::unique_ptr<hal::AudioDevice>> HeadlessAudioSystem::open(const hal::AudioRequest& request)
{
    return shared::openSoftwareDevice(request, map_);
}

HeadlessPlatform::HeadlessPlatform(const hal::PlatformSettings& settings)
    : settings_(settings), map_(base::threads::desktopThreadMap()),
      clock_(shared::setting(settings, "clock") == "virtual"
                 ? std::unique_ptr<hal::Clock>(std::make_unique<shared::VirtualClock>())
                 : std::unique_ptr<hal::Clock>(std::make_unique<hal::SystemClock>())),
      audio_(map_),
      storage_(shared::rootedPaths(
          shared::setting(settings, "data_root", base::os::tempDirectory() + "/livesp16-headless"))),
      tuning_(settings)
{
    if (shared::setting(settings, "display") == "offscreen")
        display_ = std::make_unique<shared::MemoryDisplay>();
}

std::string HeadlessPlatform::describe() const
{
    return std::string("headless (") + (display_ ? "offscreen display" : "no display") + ", data " +
           storage_.paths().data + ")";
}

hal::Capabilities HeadlessPlatform::caps() const noexcept
{
    hal::Capabilities c;
    c.multiDevice = true;
    return c;
}

const hal::BoardProfile& HeadlessPlatform::board() const noexcept { return kBoard; }
} // namespace platform::headless

namespace hal
{
base::Result<std::unique_ptr<Platform>> createPlatform(const PlatformSettings& settings)
{
    return std::unique_ptr<Platform>(std::make_unique<platform::headless::HeadlessPlatform>(settings));
}
} // namespace hal
