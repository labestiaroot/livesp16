// The desktop's network for PRO DJ LINK (plan §13.2 "Network"): every interface of the machine, the one the user chose
// (setting network_interface=<name>, MACHINE SETTING) first, then the usable ones (up, not loopback, with an IPv4
// address), wired before wireless, then the rest. The sync code takes the first usable one unless told otherwise.
#pragma once

#include "hal/System.h"

#include <string>
#include <vector>

namespace platform::linux_desktop
{
// Pure (tested): the order described above. Names starting with "wl" (wlan0, wlp3s0) count as wireless.
std::vector<base::os::NetInterface> orderInterfaces(std::vector<base::os::NetInterface> all,
                                                    const std::string& preferred);

class DesktopNetwork final : public hal::Network
{
public:
    explicit DesktopNetwork(std::string preferred) : preferred_(std::move(preferred)) {}
    std::vector<base::os::NetInterface> interfaces() override
    {
        return orderInterfaces(base::os::networkInterfaces(), preferred_);
    }

private:
    std::string preferred_;
};
} // namespace platform::linux_desktop
