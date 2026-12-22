// FrameArea ParamSources: RackValues (rack.volume/pan/sendA/sendB) and AfsValues (ANALOG FILTER SLOT + board loop).
#include "app/views/frame/FrameAreaInternal.h"

#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "domain/SystemSettings.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "gui/screens/mixer/Afs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace app
{
namespace
{
int formatRackPan(const void*, float v, char* buf, int n) noexcept
{
    const long p = std::lround(v);
    if (p == 0)
        return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "C");
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%c%ld", p < 0 ? 'L' : 'R', p < 0 ? -p : p);
}

int formatRackInt(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}
} // namespace

RackValues::RackValues(AppContext& c) noexcept : c_(c)
{
    volSpec_ = {
        .label = "VOLUME",
        .kind = gui::ColumnSpec::Kind::Integer,
        .minValue = 0.0f,
        .maxValue = 127.0f,
        .coarseStep = 1.0f,
        .fineStep = 1.0f,
        .format = &formatRackInt,
    };
    panSpec_ = {
        .label = "PAN",
        .kind = gui::ColumnSpec::Kind::Integer,
        .minValue = -64.0f,
        .maxValue = 64.0f,
        .bipolar = true,
        .coarseStep = 1.0f,
        .fineStep = 1.0f,
        .format = &formatRackPan,
    };
    sendASpec_ = {
        .label = "SEND A",
        .kind = gui::ColumnSpec::Kind::Integer,
        .minValue = 0.0f,
        .maxValue = 127.0f,
        .coarseStep = 1.0f,
        .fineStep = 1.0f,
        .format = &formatRackInt,
    };
    sendBSpec_ = {
        .label = "SEND B",
        .kind = gui::ColumnSpec::Kind::Integer,
        .minValue = 0.0f,
        .maxValue = 127.0f,
        .coarseStep = 1.0f,
        .fineStep = 1.0f,
        .format = &formatRackInt,
    };
    sendAPreSpec_ = {
        .label = "SEND A PRE",
        .kind = gui::ColumnSpec::Kind::Bool,
        .minValue = 0.0f,
        .maxValue = 1.0f,
        .coarseStep = 1.0f,
        .fineStep = 1.0f,
    };
    sendBPreSpec_ = {
        .label = "SEND B PRE",
        .kind = gui::ColumnSpec::Kind::Bool,
        .minValue = 0.0f,
        .maxValue = 1.0f,
        .coarseStep = 1.0f,
        .fineStep = 1.0f,
    };
}

const gui::ColumnSpec* RackValues::spec(std::string_view key) const
{
    if (key == "rack.volume")
        return &volSpec_;
    if (key == "rack.pan")
        return &panSpec_;
    if (key == "rack.sendA")
        return &sendASpec_;
    if (key == "rack.sendB")
        return &sendBSpec_;
    if (key == "rack.sendAPreFader")
        return &sendAPreSpec_;
    if (key == "rack.sendBPreFader")
        return &sendBPreSpec_;
    return nullptr;
}

float RackValues::get(std::string_view key, std::uint16_t scope) const
{
    const int rack = (scope >> 4) & (base::kRacks - 1);
    const auto& rb = c_.bus->project().scenes[frameAt(rack)].bus;
    if (key == "rack.volume")
        return static_cast<float>(std::clamp(rb.volume, 0, 127));
    if (key == "rack.pan")
        return static_cast<float>(std::clamp(rb.pan, -64, 64));
    if (key == "rack.sendA")
        return static_cast<float>(std::clamp(rb.sendA, 0, 127));
    if (key == "rack.sendB")
        return static_cast<float>(std::clamp(rb.sendB, 0, 127));
    if (key == "rack.sendAPreFader")
        return rb.sendAPreFader ? 1.0f : 0.0f;
    if (key == "rack.sendBPreFader")
        return rb.sendBPreFader ? 1.0f : 0.0f;
    return 0.0f;
}

