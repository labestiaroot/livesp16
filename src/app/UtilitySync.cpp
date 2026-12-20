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
    c.applyTo = static_cast<int>(std::lround(settings_.get(params::SettingId::RibbonApplyTo, 0)));
    c.repeatZones = static_cast<int>(std::lround(settings_.get(params::SettingId::RibbonRepeatZones, 0)));
    c.repeatPriority = static_cast<int>(std::lround(settings_.get(params::SettingId::RibbonRepeatPriority, 0)));
    c.metronomeVolume = static_cast<int>(std::lround(settings_.get(params::SettingId::TransportMetronomeVolume, 0)));
    c.metronomeMonitor = static_cast<int>(std::lround(settings_.get(params::SettingId::TransportMetronomeMonitor, 0)));
    c.restartLfos = settings_.get(params::SettingId::FxRestartLfoOnPlay, 0) >= 0.5f;
    c.stretchBackend = std::clamp(static_cast<int>(std::lround(settings_.get(params::SettingId::AudioStretchBackend, 0))), 0, 2);
    c.switchContinue = settings_.get(params::SettingId::SceneSwitchMode, 0) >= 0.5f;
    c.sceneBpmPolicy = std::clamp(static_cast<int>(std::lround(settings_.get(params::SettingId::SceneBpmPolicy, 0))), 0, 2);
    c.arrangementLoop = settings_.get(params::SettingId::ArrangementLoop, 0) >= 0.5f;
    c.nudgeAmount = std::clamp(static_cast<int>(std::lround(settings_.get(params::SettingId::TransportNudgeAmount, 0))), 1, 10);
    c.midiCcResend = settings_.get(params::SettingId::MidiCcResend, 0) >= 0.5f ? 1 : 0;
    c.outputTrim = std::clamp(static_cast<int>(std::lround(settings_.get(params::SettingId::AudioOutputTrim, 0))), 0, 1023);
    c.samplingPreRoll = std::clamp(static_cast<int>(std::lround(settings_.get(params::SettingId::SamplingPreRoll, 0))), 0, 100);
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
    std::uint64_t framePosts = 0;
    const auto post = [&](ControlId id, float value, bool flag = false, int a = 0, int b = 0) {
        const bool sent = bridge_.control(id, value, flag, a, b);
        ok = sent && ok;
        if (sent)
            ++framePosts;
    };
    const auto postSwitch = [&](SwitchOp op, bool flag) {
        SwitchMsg msg {};
        msg.op = op;
        msg.flag = flag;
        const bool sent = bridge_.post(msg);
        ok = sent && ok;
        if (sent)
            ++framePosts;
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
                    const bool sent = bridge_.post(msg);
                    ok = sent && ok;
                    if (sent)
                        ++framePosts;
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
    bool stretchBackendChanged = false;
    if (! appliedStretchBackend_ || *appliedStretchBackend_ != c.stretchBackend)
    {
        const bool selected = bridge_.selectStretchBackend(stretchBackendName(c.stretchBackend));
        ok = selected && ok;
        if (selected)
        {
            stretchBackendChanged = true;
            ++framePosts;
        }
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
    if (all || c.outputTrim != old.outputTrim)
        post(ControlId::OutputTrim, static_cast<float>(c.outputTrim));
    if (all || c.samplingPreRoll != old.samplingPreRoll)
        post(ControlId::SamplingPreRoll, static_cast<float>(c.samplingPreRoll));
    if (ok)
    {
        applied_ = c;
        if (stretchBackendChanged)
            appliedStretchBackend_ = c.stretchBackend;
        posts_ += framePosts;
    }
    else
        applied_.reset(); // the bridge was full: everything again next frame
}
} // namespace app
