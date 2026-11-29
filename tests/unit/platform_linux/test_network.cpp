// The desktop's network interfaces for PRO DJ LINK: the chosen one first, then usable wired, usable wireless, the rest.
#include "platform/linux/system/DesktopNetwork.h"

#include <catch_amalgamated.hpp>

using platform::linux_desktop::orderInterfaces;

namespace
{
base::os::NetInterface iface(const char* name, bool up, bool loopback, std::uint8_t lastOctet)
{
    base::os::NetInterface i;
    i.name = name;
    i.up = up;
    i.loopback = loopback;
    if (lastOctet != 0)
        i.address = {{192, 168, 1, lastOctet}};
    return i;
}

std::vector<std::string> names(const std::vector<base::os::NetInterface>& list)
{
    std::vector<std::string> out;
    for (const auto& i : list)
        out.push_back(i.name);
    return out;
}
} // namespace

TEST_CASE("network interfaces: the chosen one, then usable wired, usable wireless, the rest", "[platform_linux][net]")
{
    const std::vector<base::os::NetInterface> all {
        iface("lo", true, true, 1),       iface("wlp3s0", true, false, 20), iface("docker0", false, false, 30),
        iface("enp5s0", true, false, 10), iface("eth1", true, false, 0),     iface("enp6s0", true, false, 11)};
    using V = std::vector<std::string>;
    CHECK(names(orderInterfaces(all, "")) == V {"enp5s0", "enp6s0", "wlp3s0", "lo", "docker0", "eth1"});
    CHECK(names(orderInterfaces(all, "wlp3s0")) == V {"wlp3s0", "enp5s0", "enp6s0", "lo", "docker0", "eth1"});
    CHECK(names(orderInterfaces(all, "docker0")).front() == "docker0"); // chosen even when down: the user decides
    CHECK(names(orderInterfaces(all, "missing0")) == names(orderInterfaces(all, "")));
}

TEST_CASE("the desktop network lists this machine's interfaces", "[platform_linux][net]")
{
    platform::linux_desktop::DesktopNetwork net("lo");
    const auto list = net.interfaces();
    REQUIRE_FALSE(list.empty());
    CHECK(list.front().name == "lo");
}