void RackValues::set(std::string_view key, std::uint16_t scope, float value)
{
    const int rack = (scope >> 4) & (base::kRacks - 1);
    model::RackBus next = c_.bus->project().scenes[frameAt(rack)].bus;
    if (key == "rack.volume")
        next.volume = std::clamp(static_cast<int>(std::lround(value)), 0, 127);
    else if (key == "rack.pan")
        next.pan = std::clamp(static_cast<int>(std::lround(value)), -64, 64);
    else if (key == "rack.sendA")
        next.sendA = std::clamp(static_cast<int>(std::lround(value)), 0, 127);
    else if (key == "rack.sendB")
        next.sendB = std::clamp(static_cast<int>(std::lround(value)), 0, 127);
    else if (key == "rack.sendAPreFader")
        next.sendAPreFader = value >= 0.5f;
    else if (key == "rack.sendBPreFader")
        next.sendBPreFader = value >= 0.5f;
    else
        return;
    c_.bus->execute(std::make_unique<edit::SetRackBus>(rack, next, edit::Coalesce::Yes));
}

const gui::ColumnSpec* AfsValues::spec(std::string_view key) const
{
    return gui::screens::afsColumn(key);
}

float AfsValues::get(std::string_view key, std::uint16_t) const
{
    const auto& a = domain::frame::afsOf(c_.bus->project(), scene());
    const auto cfg = engine::scene::afsConfigOf(a);
    if (key == "afs.active")
        return a.enabled ? 1.0f : 0.0f;
    if (key == "afs.insertTrack")
        return static_cast<float>(cfg.track + 1);
    if (key == "afs.insertOrder")
        return cfg.postFx ? 1.0f : 0.0f;
    if (key == "afs.targetKind")
        return static_cast<float>(static_cast<int>(cfg.targetKind));
    if (key == "afs.targetRack")
        return static_cast<float>(cfg.targetRack);
    if (key == "afs.processor")
        return 0.0f; // EXTERNAL: the analog filter itself (no digital model)
    if (key == "afs.latency")
        return c_.engine != nullptr ? static_cast<float>(c_.engine->feed().afsLatency) : 0.0f;
    if (key == "afs.loop") // 1 = the send and the return are there
        return c_.engine != nullptr && c_.engine->feed().afsLoop ? 1.0f : 0.0f;
    if (const auto it = memory_.find(key); it != memory_.end())
        return it->second;
    const auto* p = gui::screens::afsParam(key);
    return p != nullptr ? p->defaultValue : 0.0f;
}

void AfsValues::set(std::string_view key, std::uint16_t, float value)
{
    const auto* p = gui::screens::afsParam(key);
    if (p == nullptr)
        return;
    value = std::clamp(value, p->column.minValue, p->column.maxValue);
    const int v = static_cast<int>(value + 0.5f);
    if (key == "afs.ping")
    {
        if (c_.engine != nullptr)
            c_.engine->bridge().control(engine::bridge::ControlId::AfsPing, 0.0f);
        memory_[std::string(key)] = value;
        return;
    }
    if (key == "afs.latency" || key == "afs.processor" || key == "afs.loop")
        return; // a measurement / a fact, not a setting
    if (key == "afs.drive" || key == "afs.hpCutoff")
    {
        memory_[std::string(key)] = value;
        if (key == "afs.drive" && c_.engine != nullptr)
            c_.engine->bridge().control(engine::bridge::ControlId::AfsDrive, static_cast<float>(v));
        return;
    }
    auto a = domain::frame::afsOf(c_.bus->project(), scene());
    const auto cfg = engine::scene::afsConfigOf(a);
    const auto order = [&a](bool post)
    {
        a.routeMode = post ? model::AfsRouteMode::Post : model::AfsRouteMode::Pre;
        a.sendMode = post ? 1 : 0; // the stock send mode (PreFx / PostFx) says the same
    };
    if (key == "afs.active")
    {
        a.enabled = v != 0;
        if (a.enabled && a.routeMode == model::AfsRouteMode::Off)
            a.routeMode = a.sendTrack < 0 ? model::AfsRouteMode::Master
                                          : (cfg.postFx ? model::AfsRouteMode::Post : model::AfsRouteMode::Pre);
    }
    else if (key == "afs.insertTrack")
    {
        a.sendTrack = v - 1;
        if (v == 0)
        {
            a.targetKind = model::AfsTargetKind::Master;
            a.targetRack = 0;
            a.routeMode = model::AfsRouteMode::Master;
        }
        else
        {
            a.targetKind = model::AfsTargetKind::Track;
            a.targetRack = scene();
            order(cfg.postFx);
        }
    }
    else if (key == "afs.insertOrder")
    {
        if (cfg.targetKind == model::AfsTargetKind::Master)
            return; // MASTER has no order (the row is greyed)
        order(v != 0);
    }
    else if (key == "afs.targetKind")
    {
        const auto k = static_cast<model::AfsTargetKind>(std::clamp(v, 0, 2));
        a.targetKind = k;
        if (k == model::AfsTargetKind::Master)
        {
            a.sendTrack = -1;
            a.targetRack = 0;
            a.routeMode = model::AfsRouteMode::Master;
        }
        else if (k == model::AfsTargetKind::Rack)
        {
            a.sendTrack = -1;
            order(cfg.postFx);
        }
        else
        {
            if (a.sendTrack < 0)
                a.sendTrack = 0;
            order(cfg.postFx);
        }
    }
    else if (key == "afs.targetRack")
    {
        a.targetRack = std::clamp(v, 0, base::kRacks - 1);
    }
    else
        return; // LP CUTOFF / RESONANCE: analog pots only, nothing reads them
    c_.bus->execute(domain::frame::setAfs(c_.bus->project(), scene(), a));
}

