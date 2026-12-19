#include "app/UtilitySync.h"

#include "app/SettingsValues.h"
#include "edit/CommandBus.h"
#include "engine/bridge/EngineBridge.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace app
{
using engine::bridge::ControlId;
using engine::bridge::SwitchMsg;
using engine::bridge::SwitchOp;

namespace
{
constexpr std::string_view stretchBackendName(int index) noexcept
{
    constexpr std::string_view kBackends[] = {"wsola", "pvoc", "none"};
    return kBackends[static_cast<std::size_t>(std::clamp(index, 0, 2))];
}
} // namespace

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
                p.bottom = static_cast<float>(item.bottom);
                p.top = static_cast<float>(item.top);
                if (item.target.empty())
                {
                    p.target = -1;
                    p.kind = 0;
                }
                else if (item.kind == 0)
                {
                    const auto* spec = params::find(item.target);
                    p.target = spec != nullptr && spec->has(params::kStripTarget) ? static_cast<int>(spec->id) : -1;
                    p.kind = 0;
                }
                else if (item.kind <= 3)
                {
                    p.target = -1;
                    p.kind = item.kind;
                    p.clapId = item.clapId;
                    p.scope = item.scope;
                    p.ccNo = item.ccNo;
                    p.channel = item.channel;
                    p.flags = item.flags;
                }
            }
    }
    c.applyTo = static_cast<int>(std::lround(settings_.get("ribbon.applyTo", 0)));
    c.repeatZones = static_cast<int>(std::lround(settings_.get("ribbon.repeatZones", 0)));
    c.repeatPriority = static_cast<int>(std::lround(settings_.get("ribbon.repeatPriority", 0)));
    c.metronomeVolume = static_cast<int>(std::lround(settings_.get("transport.metronomeVolume", 0)));
    c.metronomeMonitor = static_cast<int>(std::lround(settings_.get("transport.metronomeMonitor", 0)));
    c.restartLfos = settings_.get("fx.restartLfoOnPlay", 0) >= 0.5f;
    c.stretchBackend = std::clamp(static_cast<int>(std::lround(settings_.get("audio.stretchBackend", 0))), 0, 2);
    c.switchContinue = settings_.get("scene.switchMode", 0) >= 0.5f;
    c.sceneBpmPolicy = std::clamp(static_cast<int>(std::lround(settings_.get("scene.bpmPolicy", 0))), 0, 2);
    c.arrangementLoop = settings_.get("arrangement.loop", 0) >= 0.5f;
    c.nudgeAmount = std::clamp(static_cast<int>(std::lround(settings_.get("transport.nudgeAmount", 0))), 1, 10);
    c.midiCcResend = settings_.get("midi.ccResend", 0) >= 0.5f ? 1 : 0;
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
    const auto postSwitch = [&](SwitchOp op, bool flag) {
        SwitchMsg msg {};
        msg.op = op;
        msg.flag = flag;
        ok = bridge_.post(msg) && ok;
        ++posts_;
    };
    for (int s = 0; s < model::kRibbonUserSets; ++s)
        for (int k = 0; k < model::kRibbonItems; ++k)
        {
            const auto& p = c.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
            const auto& o = old.user[static_cast<std::size_t>(s)][static_cast<std::size_t>(k)];
            const bool targetDiff = all || p.kind != o.kind || p.target != o.target || p.clapId != o.clapId ||
                                    p.scope != o.scope || p.ccNo != o.ccNo || p.channel != o.channel ||
                                    p.flags != o.flags;
            if (targetDiff)
            {
                if (p.kind == 0)
                    post(ControlId::RibbonItemTarget, static_cast<float>(p.target), false, s, k);
                else
                {
                    engine::bridge::RibbonTargetMsg msg;
                    msg.clapId = p.clapId;
                    msg.scope = p.scope;
                    msg.set = static_cast<std::uint8_t>(s);
                    msg.place = static_cast<std::uint8_t>(k);
                    msg.kind = p.kind;
                    msg.ccNo = p.ccNo;
                    msg.channel = p.channel;
                    msg.flags = p.flags;
                    msg.paramId = -1;
                    ok = bridge_.post(msg) && ok;
                    ++posts_;
                }
            }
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
    if (all || c.metronomeMonitor != old.metronomeMonitor)
        post(ControlId::MetronomeMonitor, static_cast<float>(c.metronomeMonitor));
    if (all || c.restartLfos != old.restartLfos)
        post(ControlId::FxRestartLfos, 0, c.restartLfos);
    if (all || c.stretchBackend != old.stretchBackend)
    {
        const bool selected = bridge_.selectStretchBackend(stretchBackendName(c.stretchBackend));
        ok = selected && ok;
        if (selected)
            ++posts_;
    }
    if (all || c.switchContinue != old.switchContinue)
        postSwitch(SwitchOp::Continue, c.switchContinue);
    if (all || (c.sceneBpmPolicy == 0) != (old.sceneBpmPolicy == 0))
        postSwitch(SwitchOp::FollowSceneBpm, c.sceneBpmPolicy == 0);
    if (all || c.arrangementLoop != old.arrangementLoop)
        postSwitch(SwitchOp::ArrangementLoop, c.arrangementLoop);
    if (all || c.nudgeAmount != old.nudgeAmount)
        post(ControlId::NudgeAmount, static_cast<float>(c.nudgeAmount));
    if (all || c.midiCcResend != old.midiCcResend)
        post(ControlId::MidiCcResend, static_cast<float>(c.midiCcResend));
    if (ok)
        applied_ = c;
    else
        applied_.reset(); // the bridge was full: everything again next frame
}
} // namespace app
