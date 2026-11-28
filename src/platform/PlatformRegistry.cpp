// platform::select: "auto" returns the first registered platform whose detect() is true (host last),
// else the host platform, else — in a build that carries only device platforms — the first one built in. A named
// platform (setting `platform`, environment <PREFIX>_PLATFORM) is used when it is built in, else "auto" applies.
#include "platform/Platform.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <utility>

#if defined(__linux__)
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netpacket/packet.h>
#endif

namespace platform
{
namespace
{
std::vector<std::pair<std::string_view, PlatformFactory>>& entries()
{
    static std::vector<std::pair<std::string_view, PlatformFactory>> list;
    return list;
}

PlatformFactory find(std::string_view id)
{
    for (const auto& [name, factory] : entries())
        if (name == id)
            return factory;
    return nullptr;
}
} // namespace

void registerPlatform(std::string_view id, PlatformFactory factory)
{
    if (find(id) == nullptr && factory != nullptr)
        entries().emplace_back(id, factory);
}

std::vector<std::string_view> registeredPlatforms()
{
    std::vector<std::string_view> ids;
    for (const auto& e : entries())
        ids.push_back(e.first);
    std::sort(ids.begin(), ids.end());
    return ids;
}

std::unique_ptr<Platform> select(std::string_view wanted, std::string& log)
{
    std::string builtIn;
    for (auto id : registeredPlatforms())
        builtIn += (builtIn.empty() ? "" : ",") + std::string(id);
    if (wanted != "auto" && ! wanted.empty())
    {
        if (auto factory = find(wanted))
        {
            log = std::string(wanted) + " selected (requested; built in: " + builtIn + ")";
            return factory();
        }
        log = "requested platform '" + std::string(wanted) + "' is not built in; ";
    }
    for (auto id : registeredPlatforms())
    {
        if (id == "host")
            continue; // the host platform is the fallback, never "detected" ahead of real hardware
        auto p = find(id)();
        if (p->detect())
        {
            log += std::string(id) + " selected (auto: detected; built in: " + builtIn + ")";
            return p;
        }
    }
    if (auto factory = find("host"))
    {
        log += "host selected (auto: no hardware detected; built in: " + builtIn + ")";
        return factory();
    }
    const auto ids = registeredPlatforms();
    if (ids.empty())
    {
        log += "no platform built in";
        return nullptr;
    }
    log += std::string(ids.front()) + " selected (auto: nothing detected, only device platforms built in: " + builtIn +
           ")";
    return find(ids.front())();
}

void fillOsDiagnostics(PlatformDiagnostics& out)
{
#if defined(__linux__)
    {
        std::ifstream mem("/proc/meminfo");
        long memTotal = -1, memAvail = -1, memFree = -1, buffers = -1, cached = -1;
        for (std::string line; std::getline(mem, line);)
        {
            long val = -1;
            if (std::sscanf(line.c_str(), "MemTotal: %ld kB", &val) == 1)
                memTotal = val;
            else if (std::sscanf(line.c_str(), "MemAvailable: %ld kB", &val) == 1)
                memAvail = val;
            else if (std::sscanf(line.c_str(), "MemFree: %ld kB", &val) == 1)
                memFree = val;
            else if (std::sscanf(line.c_str(), "Buffers: %ld kB", &val) == 1)
                buffers = val;
            else if (std::sscanf(line.c_str(), "Cached: %ld kB", &val) == 1)
                cached = val;
        }
        out.memTotalKb = memTotal;
        if (memAvail >= 0)
            out.memAvailKb = memAvail;
        else if (memFree >= 0)
            out.memAvailKb = memFree + std::max(0L, buffers) + std::max(0L, cached);
    }
    {
        std::ifstream therm("/sys/class/thermal/thermal_zone0/temp");
        long milli = 0;
        if (therm >> milli)
            out.thermalC = static_cast<float>(milli) / 1000.0f;
    }
    {
        std::ifstream freq("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq");
        long khz = -1;
        if (freq >> khz && khz > 0)
            out.cpuFreqKhz = khz;
    }
    {
        struct ifaddrs* ifaddr = nullptr;
        if (::getifaddrs(&ifaddr) == 0 && ifaddr != nullptr)
        {
            std::string chosenIf;
            std::string chosenIp;
            std::string chosenMac;
            for (const struct ifaddrs* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next)
            {
                if (ifa->ifa_name == nullptr || ifa->ifa_addr == nullptr)
                    continue;
                if ((ifa->ifa_flags & IFF_LOOPBACK) != 0)
                    continue;
                const std::string name(ifa->ifa_name);
                const bool prefer = (name == "eth0");
                if (ifa->ifa_addr->sa_family == AF_INET)
                {
                    char buf[INET_ADDRSTRLEN]{};
                    const auto* sa = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
                    if (::inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof buf) != nullptr)
                    {
                        if (chosenIf.empty() || (prefer && chosenIf != "eth0"))
                        {
                            chosenIf = name;
                            chosenIp = buf;
                        }
                        else if (name == chosenIf && chosenIp.empty())
                        {
                            chosenIp = buf;
                        }
                    }
                }
                else if (ifa->ifa_addr->sa_family == AF_PACKET)
                {
                    const auto* sll = reinterpret_cast<const struct sockaddr_ll*>(ifa->ifa_addr);
                    if (sll->sll_halen == 6)
                    {
                        char mac[24]{};
                        std::snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x", sll->sll_addr[0],
                                      sll->sll_addr[1], sll->sll_addr[2], sll->sll_addr[3], sll->sll_addr[4],
                                      sll->sll_addr[5]);
                        if (chosenIf.empty() || (prefer && chosenIf != "eth0"))
                        {
                            chosenIf = name;
                            chosenMac = mac;
                        }
                        else if (name == chosenIf && chosenMac.empty())
                        {
                            chosenMac = mac;
                        }
                    }
                }
            }
            if (! chosenIf.empty() && chosenMac.empty())
            {
                std::ifstream mf("/sys/class/net/" + chosenIf + "/address");
                std::string mac;
                if (std::getline(mf, mac) && ! mac.empty())
                {
                    while (! mac.empty() && std::isspace(static_cast<unsigned char>(mac.back())))
                        mac.pop_back();
                    chosenMac = mac;
                }
            }
            out.netInterface = std::move(chosenIf);
            out.netIp = std::move(chosenIp);
            out.netMac = std::move(chosenMac);
            ::freeifaddrs(ifaddr);
        }
    }
#else
    (void)out;
#endif
}
} // namespace platform
