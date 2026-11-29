// Power on the Linux desktop (plan §13.2 "Power"): the screensaver and idle blanking are held off while the transport
// runs, through the session bus's org.freedesktop.ScreenSaver Inhibit / UnInhibit (KDE, GNOME through its proxy,
// Xfce, LXQt, …; libdbus-1 loaded at run time). The inhibition lasts as long as our bus connection, so a crash
// releases it. No D-Bus (no library, no session bus, no screensaver service): a quiet no-op.
//
// Shutdown: a logind "delay" inhibitor (system bus, org.freedesktop.login1) makes a power-off wait (up to logind's
// InhibitDelayMaxSec, 5 s by default) while we save: on PrepareForShutdown(true) the process sends itself SIGTERM, so
// app/'s termination path (base/os TerminationRequests: save, fade, clean exit) runs; the lock is released when the
// process ends. Termination signals themselves are app/'s; standby, backlight and output muting are not available.
#pragma once

#include "base/os/DynLib.h"
#include "hal/System.h"
#include "platform/linux/system/DBus.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace platform::linux_desktop
{
class IdleInhibitor
{
public:
    // `api` null: never inhibits. The api must outlive the inhibitor.
    explicit IdleInhibitor(const dbus::DBusApi* api, std::string application = "livesp16");
    ~IdleInhibitor();
    IdleInhibitor(const IdleInhibitor&) = delete;
    IdleInhibitor& operator= (const IdleInhibitor&) = delete;

    // [message] Blocks for at most one bus round trip (500 ms). Returns whether the idle inhibition is now held.
    bool set(bool on, const char* reason = "Playing");
    bool active() const noexcept { return active_; }

private:
    bool call(const char* path, const char* method, const char* reason, std::uint32_t& cookie);

    const dbus::DBusApi* api_;
    std::string application_;
    dbus::Connection* connection_ = nullptr;
    const char* path_ = nullptr; // the object path that answered
    std::uint32_t cookie_ = 0;
    bool active_ = false;
};

class ShutdownInhibitor
{
public:
    // `api` null or without signal support: nothing. `onShutdown` runs (on the polling thread) when logind announces
    // a power-off; the default sends SIGTERM to this process.
    explicit ShutdownInhibitor(const dbus::DBusApi* api, std::function<void()> onShutdown = {});
    ~ShutdownInhibitor();
    ShutdownInhibitor(const ShutdownInhibitor&) = delete;
    ShutdownInhibitor& operator= (const ShutdownInhibitor&) = delete;

    bool held() const noexcept { return fd_ >= 0; }
    // [ui] Non-blocking: handles waiting bus messages. Call once per frame.
    void poll();

private:
    const dbus::DBusApi* api_;
    std::function<void()> onShutdown_;
    dbus::Connection* connection_ = nullptr;
    int fd_ = -1;
};

class DesktopPower final : public hal::Power
{
public:
    // `dbusLibrary` empty: libdbus-1.so.3; "off": no D-Bus at all. `logind`: take the shutdown delay inhibitor.
    explicit DesktopPower(std::string dbusLibrary = {}, bool logind = true);
    ~DesktopPower() override;
    void inhibitIdle(bool on) override;
    bool idleInhibited() const noexcept { return inhibitor_ && inhibitor_->active(); }
    bool shutdownInhibited() const noexcept { return shutdown_ && shutdown_->held(); }
    // libdbus, loaded on first use (null: none or dbus_library=off). Shared with the rtkit broker.
    const dbus::DBusApi* api();
    // [ui] once per frame (LinuxPlatform::pumpEvents).
    void poll()
    {
        if (shutdown_)
            shutdown_->poll();
    }

private:
    std::string library_;
    base::os::DynLib dbus_;
    std::unique_ptr<dbus::DBusApi> api_;
    std::unique_ptr<IdleInhibitor> inhibitor_;
    std::unique_ptr<ShutdownInhibitor> shutdown_;
    bool tried_ = false;
};
} // namespace platform::linux_desktop
