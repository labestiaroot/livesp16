// The Linux desktop platform (APP_PLATFORM=linux, plan §13.2): an X11 window with the software or GLES2 surface,
// keyboard + mouse as panel and touch; ALSA (the sound server's "default" or any card), JACK (dlopen) and the
// software devices; ALSA sequencer, raw MIDI and JACK MIDI ports with hot-plug; XDG storage with the removable
// volumes and USB STOP through udisksctl; idle inhibit and the logind shutdown inhibitor over D-Bus (dlopen); CPU
// temperature / frequency from sysfs; real-time through rtkit when the user has no RLIMIT_RTPRIO. The window is a
// Wayland toplevel when WAYLAND_DISPLAY is set, the X11 window otherwise or when Wayland fails (both with the software
// or GLES2 surface). Still to come (P7L): the multi-device hybrid wiring, the virtual panel.
//
// Settings: display=none (no window) | x11 | wayland (default: wayland when WAYLAND_DISPLAY is set),
// window_scale=1|1.6 (window pixels per 800 × 480 point; default: the largest that fits the screen), data_dir=<dir>
// (default XDG data),
// network_interface=<name> (PRO DJ LINK's interface first), realtime=off, rtkit=0, thread_map=…,
// dbus_library=<path>|off, logind=0 (no shutdown inhibitor), and the JACK settings of LinuxAudioSystem.
#pragma once

#include "hal/Platform.h"
#include "platform/linux/audio/LinuxAudioSystem.h"
#include "platform/linux/input/KeyBindings.h"
#include "platform/linux/input/X11Input.h"
#if APP_LINUX_WAYLAND
#include "platform/linux/input/WaylandInput.h"
#endif
#include "platform/linux/midi/LinuxMidiSystem.h"
#include "platform/shared/input/QueuedPanel.h"
#include "platform/shared/input/QueuedTouch.h"
#include "platform/linux/system/DesktopNetwork.h"
#include "platform/linux/system/DesktopPower.h"
#include "platform/linux/system/Rtkit.h"
#include "platform/shared/linux/display/X11Window.h"
#include "platform/shared/linux/system/LinuxStorage.h"
#include "platform/shared/linux/system/SysfsSensors.h"
#include "platform/shared/system/DesktopTuning.h"

#include <memory>

namespace platform::linux_desktop
{
class X11Display final : public hal::Display
{
public:
    X11Display(shared::linux_x11::X11Window& window, double scale) : window_(window), scale_(scale) {}
    hal::DisplayMode mode() const noexcept override;
    base::Result<std::unique_ptr<hal::RenderSurface>> createSurface(hal::RenderBackend backend) override;

private:
    shared::linux_x11::X11Window& window_;
    double scale_;
};

class LinuxPlatform final : public hal::Platform
{
public:
    explicit LinuxPlatform(const hal::PlatformSettings& settings);
    ~LinuxPlatform() override;
    // Opens the window (unless display=none). A missing X server is not fatal: the program runs without a screen.
    void openWindow();

    std::string_view id() const noexcept override { return "linux"; }
    std::string describe() const override;
    hal::Capabilities caps() const noexcept override;
    const hal::BoardProfile& board() const noexcept override;

    hal::Clock& clock() noexcept override { return clock_; }
    hal::AudioSystem& audio() noexcept override { return audio_; }
    hal::MidiSystem& midi() noexcept override { return midi_; }
    hal::Storage& storage() noexcept override { return storage_; }
    hal::Power& power() noexcept override { return power_; }
    hal::Sensors& sensors() noexcept override { return sensors_; }
    hal::SystemTuning& tuning() noexcept override { return tuning_; }
    hal::Network* network() noexcept override { return &network_; }
    base::threads::ThreadMap& threadMap() noexcept override { return map_; }
    hal::Display* display() noexcept override { return display_.get(); }
    hal::TouchInput* touch() noexcept override { return display_ ? &touch_ : nullptr; }
    hal::Panel* panel() noexcept override { return &panel_; }
    // KEYBOARD MAP remaps the X11 window's keys (input_); the Wayland window's keyboard is not remappable yet.
    hal::KeyBindings* keyBindings() noexcept override { return input_ ? &keys_ : nullptr; }
    bool pumpEvents() override
    {
        power_.poll(); // logind's shutdown announcement
#if APP_LINUX_WAYLAND
        if (wlInput_)
            return wlInput_->pump();
#endif
        return input_ ? input_->pump() : true;
    }

private:
    bool openX11(double scale);
#if APP_LINUX_WAYLAND
    bool openWayland(double scale, bool forced);
#endif

    hal::PlatformSettings settings_;
    base::threads::ThreadMap map_;
    hal::SystemClock clock_;
    LinuxAudioSystem audio_;
    LinuxMidiSystem midi_;
    shared::linux_sys::LinuxStorage storage_;
    DesktopPower power_;
    shared::linux_sys::SysfsSensors sensors_;
    DesktopNetwork network_;
    std::unique_ptr<RtkitBroker> rtkit_; // real-time through rtkit when the process has no rights of its own
    shared::DesktopTuning tuning_;
    shared::QueuedPanel panel_;
    shared::QueuedTouch touch_;
    std::unique_ptr<shared::linux_x11::X11Window> window_;
#if APP_LINUX_WAYLAND
    std::unique_ptr<WaylandWindow> wlWindow_;
#endif
    std::unique_ptr<hal::Display> display_; // on window_ or wlWindow_
    KeyBindings keys_; // KEYBOARD MAP: the keyboard's remap layer (before input_, which refers to it)
    std::unique_ptr<X11Input> input_;
#if APP_LINUX_WAYLAND
    std::unique_ptr<WaylandInput> wlInput_;
#endif
    std::string windowNote_;
    double scale_ = 1;
};
} // namespace platform::linux_desktop
