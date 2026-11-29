#include "platform/linux/system/DesktopNetwork.h"

#include <algorithm>

namespace platform::linux_desktop
{
std::vector<base::os::NetInterface> orderInterfaces(std::vector<base::os::NetInterface> all,
                                                    const std::string& preferred)
{
    const auto rank = [&](const base::os::NetInterface& i)
    {
        if (! preferred.empty() && i.name == preferred)
            return 0;
        const bool usable = i.up && ! i.loopback && i.address != base::os::Ipv4::any();
        if (! usable)
            return 3;
        return i.name.starts_with("wl") ? 2 : 1;
    };
    std::stable_sort(all.begin(), all.end(),
                     [&](const base::os::NetInterface& a, const base::os::NetInterface& b) { return rank(a) < rank(b); });
    return all;
}
} // namespace platform::linux_desktop
