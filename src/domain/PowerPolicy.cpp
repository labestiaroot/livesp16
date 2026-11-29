#include "domain/PowerPolicy.h"

#include <algorithm>

namespace domain
{
PowerPolicy::PowerPolicy() : PowerPolicy(Settings {}) {}

PowerPolicy::PowerPolicy(Settings settings, double nowMs)
    : settings_(settings), lastOperation_(nowMs), quietSince_(nowMs), quiet_(true)
{
    settings_.lcdBrightness = std::clamp(settings_.lcdBrightness, kMinBrightness, kMaxBrightness);
}

float PowerPolicy::backlightOf(int lcdBrightness) noexcept
{
    return static_cast<float>(std::clamp(lcdBrightness, kMinBrightness, kMaxBrightness)) /
           static_cast<float>(kMaxBrightness);
}

void PowerPolicy::setDim(bool on, Decision& d)
{
    if (dimmed_ == on)
        return;
    dimmed_ = on;
    d.dimChanged = true;
    d.dimmed = on;
}

PowerPolicy::Decision PowerPolicy::apply(const Settings& settings, double nowMs)
{
    Decision d;
    Settings s = settings;
    s.lcdBrightness = std::clamp(s.lcdBrightness, kMinBrightness, kMaxBrightness);
    if (s.lcdBrightness != settings_.lcdBrightness)
    {
        d.backlightChanged = true;
        d.backlight = backlightOf(s.lcdBrightness);
    }
    if (! s.screenSaver)
        setDim(false, d);
    if (s.autoStandby && ! settings_.autoStandby)
    {
        quiet_ = true; // the four hours count from the moment the function is turned on
        quietSince_ = nowMs;
    }
    settings_ = s;
    lastOperation_ = nowMs; // changing a setting is an operation
    return d;
}

bool PowerPolicy::operation(double nowMs, Decision& out)
{
    lastOperation_ = nowMs;
    quiet_ = false;
    if (dimmed_)
    {
        setDim(false, out);
        return false; // the touch that wakes the screen does nothing else
    }
    return true;
}

PowerPolicy::Decision PowerPolicy::tick(double nowMs, const Activity& a)
{
    Decision d;
    if (standby_)
        return d;
    if (settings_.screenSaver && ! dimmed_ && nowMs - lastOperation_ >= kScreenSaverMs)
        setDim(true, d);

    const bool conditions = ! a.playing && ! a.levelLit && ! a.proDjLink && ! a.usbDevice && ! a.massStorage;
    if (! conditions || ! settings_.autoStandby)
    {
        quiet_ = false;
        return d;
    }
    if (! quiet_)
    {
        quiet_ = true;
        quietSince_ = std::max(nowMs, lastOperation_);
    }
    // Operations are part of the conditions: the stretch starts at the later of the two.
    const double since = std::max(quietSince_, lastOperation_);
    if (nowMs - since >= kAutoStandbyMs)
    {
        standby_ = true;
        d.enterStandby = true;
    }
    return d;
}

PowerPolicy::Decision PowerPolicy::woke(double nowMs)
{
    Decision d;
    standby_ = false;
    quiet_ = true; // the four hours start again now (a tick that finds a condition breaking it resets them)
    quietSince_ = nowMs;
    lastOperation_ = nowMs;
    setDim(false, d);
    d.backlightChanged = true; // the panel comes back at the set brightness
    d.backlight = backlightOf(settings_.lcdBrightness);
    return d;
}
} // namespace domain
