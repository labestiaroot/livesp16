#include "app/UtilitySync.h"

#include "app/SettingsValues.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "params/Params.h"

#include <cmath>

namespace app
{
using engine::bridge::ControlId;

UtilitySync::Config UtilitySync::wanted() const
{
    Config c;
    if (bus_ != nullptr)
    {
        const auto& r = bus_->project().ribbon;
        for (int s = 0; s < model::kRibbonUserSets; ++s)
            for (int k = 0; k < model::kRibbonItems; ++k)
            {
                const auto& item = r.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
                auto& p = c.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
                const auto* spec = item.target.empty() ? nullptr : params::find(item.target);
                p.target = spec != nullptr && spec->has(params::kStripTarget) ? static_cast<int>(spec->id) : -1;
                p.bottom = static_cast<float>(item.bottom);
                p.top = static_cast<float>(item.top);
            }
    }
    c.applyTo = static_cast<int>(std::lround(settings_.get("ribbon.applyTo", 0)));
    c.repeatZones = static_cast<int>(std::lround(settings_.get("ribbon.repeatZones", 0)));
    c.repeatPriority = static_cast<int>(std::lround(settings_.get("ribbon.repeatPriority", 0)));
    c.metronomeVolume = static_cast<int>(std::lround(settings_.get("transport.metronomeVolume", 0)));
    c.restartLfos = settings_.get("fx.restartLfoOnPlay", 0) >= 0.5f;
    return c;
}

void UtilitySync::frame()
{
    const auto c = wanted();
    if (applied_ && *applied_ == c)
        return;
    const bool all = ! applied_;
    const Config old = applied_.value_or(Config {});
    bool ok = true;
    const auto post = [&](ControlId id, float value, bool flag = false, int a = 0, int b = 0) {
        ok = bridge_.control(id, value, flag, a, b) && ok;
        ++posts_;
    };
    for (int s = 0; s < model::kRibbonUserSets; ++s)
        for (int k = 0; k < model::kRibbonItems; ++k)
        {
            const auto& p = c.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
            const auto& o = old.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
            if (all || p.target != o.target)
                post(ControlId::RibbonItemTarget, static_cast<float>(p.target), false, s, k);
            if (all || p.bottom != o.bottom)
                post(ControlId::RibbonItemRange, p.bottom, false, s, k);
            if (all || p.top != o.top)
                post(ControlId::RibbonItemRange, p.top, true, s, k);
        }
    if (all || c.applyTo != old.applyTo)
        post(ControlId::RibbonApplyTo, static_cast<float>(c.applyTo));
    if (all || c.repeatZones != old.repeatZones)
        post(ControlId::RibbonRepeatZones, static_cast<float>(c.repeatZones));
    if (all || c.repeatPriority != old.repeatPriority)
        post(ControlId::RibbonRepeatPriority, static_cast<float>(c.repeatPriority));
    if (all || c.metronomeVolume != old.metronomeVolume)
        post(ControlId::MetronomeVolume, static_cast<float>(c.metronomeVolume));
    if (all || c.restartLfos != old.restartLfos)
        post(ControlId::FxRestartLfos, 0, c.restartLfos);
    if (ok)
        applied_ = c;
    else
        applied_.reset(); // the bridge was full: everything again next frame
}
} // namespace app
