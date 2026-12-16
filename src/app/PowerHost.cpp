#include "app/PowerHost.h"

#include "app/SettingsValues.h"
#include "app/SystemMonitor.h"
#include "base/Log.h"
#include "engine/Engine.h"
#include "hal/Display.h"
#include "hal/Platform.h"

#include <cmath>

namespace app
{
PowerHost::PowerHost(hal::Platform* platform, SettingsValues* settings, double nowMs)
    : platform_(platform), settings_(settings),
      screenSaverHere_(platform == nullptr || platform->caps().backlight || platform->caps().standby),
      standbyHere_(platform == nullptr || platform->caps().standby), policy_(readSettings(), nowMs)
{
    if (platform_ != nullptr && platform_->caps().backlight)
        if (auto* d = platform_->display())
            d->setBacklight(domain::PowerPolicy::backlightOf(policy_.settings().lcdBrightness));
}

domain::PowerPolicy::Settings PowerHost::readSettings() const
{
    domain::PowerPolicy::Settings s;
    if (settings_ == nullptr)
        return s;
    if (settings_->spec("system.lcdBrightness") != nullptr)
        s.lcdBrightness = static_cast<int>(std::lround(settings_->get("system.lcdBrightness", 0)));
    if (settings_->spec("system.screenSaver") != nullptr)
        s.screenSaver = settings_->get("system.screenSaver", 0) >= 0.5f;
    s.screenSaver = s.screenSaver && screenSaverHere_;
    if (settings_->spec("system.autoStandby") != nullptr)
        s.autoStandby = settings_->get("system.autoStandby", 0) >= 0.5f;
    return s;
}

void PowerHost::apply(const domain::PowerPolicy::Decision& d)
{
    const auto caps = platform_ != nullptr ? platform_->caps() : hal::Capabilities {};
    if (d.backlightChanged && caps.backlight)
        if (auto* disp = platform_->display())
            disp->setBacklight(d.backlight);
    if (d.dimChanged)
    {
        if (platform_ != nullptr)
            platform_->power().setScreenDimmed(d.dimmed);
        if (dim_)
            dim_(d.dimmed);
    }
    if (d.enterStandby)
    {
        if (! standbyHere_ || ! standby_)
            return; // the desktop: no standby (the policy still reports it once; WAKE UP never comes)
        APP_LOG_INFO("power", "auto standby (4 h without activity)");
        standby_(); // the app saves first, then hands over to the boot menu, or refuses and calls woke()
    }
}

bool PowerHost::operation(double nowMs)
{
    domain::PowerPolicy::Decision d;
    const bool pass = policy_.operation(nowMs, d);
    apply(d);
    return pass;
}

void PowerHost::woke(double nowMs)
{
    apply(policy_.woke(nowMs));
}

void PowerHost::pollSensors(double nowMs)
{
    if (platform_ == nullptr && systemMonitor_ == nullptr)
        return;
    if (nowMs - lastSensorRead_ < kSensorEveryMs)
        return;
    lastSensorRead_ = nowMs;

    std::optional<float> tempOpt;
    if (systemMonitor_ != nullptr)
    {
        const auto snap = systemMonitor_->snapshot();
        if (std::isfinite(snap.tempC))
            tempOpt = snap.tempC;
    }
    else if (platform_ != nullptr)
    {
        tempOpt = platform_->sensors().socTemperatureC();
    }
    if (const auto tempC = tempOpt; tempC && std::isfinite(*tempC))
    {
        if (! thermalCaution_ && *tempC >= kThermalCautionC)
        {
            thermalCaution_ = true;
            APP_LOG_WARN("sensor", "SoC thermal caution: %.1f C (>= %.1f C)", static_cast<double>(*tempC),
                         static_cast<double>(kThermalCautionC));
            if (caution_)
                caution_("THERMAL CAUTION: >= 80 C");
        }
        else if (thermalCaution_ && *tempC < kThermalClearC)
        {
            thermalCaution_ = false;
        }
    }

    bool oc = false;
    if (platform_ != nullptr)
        oc = platform_->sensors().usbOvercurrent();
    if (oc && ! usbOvercurrent_)
    {
        usbOvercurrent_ = true;
        APP_LOG_WARN("sensor", "USB-A overcurrent detected (GPIO 110)");
        if (caution_)
            caution_("USB-A OVERCURRENT DETECTED");
    }
    else if (! oc && usbOvercurrent_)
    {
        usbOvercurrent_ = false;
    }
}

void PowerHost::frame(double nowMs, const engine::UiFeed* feed)
{
    pollSensors(nowMs);
    if (nowMs - lastRead_ >= kReadEveryMs)
    {
        lastRead_ = nowMs;
        if (const auto s = readSettings(); s.lcdBrightness != policy_.settings().lcdBrightness ||
                                           s.screenSaver != policy_.settings().screenSaver ||
                                           s.autoStandby != policy_.settings().autoStandby)
            apply(policy_.apply(s, nowMs));
        proDjLink_ = sources_.proDjLink && sources_.proDjLink();
        usbDevice_ = sources_.usbDevice && sources_.usbDevice();
        massStorage_ = sources_.massStorage && sources_.massStorage();
    }
    domain::PowerPolicy::Activity a;
    a.proDjLink = proDjLink_;
    a.usbDevice = usbDevice_;
    a.massStorage = massStorage_;
    if (feed != nullptr)
    {
        a.playing = feed->playing;
        for (const auto& m : feed->peak)
            if (m[0] >= kLevelLit || m[1] >= kLevelLit)
            {
                a.levelLit = true;
                break;
            }
    }
    apply(policy_.tick(nowMs, a));
}
} // namespace app
