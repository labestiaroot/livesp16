// AUTO STANDBY / SCREEN SAVER / LCD BRIGHTNESS in the application (domain/PowerPolicy.h, manual p.43–44): reads the
// three UTILITY settings, feeds the policy what the unit is doing, and applies its decisions — to the platform,
// hal::Display::setBacklight (capability backlight) and hal::Power::setScreenDimmed, and the standby to the app's
// standby hook (capability standby: the boot menu's handoff, app/StandbyHandoff.h, saves first and may refuse). The
// screen saver itself is the GUI's: while dimmed the GUI draws a dark screen, and the first operation only wakes it.
// It runs where UTILITY offers it (a platform with a backlight or a standby: the unit); a desktop has its own screen
// saver (kept away while playing, hal::Power::inhibitIdle).
//
// Message thread: operation() from the control / touch hooks, frame() once per UI frame.
#pragma once

#include "domain/PowerPolicy.h"

#include <functional>

namespace hal
{
class Platform;
}
namespace engine
{
struct UiFeed;
}

namespace app
{
class SettingsValues;

class PowerHost
{
public:
    // The standby conditions the policy cannot see from the engine's feed (null: never).
    struct Sources
    {
        std::function<bool()> proDjLink;   // a PRO DJ LINK connection
        std::function<bool()> usbDevice;   // a USB device in the type-A slot (storage or an audio / MIDI interface)
        std::function<bool()> massStorage; // USB MASS STORAGE MODE
    };
    using Dim = std::function<void(bool dimmed)>;
    using Standby = std::function<void()>;

    PowerHost(hal::Platform* platform, SettingsValues* settings, double nowMs);

    void setSources(Sources s) { sources_ = std::move(s); }
    // Called when the screen saver starts or ends (the GUI blanks / redraws).
    void setDimHook(Dim d) { dim_ = std::move(d); }
    // Called when AUTO STANDBY's four hours are over (once per standby; null platform: tests). A standby the app
    // refuses ends with woke(), so the four hours start again.
    void setStandbyHook(Standby s) { standby_ = std::move(s); }

    // A button, control, pad or touch: false when it only woke the screen (the event is dropped).
    bool operation(double nowMs);
    void frame(double nowMs, const engine::UiFeed* feed);
    // The platform left standby (WAKE UP), or the app refused it: every timer starts again.
    void woke(double nowMs);

    bool dimmed() const noexcept { return policy_.dimmed(); }
    const domain::PowerPolicy& policy() const noexcept { return policy_; }

    static constexpr double kReadEveryMs = 500.0; // settings and the slow sources
    static constexpr float kLevelLit = 0.004f;    // ≈ −48 dBFS: the level indicator's lowest segment

private:
    domain::PowerPolicy::Settings readSettings() const;
    void apply(const domain::PowerPolicy::Decision& d);

    hal::Platform* platform_;
    SettingsValues* settings_;
    bool screenSaverHere_ = true; // the platform has the unit's screen (null platform: tests)
    bool standbyHere_ = true;     // the platform has a standby (null platform: tests)
    domain::PowerPolicy policy_;
    Sources sources_;
    Dim dim_;
    Standby standby_;
    double lastRead_ = -1e18;
    bool proDjLink_ = false, usbDevice_ = false, massStorage_ = false;
};
} // namespace app
