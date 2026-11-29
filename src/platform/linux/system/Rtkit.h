// Real-time scheduling through rtkit (plan §13.2 "Tuning": "§7.1 desktop map, rtkit"): most desktops give a user no
// RLIMIT_RTPRIO but run rtkit (org.freedesktop.RealtimeKit1 on the system bus), which grants SCHED_FIFO per thread up
// to its MaxRealtimePriority (20 by default) to processes whose RLIMIT_RTTIME is within its RTTimeUSecMax. The broker
// is installed into base/os (setRealtimeBroker) before any thread starts, only when the process has no rights of its
// own; the thread map is then fitted to the granted range like any other limit.
#pragma once

#include "platform/linux/system/DBus.h"

#include <cstdint>
#include <mutex>

namespace platform::linux_desktop
{
class RtkitBroker
{
public:
    // Connects to the system bus and reads rtkit's limits; unavailable without rtkit (or with api null).
    explicit RtkitBroker(const dbus::DBusApi* api);
    ~RtkitBroker();
    RtkitBroker(const RtkitBroker&) = delete;
    RtkitBroker& operator= (const RtkitBroker&) = delete;

    bool available() const noexcept { return maxPriority_ > 0; }
    int maxPriority() const noexcept { return maxPriority_; }
    std::int64_t maxRealtimeUs() const noexcept { return rttimeMaxUs_; }
    // [any thread] one bus round trip.
    bool makeRealtime(std::uint64_t threadId, int priority);

    // Sets RLIMIT_RTTIME to rtkit's maximum (its condition) and installs the broker into base/os. False when rtkit is
    // unavailable.
    bool install();
    void uninstall() noexcept;

private:
    bool getProperty(const char* name, std::int64_t& value);
    static bool thunk(std::uint64_t threadId, int priority, void* self);

    const dbus::DBusApi* api_;
    dbus::Connection* connection_ = nullptr;
    int maxPriority_ = 0;
    std::int64_t rttimeMaxUs_ = 200000;
    std::mutex mutex_;
    bool installed_ = false;
};
} // namespace platform::linux_desktop