// Every UI frame: the board and the computer's loop pairs follow.
void AfsValues::frame()
{
    if (c_.engine == nullptr)
        return;
    if (auto* board = c_.analogLoop)
    {
        if (! loopSelected_)
        {
            board->selectLoop();
            loopSelected_ = true;
        }
        const bool hwLimiter = c_.settings != nullptr ? (c_.settings->get(domain::system::kHwLimiterKey, 0) >= 0.5f)
                                                      : domain::system::kHwLimiterDefault;
        if (! lastLimiter_ || *lastLimiter_ != hwLimiter)
        {
            board->setLimiter(hwLimiter);
            lastLimiter_ = hwLimiter;
        }
        board->setHighpassCv(static_cast<std::uint16_t>(std::lround(get("afs.hpCutoff", 0))));
    }
    else if (c_.settings != nullptr)
        c_.engine->setLoopPairs(static_cast<int>(std::lround(c_.settings->get("audio.out.afsSend", 0))),
                                static_cast<int>(std::lround(c_.settings->get("audio.in.afsReturn", 0))));
    const bool masterLimiter = c_.settings != nullptr ? (c_.settings->get(domain::system::kMasterLimiterKey, 0) >= 0.5f)
                                                      : domain::system::kMasterLimiterDefault;
    if (! lastMasterLimiter_ || *lastMasterLimiter_ != masterLimiter)
    {
        if (c_.engine->bridge().control(engine::bridge::ControlId::MasterLimiter, 0.0f, masterLimiter))
            lastMasterLimiter_ = masterLimiter;
    }
    const float rawLatency = c_.settings != nullptr ? c_.settings->get(domain::system::kLiveInputLatencyKey, 0)
                                                    : static_cast<float>(domain::system::kLiveInputLatencyDefault);
    const int inputLatency = std::isfinite(rawLatency) ? std::clamp(static_cast<int>(std::lround(rawLatency)), 0,
                                                                    domain::system::kLiveInputLatencyMax)
                                                       : domain::system::kLiveInputLatencyDefault;
    if (! lastInputLatency_ || *lastInputLatency_ != inputLatency)
    {
        if (c_.engine->bridge().control(engine::bridge::ControlId::SamplingLatency, static_cast<float>(inputLatency)))
            lastInputLatency_ = inputLatency;
    }
}

int AfsValues::scene() const
{
    const auto* st = c_.state();
    if (st != nullptr)
        return st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                     : ((st->scene - 1) & (base::kScenes - 1));
    return c_.bus->project().settings.currentScene & (base::kScenes - 1);
}
} // namespace app
