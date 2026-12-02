// AUTO STANDBY, SCREEN SAVER and LCD BRIGHTNESS (manual p.44 and UTILITY p.43; plan §14.1 P2, hal::Power / Display):
// when the screen dims, when the unit goes to standby, and how bright the panel is. Pure logic, ticked by the message
// thread; the app applies the decisions (hal::Power::setScreenDimmed, hal::Display::setBacklight, the standby through
// app/StandbyHandoff.h), and only where the platform has the capability (Capabilities::standby / backlight).
//
// The manual's rules:
//   - LCD BRIGHTNESS 1, 2, 3*, 4, 5: the touch display's brightness.
//   - SCREEN SAVER OFF, ON*: "the screen saver starts if the stopped state, paused state, or the state of no operation
//     being performed continues for at least 5 minutes". Read as: five minutes without an operation (a button, a
//     control, a touch, a pad); the transport state does not keep the screen on by itself. Any operation ends it, and
//     the operation that wakes the screen is not passed on (a touch on a dark screen must not edit anything).
//   - AUTO STANDBY OFF, ON*: standby after four hours in which, continuously, no button or control was operated, no
//     track level indicator was lit, playback was not running, no PRO DJ LINK connection existed, no USB device was in
//     the type-A slot and USB MASS STORAGE MODE was off. WAKE UP (the USB STOP/WAKE UP button) leaves standby — on the
//     unit that is the platform's power path, not this policy.
#pragma once

#include <cstdint>

namespace domain
{
class PowerPolicy
{
public:
    static constexpr double kScreenSaverMs = 5.0 * 60.0 * 1000.0;
    static constexpr double kAutoStandbyMs = 4.0 * 60.0 * 60.0 * 1000.0;
    static constexpr int kMinBrightness = 1, kMaxBrightness = 5, kDefaultBrightness = 3;

    struct Settings
    {
        int lcdBrightness = kDefaultBrightness; // 1..5
        bool screenSaver = true;
        bool autoStandby = true;
    };

    // What the unit is doing (sampled at each tick).
    struct Activity
    {
        bool playing = false;
        bool levelLit = false; // any track level indicator above its lowest segment
        bool proDjLink = false;
        bool usbDevice = false;
        bool massStorage = false;
    };

    // What the app must do after a tick or an operation (each field changes only when its state changes).
    struct Decision
    {
        bool dimChanged = false;
        bool dimmed = false;
        bool enterStandby = false; // once per standby
        bool backlightChanged = false;
        float backlight = 0; // 0..1, the level for hal::Display::setBacklight
    };

    PowerPolicy();
    explicit PowerPolicy(Settings settings, double nowMs = 0);

    // A setting changed (UTILITY). Brightness is clamped to 1..5.
    Decision apply(const Settings& settings, double nowMs);
    const Settings& settings() const noexcept { return settings_; }

    // A button, control, pad or touch. True when it must be passed on; false when it only woke the screen.
    bool operation(double nowMs, Decision& out);

    // The periodic check (a few times per second is plenty).
    Decision tick(double nowMs, const Activity& activity);

    // The platform left standby (WAKE UP): every timer starts again, the screen is lit.
    Decision woke(double nowMs);

    bool dimmed() const noexcept { return dimmed_; }
    bool inStandby() const noexcept { return standby_; }
    // The backlight level of an LCD BRIGHTNESS value (1 → 0.2 … 5 → 1.0).
    static float backlightOf(int lcdBrightness) noexcept;

private:
    void setDim(bool on, Decision& d);

    Settings settings_;
    double lastOperation_ = 0;
    double quietSince_ = 0; // the start of the current stretch with every standby condition met
    bool quiet_ = false;
    bool dimmed_ = false;
    bool standby_ = false;
};
} // namespace domain
