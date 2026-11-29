// Kernel hot-plug events (plan §13, §8.6): a NETLINK_KOBJECT_UEVENT socket on the kernel's multicast group, as on
// both Linux targets (3.0.101 has it; no udev on the unit). Replaces v1's 1 s / 250 ms re-enumeration polls: the
// owner polls handle() and re-lists its devices only when an event for its subsystem arrived.
//
// A kernel message is "<action>@<devpath>\0KEY=VALUE\0…" (ACTION, DEVPATH, SUBSYSTEM, SEQNUM, then the subsystem's
// own keys). Messages from udev (group 2, "libudev" magic) and from any sender but the kernel are ignored.
#pragma once

#include "base/Result.h"

#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace platform::shared::linux_sys
{
struct Uevent
{
    std::string action;    // "add", "remove", "change", "bind", "unbind", "online" …
    std::string devpath;   // "/devices/pci0000:00/…/sound/card2"
    std::string subsystem; // "sound", "usb", "block" …
    std::map<std::string, std::string, std::less<>> vars;
    std::string_view var(std::string_view key) const
    {
        const auto it = vars.find(key);
        return it == vars.end() ? std::string_view() : std::string_view(it->second);
    }
};

// One kernel message; nothing when it is not one (udev's, truncated, no '@' header).
std::optional<Uevent> parseUevent(std::span<const char> message);

class UeventListener
{
public:
    UeventListener() noexcept = default;
    ~UeventListener();
    UeventListener(const UeventListener&) = delete;
    UeventListener& operator= (const UeventListener&) = delete;
    UeventListener(UeventListener&& o) noexcept;
    UeventListener& operator= (UeventListener&& o) noexcept;

    static base::Result<UeventListener> open();

    bool valid() const noexcept { return handle_ >= 0; }
    int handle() const noexcept { return handle_; } // readable when an event is waiting
    // Non-blocking: the next kernel event, or nothing when none is waiting.
    std::optional<Uevent> next();

private:
    explicit UeventListener(int handle) noexcept : handle_(handle) {}
    int handle_ = -1;
};

// Counts the kernel events of some subsystems ("sound" for audio and MIDI); what hal::AudioSystem::changeHandle()
// and changeCount() report. Without netlink (a container, a sandbox) handle() is −1 and the count stays 0.
class HotplugWatch
{
public:
    explicit HotplugWatch(std::initializer_list<std::string_view> subsystems);
    int handle() const noexcept { return listener_.handle(); }
    // Drains the waiting events; the count of matching ones so far.
    std::uint64_t count();

private:
    UeventListener listener_;
    std::string subsystems_; // ",sound,usb,"
    std::uint64_t count_ = 0;
};
} // namespace platform::shared::linux_sys
