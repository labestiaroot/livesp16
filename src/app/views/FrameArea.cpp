// The Frame area's views and commands (app/views/Areas.h): MIXER (bus FX names, the bus page), ANALOG FILTER (afs.*),
// ARRANGER (rows, every arranger.* command, edit.undo / redo), SCENE MANAGER (the sceneManager view and its scene /
// pattern / steps / track edits, scene.queue to the engine's switcher with the selection following the switch),
// BPM/QUANTIZE; PROJECT (app/views/frame/ProjectViews.cpp) and RENDER AUDIO (app/views/frame/RenderViews.cpp). The
// edits are domain:: operations through the CommandBus; this file only translates UiCommand ↔ domain and fills views.
#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "app/views/frame/FrameParts.h"
#include "domain/Arrangement.h"
#include "domain/FrameOps.h"
#include "domain/InputBpm.h"
#include "domain/SceneOps.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/fx/XyFx.h"
#include "engine/scene/SceneImage.h"
#include "gui/core/UiState.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/bpmquantize/BpmQuantizeView.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "model/Project.h"
#include "viewmodel/UiStateView.h"
#include "viewmodel/XyFxView.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace app
{
namespace
{
namespace arr = domain::arrangement;
namespace sc = domain::scenes;
using gui::UiCommand;
using SwitchMsg = engine::bridge::SwitchMsg;
using SwitchOp = engine::bridge::SwitchOp;

std::size_t at(int i) noexcept { return static_cast<std::size_t>(i); }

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

class RackValues final : public gui::ParamSource
{
public:
    explicit RackValues(AppContext& c) noexcept : c_(c)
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
    }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (key == "rack.volume")
            return &volSpec_;
        if (key == "rack.pan")
            return &panSpec_;
        if (key == "rack.sendA")
            return &sendASpec_;
        if (key == "rack.sendB")
            return &sendBSpec_;
        return nullptr;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const int rack = (scope >> 4) & (base::kRacks - 1);
        const auto& rb = c_.bus->project().scenes[at(rack)].bus;
        if (key == "rack.volume")
            return static_cast<float>(std::clamp(rb.volume, 0, 127));
        if (key == "rack.pan")
            return static_cast<float>(std::clamp(rb.pan, -64, 64));
        if (key == "rack.sendA")
            return static_cast<float>(std::clamp(rb.sendA, 0, 127));
        if (key == "rack.sendB")
            return static_cast<float>(std::clamp(rb.sendB, 0, 127));
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const int rack = (scope >> 4) & (base::kRacks - 1);
        model::RackBus next = c_.bus->project().scenes[at(rack)].bus;
        if (key == "rack.volume")
            next.volume = std::clamp(static_cast<int>(std::lround(value)), 0, 127);
        else if (key == "rack.pan")
            next.pan = std::clamp(static_cast<int>(std::lround(value)), -64, 64);
        else if (key == "rack.sendA")
            next.sendA = std::clamp(static_cast<int>(std::lround(value)), 0, 127);
        else if (key == "rack.sendB")
            next.sendB = std::clamp(static_cast<int>(std::lround(value)), 0, 127);
        else
            return;
        c_.bus->execute(std::make_unique<edit::SetRackBus>(rack, next, edit::Coalesce::Yes));
    }

private:
    AppContext& c_;
    gui::ColumnSpec volSpec_ {}, panSpec_ {}, sendASpec_ {}, sendBSpec_ {};
};

class SetScopeOnlyQuiet final : public edit::Command
{
public:
    explicit SetScopeOnlyQuiet(model::PatternScope scope) noexcept : Command(edit::CommandKind::Other), scope_(scope) {}
    std::string_view label() const override { return "PATTERN SCOPE"; }
    void apply(model::Project& p) override { p.settings.patternScope = scope_; }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet&) const override {}
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    model::PatternScope scope_;
};

class SyncActivePatternsQuiet final : public edit::Command
{
public:
    explicit SyncActivePatternsQuiet(const engine::seq::ScenePatternSwitcher& sw) noexcept
        : Command(edit::CommandKind::Other)
    {
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < base::kTracks; ++t)
                patterns_[at(s)][at(t)] = sw.activePatternFor(s, t);
    }
    std::string_view label() const override { return "SYNC PATTERNS"; }
    void apply(model::Project& p) override
    {
        for (int s = 0; s < base::kScenes; ++s)
            p.scenes[at(s)].trackPatterns = patterns_[at(s)];
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet&) const override {}
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    std::array<std::array<std::uint8_t, base::kTracks>, base::kScenes> patterns_ {};
};

// The ANALOG FILTER SLOT's keys (gui/screens/mixer/Afs.h) and the unit's filter board. ACTIVE, INSERT TRACK and INSERT
// ORDER are the model's analog filter send of the current scene (domain::frame::afsOf; the engine reads them from the
// scene images: engine::scene::afsConfigOf). DRIVE and HP CUTOFF follow the panel's pots (kept for the session, as on
// the reference: the pots are the values): DRIVE goes to the engine, HP CUTOFF to the board's DAC. afs.ping asks the
// engine to measure the loop; afs.latency is its last result. frame(): the board's filter select (on the send /
// return loop, whatever ACTIVE: the engine sends MASTER or a track round it), its limiter (on, as the stock firmware
// sets it at start) and the HP CUTOFF CV; on a computer, the interface pairs of AFS SEND / AFS RETURN (UTILITY ›
// OUTPUT CHANNEL MAP).
class AfsValues final : public gui::ParamSource
{
public:
    explicit AfsValues(AppContext& c) noexcept : c_(c) {}
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::screens::afsColumn(key); }
    float get(std::string_view key, std::uint16_t) const override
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
    void set(std::string_view key, std::uint16_t, float value) override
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
        const auto order = [&a](bool post) {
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
            if (cfg.track < 0)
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
    void frame()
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
            const bool hwLimiter = c_.settings != nullptr
                                       ? (c_.settings->get(domain::system::kHwLimiterKey, 0) >= 0.5f)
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
        const bool masterLimiter = c_.settings != nullptr
                                       ? (c_.settings->get(domain::system::kMasterLimiterKey, 0) >= 0.5f)
                                       : domain::system::kMasterLimiterDefault;
        if (! lastMasterLimiter_ || *lastMasterLimiter_ != masterLimiter)
        {
            if (c_.engine->bridge().control(engine::bridge::ControlId::MasterLimiter, 0.0f, masterLimiter))
                lastMasterLimiter_ = masterLimiter;
        }
        const float rawLatency = c_.settings != nullptr
                                     ? c_.settings->get(domain::system::kLiveInputLatencyKey, 0)
                                     : static_cast<float>(domain::system::kLiveInputLatencyDefault);
        const int inputLatency = std::isfinite(rawLatency)
                                     ? std::clamp(static_cast<int>(std::lround(rawLatency)), 0,
                                                  domain::system::kLiveInputLatencyMax)
                                     : domain::system::kLiveInputLatencyDefault;
        if (! lastInputLatency_ || *lastInputLatency_ != inputLatency)
        {
            if (c_.engine->bridge().control(engine::bridge::ControlId::SamplingLatency,
                                            static_cast<float>(inputLatency)))
                lastInputLatency_ = inputLatency;
        }
    }

private:
    int scene() const
    {
        const auto* st = c_.state();
        if (st != nullptr)
            return st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                         : ((st->scene - 1) & (base::kScenes - 1));
        return c_.bus->project().settings.currentScene & (base::kScenes - 1);
    }
    AppContext& c_;
    std::map<std::string, float, std::less<>> memory_;
    bool loopSelected_ = false;
    std::optional<bool> lastLimiter_;
    std::optional<bool> lastMasterLimiter_;
    std::optional<int> lastInputLatency_;
};

class XyFxCommand final : public edit::Command
{
public:
    enum class Field : int { Effect, X, Y, Hold, Latch, Mix, Strip, Output, Bypass };
    XyFxCommand(Field f, float value) noexcept : Command(edit::CommandKind::Other), field_(f), value_(value) {}
    std::string_view label() const override { return "XY FX"; }
    void apply(model::Project& p) override
    {
        switch (field_)
        {
        case Field::Effect:
            p.xyFx.effect = std::clamp(static_cast<int>(value_ + 0.5f), 0, engine::fxbank::kXyFxCount - 1);
            break;
        case Field::X: p.xyFx.x = std::clamp(value_, 0.0f, 1.0f); break;
        case Field::Y: p.xyFx.y = std::clamp(value_, 0.0f, 1.0f); break;
        case Field::Hold: p.xyFx.hold = value_ >= 0.5f; break;
        case Field::Latch: p.xyFx.latch = value_ >= 0.5f; break;
        case Field::Mix: p.xyFx.mix = std::clamp(value_, 0.0f, 1.0f); break;
        case Field::Strip: p.xyFx.stripEnabled = value_ >= 0.5f; break;
        case Field::Output: p.xyFx.output = std::clamp(static_cast<int>(value_ + 0.5f), 0, 15); break;
        case Field::Bypass:
            p.xyFx.bypassed = value_ >= 0.5f;
            p.xyFx.active = value_ < 0.5f;
            break;
        }
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet& changes) const override { changes.add(edit::StructuralChange {edit::Structure::Project}); }
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    Field field_;
    float value_;
};

struct FrameState
{
    explicit FrameState(AppContext& c) : ctx(c), afs(c), rackValues(c) {}
    AppContext& ctx;

    arr::RowClipboard rows;
    std::vector<gui::screens::ArrangerRow> arrangerRows;
    gui::screens::ArrangerView arranger;

    sc::Clipboard clip;
    std::array<gui::screens::SceneSlot, base::kScenes> slots {};
    gui::screens::SceneManagerView sceneManager;
    std::uint64_t cachedState = ~0ull;
    const model::Project* cachedProject = nullptr;
    std::uint64_t seenBlocks = 0;
    int requestedScene = -1, requestedPattern = -1; // a switch posted to the engine, not yet seen in its feed
    edit::Subscription opened;

    gui::screens::MixerView mixer;
    int busPage = 0;
    gui::screens::BpmQuantizeView bpm;
    viewmodel::XyFxView xyFx;
    std::unique_ptr<domain::InputBpm> inputBpm; // AUDIO INPUT BPM: made on the panel's first read
    double nowMs = 0;                           // the last UI frame's time
    double lastDspWarnToastMs = -1e9;
    int rememberedQuantize = domain::frame::kRecordQuantizeDefault;
    AfsValues afs;
    RackValues rackValues;

    viewmodel::SceneBpmPrompt bpmPrompt() const noexcept
    {
        return ctx.host != nullptr ? ctx.host->state().sceneBpmPrompt : viewmodel::SceneBpmPrompt {};
    }
    void setBpmPrompt(const viewmodel::SceneBpmPrompt& p) noexcept
    {
        if (ctx.host != nullptr)
            ctx.host->state().sceneBpmPrompt = p;
    }
    void clearBpmPrompt() noexcept { setBpmPrompt({}); }

    const model::Project& project() const { return ctx.bus->project(); }
    bool run(std::unique_ptr<edit::Command> c) { return ctx.bus->execute(std::move(c)); } // false: none, or refused
    // The current scene / pattern (0-based): focusedScene when focused, else the UI's playing scene, else the model's.
    std::pair<int, int> current() const
    {
        if (const auto* st = ctx.state())
        {
            const int scene = st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                                    : ((st->scene - 1) & (base::kScenes - 1));
            return {scene, (st->pattern - 1) & (base::kPatterns - 1)};
        }
        return {project().settings.currentScene & (base::kScenes - 1),
                project().settings.currentPattern & (base::kPatterns - 1)};
    }
    bool playing() const { return ctx.engine != nullptr && ctx.engine->feed().playing; }

    // ---- scene / pattern switch
    bool queueDirect(int scene, int pattern, bool applyBpm)
    {
        scene &= base::kScenes - 1;
        pattern &= base::kPatterns - 1;
        if (ctx.engine != nullptr)
        {
            SwitchMsg m;
            m.op = SwitchOp::Request;
            m.scene = static_cast<std::uint8_t>(scene);
            m.pattern = static_cast<std::uint8_t>(pattern);
            m.flag = applyBpm;
            if (! ctx.engine->bridge().post(m))
                return false;
            requestedScene = scene;
            requestedPattern = pattern;
            if (playing())
                return true; // the engine switches at the boundary; follow() takes it into the model
        }
        run(sc::setCurrent(project(), scene, pattern)); // stopped: at once (SCN-021)
        return true;
    }
    bool queue(int scene, int pattern)
    {
        scene &= base::kScenes - 1;
        pattern &= base::kPatterns - 1;
        if (ctx.settings != nullptr)
        {
            const int policy = std::clamp(static_cast<int>(std::lround(ctx.settings->get("scene.bpmPolicy", 0))), 0, 2);
            if (policy == 1) // ASK (SCN-004/SCN-005)
            {
                const int curScene = playing() ? (ctx.engine->feed().scene & (base::kScenes - 1))
                                               : (project().settings.currentScene & (base::kScenes - 1));
                const auto& sbpm = project().scenes[at(scene)].bpm;
                const double curBpm = (ctx.engine != nullptr && ctx.engine->feed().bpm > 0.0f)
                                          ? static_cast<double>(ctx.engine->feed().bpm)
                                          : project().settings.tempo;
                if (scene != curScene && sbpm.has_value() && std::isfinite(*sbpm) && *sbpm > 0.0 &&
                    std::fabs(*sbpm - curBpm) >= 0.05)
                {
                    setBpmPrompt({true, static_cast<std::int8_t>(scene), static_cast<std::int8_t>(pattern),
                                  static_cast<float>(*sbpm)});
                    return true;
                }
            }
        }
        if (bpmPrompt().pending)
            clearBpmPrompt();
        return queueDirect(scene, pattern, false);
    }
    // Once per frame: the model's selection follows the switches the engine made (queued ones, the arranger's).
    void follow()
    {
        if (ctx.engine == nullptr)
            return;
        const auto feed = ctx.engine->feed();
        if (feed.blocks == seenBlocks)
            return; // the engine is not running: nothing new
        seenBlocks = feed.blocks;
        if (requestedScene >= 0)
        {
            if (feed.scene != requestedScene || feed.pattern != requestedPattern)
            {
                if (feed.playing || feed.pendingScene >= 0)
                    return; // still on its way
            }
            requestedScene = requestedPattern = -1;
        }
        run(sc::setCurrent(project(), feed.scene, feed.pattern));
        const auto& sw = ctx.engine->engine().switcher();
        bool differs = false;
        for (int s = 0; s < base::kScenes && ! differs; ++s)
            for (int t = 0; t < base::kTracks && ! differs; ++t)
                differs = project().scenes[at(s)].trackPatterns[at(t)] != sw.activePatternFor(s, t);
        if (differs)
            run(std::make_unique<SyncActivePatternsQuiet>(sw));
    }
    // A project was opened: the engine starts from its saved selection.
    void opened_(const edit::ChangeSet& changes)
    {
        if (changes.touches(edit::Structure::Project))
        {
            if (bpmPrompt().pending)
                clearBpmPrompt();
            selectSaved();
        }
    }
    void selectSaved()
    {
        if (ctx.engine == nullptr || playing())
            return;
        const auto& s = project().settings;
        SwitchMsg m;
        m.op = SwitchOp::Request;
        m.scene = static_cast<std::uint8_t>(s.currentScene & (base::kScenes - 1));
        m.pattern = static_cast<std::uint8_t>(s.currentPattern & (base::kPatterns - 1));
        if (ctx.engine->bridge().post(m))
        {
            requestedScene = m.scene;
            requestedPattern = m.pattern;
        }
    }

    // ---- views
    const gui::screens::ArrangerView* arrangerView()
    {
        const auto& p = project();
        const int n = arr::rowCount(p);
        arrangerRows.resize(at(n));
        for (int r = 0; r < n; ++r)
        {
            const auto& s = p.arrangement.sections[at(r)];
            auto& row = arrangerRows[at(r)];
            row.scene = s.scene & (base::kScenes - 1);
            row.pattern = s.pattern & (base::kPatterns - 1);
            row.repeats = s.repeats;
            row.bpm = s.bpm ? static_cast<float>(*s.bpm) : 0.0f;
            row.length16 = arr::length16(p, s);
            row.rackMask = s.rackMask;
        }
        arranger.rows = arrangerRows;
        arranger.playing = -1;
        arranger.remaining = 0;
        if (ctx.engine != nullptr && p.settings.playArrangement)
        {
            const auto feed = ctx.engine->feed();
            if (feed.arrangerRow >= 0 && feed.arrangerRow < n)
            {
                arranger.playing = feed.arrangerRow;
                arranger.remaining = feed.arrangerRemaining;
            }
        }
        arranger.clipboardHasRow = rows.hasRow();
        return &arranger;
    }

    const gui::screens::SceneManagerView* sceneManagerView()
    {
        const auto& p = project();
        const auto state = ctx.bus->history().state();
        if (state != cachedState || &p != cachedProject)
        {
            cachedState = state;
            cachedProject = &p;
            ++sceneManager.revision;
            for (int s = 0; s < base::kScenes; ++s)
            {
                const auto& scene = p.scenes[at(s)];
                auto& slot = slots[at(s)];
                slot.name = scene.name;
                slot.hasContent = sc::hasContent(p, s);
                for (int pat = 0; pat < base::kPatterns; ++pat)
                {
                    const auto& src = scene.patterns[at(pat)];
                    auto& dst = slot.patterns[at(pat)];
                    dst.length = src.length;
                    dst.hasContent = false;
                    for (int t = 0; t < base::kTracks; ++t)
                    {
                        std::uint64_t bits = 0;
                        const auto& cells = src.cells[at(t)];
                        for (int st = 0; st < base::kStepsPerPattern; ++st)
                            if (cells[at(st)].trig == model::Trig::Full || cells[at(st)].trig == model::Trig::Half)
                                bits |= std::uint64_t {1} << st;
                        dst.triggers[at(t)] = bits;
                        dst.hasContent = dst.hasContent || bits != 0;
                    }
                }
            }
        }
        sceneManager.scenes = slots;
        sceneManager.pendingScene = sceneManager.pendingPattern = -1;
        sceneManager.queueHandled = ctx.engine != nullptr;
        if (ctx.engine != nullptr)
        {
            const auto feed = ctx.engine->feed();
            sceneManager.pendingScene = feed.pendingScene;
            sceneManager.pendingPattern = feed.pendingPattern;
        }
        return &sceneManager;
    }

    const gui::screens::MixerView* mixerView()
    {
        const auto& proj = project();
        const auto chainName = [](auto getter, int count, int& activeOut) -> std::string_view {
            activeOut = 0;
            std::string_view first = "NONE";
            for (int u = 0; u < count; ++u)
            {
                const auto& slot = getter(u);
                if (slot.type != model::EffectType::Off)
                {
                    if (first == "NONE")
                        first = domain::frame::effectName(slot.type);
                    if (! slot.bypass)
                        ++activeOut;
                }
            }
            return first;
        };
        mixer.sendFx = chainName([&proj](int u) -> const auto& { return proj.sendChainSlot(u); },
                                 proj.sendChainCount(), mixer.sendADevices);
        mixer.sendBFx = chainName([&proj](int u) -> const auto& { return proj.sendBChainSlot(u); },
                                  proj.sendBChainCount(), mixer.sendBDevices);
        mixer.masterFx = chainName([&proj](int u) -> const auto& { return proj.masterChainSlot(u); },
                                   proj.masterChainCount(), mixer.masterDevices);
        mixer.busPage = busPage;
        return &mixer;
    }

    const gui::screens::BpmQuantizeView* bpmView()
    {
        bpm.recordQuantize = domain::frame::recordQuantizeIndex(project().settings.padQuantize, rememberedQuantize);
        if (! inputBpm)
            inputBpm = std::make_unique<domain::InputBpm>(ctx.engine != nullptr ? &ctx.engine->engine() : nullptr);
        inputBpm->poll(nowMs);
        const auto reading = inputBpm->reading();
        bpm.audioValid = reading.valid;
        bpm.audioBpm = static_cast<float>(reading.bpm);
        bpm.audioSync = ctx.midi != nullptr && ctx.midi->audioSync().running();
        if (bpm.audioSync)
        {
            const auto st = ctx.midi->audioSync().status();
            bpm.syncState = static_cast<int>(st.state);
            bpm.syncBpm = st.bpm;
            bpm.barMarked = st.bar;
        }
        bpm.nudgeOffsetMs = ctx.engine != nullptr ? ctx.engine->feed().nudgeOffsetMs : 0.0f;
        return &bpm;
    }

    const viewmodel::XyFxView* xyFxView()
    {
        if (ctx.engine != nullptr)
        {
            const auto& x = ctx.engine->engine().xyFx();
            xyFx.effect = x.effect();
            const int eff = std::clamp(x.effect(), 0, engine::fxbank::kXyFxCount - 1);
            xyFx.effectName = engine::fxbank::kXyFxEffects[eff].label;
            xyFx.effectCount = engine::fxbank::kXyFxCount;
            for (int i = 0; i < engine::fxbank::kXyFxCount && i < static_cast<int>(xyFx.effectNames.size()); ++i)
                xyFx.effectNames[static_cast<std::size_t>(i)] = engine::fxbank::kXyFxEffects[i].label;
            xyFx.x = x.x();
            xyFx.y = x.y();
            xyFx.mix = x.mix();
            xyFx.hold = x.hold();
            xyFx.latch = x.latch();
            xyFx.strip = x.stripEnabled();
            xyFx.bypass = x.bypassed();
            xyFx.output = x.output();
            xyFx.active = x.running() || x.engaged();
            xyFx.running = x.running();
        }
        return &xyFx;
    }
};

void registerArranger(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView(params::RouteId::Arranger, [s] { return static_cast<const void*>(s->arrangerView()); });
    r.addCommand("arranger.insertCurrent", [s](const UiCommand& c) {
        const auto [scene, pattern] = s->current();
        return s->run(arr::insertRow(s->project(), c.a, arr::rowOf(scene, pattern)));
    });
    r.addCommand("arranger.move", [s](const UiCommand& c) { return s->run(arr::moveRow(s->project(), c.a, c.b)); });
    r.addCommand("arranger.duplicate", [s](const UiCommand& c) { return s->run(arr::duplicateRow(s->project(), c.a)); });
    r.addCommand("arranger.copy", [s](const UiCommand& c) { return s->rows.copy(s->project(), c.a); });
    r.addCommand("arranger.paste", [s](const UiCommand& c) { return s->run(s->rows.pasteBefore(s->project(), c.a)); });
    r.addCommand("arranger.delete", [s](const UiCommand& c) { return s->run(arr::deleteRow(s->project(), c.a)); });
    r.addCommand("arranger.clear", [s](const UiCommand&) { return s->run(arr::clear(s->project())); });
    const auto value = [](int field, int v) { return field == static_cast<int>(arr::RowField::Bpm) ? v / 10.0 : v; };
    r.addCommand("arranger.edit", [s, value](const UiCommand& c) {
        if (c.b < 0 || c.b > static_cast<int>(arr::RowField::Bpm))
            return false;
        return s->run(arr::editField(s->project(), c.a, static_cast<arr::RowField>(c.b), value(c.b, c.c)));
    });
    r.addCommand("arranger.setRackMask", [s](const UiCommand& c) {
        return s->run(arr::editRackMask(s->project(), c.a, static_cast<std::uint16_t>(c.b & 0xFFFF)));
    });
    r.addCommand("arranger.append", [s, value](const UiCommand& c) {
        if (c.a < 0 || c.a > static_cast<int>(arr::RowField::Bpm))
            return false;
        const auto [scene, pattern] = s->current();
        const auto row = arr::withField(arr::rowOf(scene, pattern), static_cast<arr::RowField>(c.a), value(c.a, c.b));
        return s->run(arr::appendRow(s->project(), row));
    });
    r.addCommand("arranger.start", [s](const UiCommand& c) {
        if (s->ctx.engine == nullptr || c.a < 0 || c.a >= arr::rowCount(s->project()))
            return false;
        SwitchMsg m;
        m.op = SwitchOp::ArrangerStart;
        m.value = static_cast<float>(c.a);
        return s->ctx.engine->bridge().post(m); // UI-305: the engine cues the row (PLAY starts there)
    });
    r.addCommand("edit.undo", [s](const UiCommand&) { return s->ctx.bus->undo(); });
    r.addCommand("edit.redo", [s](const UiCommand&) { return s->ctx.bus->redo(); });
}

void registerSceneManager(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    s->sceneManager.setName = [w = std::weak_ptr<FrameState>(s)](int scene, std::string_view name) {
        if (auto st = w.lock())
            st->run(sc::renameScene(st->project(), scene, name));
    };
    r.addView(params::RouteId::SceneManager, [s] { return static_cast<const void*>(s->sceneManagerView()); });
    r.addFrame([s](double now) {
        s->nowMs = now;
        if (s->inputBpm)
            s->inputBpm->idle(now); // the panel closed: the tap goes off
        s->follow();
        if (s->ctx.host != nullptr)
        {
            auto& st = s->ctx.host->state();
            if (st.pendingNoticeToast)
            {
                st.pendingNoticeToast = false;
                if (! st.notice.view().empty() && (s->lastDspWarnToastMs < 0 || now - s->lastDspWarnToastMs >= 5000.0))
                {
                    s->ctx.host->showToast(st.notice.view());
                    s->lastDspWarnToastMs = now;
                }
            }
        }
    });
    s->selectSaved(); // the project opened before the GUI (resume)
    s->opened = s->ctx.bus->subscribe([w = std::weak_ptr<FrameState>(s)](const edit::ChangeSet& c) {
        if (auto st = w.lock())
            st->opened_(c);
    });

    const auto sceneOf = [](int at) { return (at / base::kPatterns) & (base::kScenes - 1); };
    const auto patternOf = [](int at) { return at & (base::kPatterns - 1); };
    const auto showToast = [s](std::string_view msg) {
        if (s->ctx.host != nullptr)
            s->ctx.host->showToast(msg);
    };
    const auto hasUnsavedTakeTrack = [s, showToast](int scene, int track) -> bool {
        if (const auto* st = s->ctx.state())
        {
            const int curScene = st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                                       : ((st->scene - 1) & (base::kScenes - 1));
            if (scene == curScene && track >= 0 && track < base::kTracks && st->tracks[at(track)].unsavedTake)
            {
                showToast("Save temporary take before copying");
                return true;
            }
        }
        return false;
    };
    const auto hasUnsavedTakeScene = [s, showToast](int scene) -> bool {
        if (const auto* st = s->ctx.state())
        {
            const int curScene = st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                                       : ((st->scene - 1) & (base::kScenes - 1));
            if (scene == curScene)
                for (int t = 0; t < base::kTracks; ++t)
                    if (st->tracks[at(t)].unsavedTake)
                    {
                        showToast("Save temporary take before copying");
                        return true;
                    }
        }
        return false;
    };
    r.addCommand("scene.queue", [s](const UiCommand& c) { return s->queue(c.a, c.b); });
    r.addCommand("scene.bpmPrompt.apply", [s](const UiCommand&) {
        const auto p = s->bpmPrompt();
        if (! p.pending)
            return false;
        s->clearBpmPrompt();
        const bool ok = s->queueDirect(p.scene, p.pattern, true);
        if (ok && ! s->playing() && p.bpm > 0.0f)
            s->run(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(),
                                                    static_cast<double>(p.bpm), edit::Coalesce::No));
        return ok;
    });
    r.addCommand("scene.bpmPrompt.ignore", [s](const UiCommand&) {
        const auto p = s->bpmPrompt();
        if (! p.pending)
            return false;
        s->clearBpmPrompt();
        return s->queueDirect(p.scene, p.pattern, false);
    });
    r.addCommand("scene.bpmPrompt.cancel", [s](const UiCommand&) {
        if (! s->bpmPrompt().pending)
            return false;
        s->clearBpmPrompt();
        return true;
    });
    r.addCommand("scene.copy", [s, hasUnsavedTakeScene](const UiCommand& c) {
        if (c.a < 0 || c.a >= base::kScenes || hasUnsavedTakeScene(c.a))
            return false;
        if (s->ctx.plugins != nullptr)
            s->ctx.plugins->snapshotSceneStates(c.a);
        return s->clip.copyScene(s->project(), c.a);
    });
    r.addCommand("scene.copyTo", [s, hasUnsavedTakeScene, showToast](const UiCommand& c) {
        if (c.a < 0 || c.a >= base::kScenes || c.b < 0 || c.b >= base::kScenes || c.a == c.b ||
            hasUnsavedTakeScene(c.a))
            return false;
        if (s->ctx.plugins != nullptr)
            s->ctx.plugins->snapshotSceneStates(c.a);
        if (! s->run(sc::copySceneTo(s->project(), c.a, c.b)))
            return false;
        char buf[64] {};
        std::snprintf(buf, sizeof(buf), "Copied SCENE %02d -> SCENE %02d", c.a + 1, c.b + 1);
        showToast(buf);
        return true;
    });
    r.addCommand("scene.paste", [s](const UiCommand& c) { return s->run(s->clip.pasteScene(s->project(), c.a)); });
    r.addCommand("scene.swap", [s](const UiCommand& c) { return s->run(sc::swapScenes(s->project(), c.a, c.b)); });
    r.addCommand("scene.delete", [s](const UiCommand& c) {
        if (s->ctx.host != nullptr && s->ctx.host->state().deviceMatrixRack == c.a)
            s->ctx.host->state().deviceMatrixRack = -1; // the pinned rack is gone: follow the active scene again
        return s->run(sc::resetScene(s->project(), c.a));
    });
    r.addCommand("pattern.copy", [s](const UiCommand& c) { return s->clip.copyPattern(s->project(), c.a, c.b); });
    r.addCommand("pattern.paste", [s](const UiCommand& c) { return s->run(s->clip.pastePattern(s->project(), c.a, c.b)); });
    r.addCommand("pattern.swap", [=](const UiCommand& c) {
        return s->run(sc::swapPatterns(s->project(), sceneOf(c.a), patternOf(c.a), sceneOf(c.b), patternOf(c.b)));
    });
    r.addCommand("pattern.delete", [s](const UiCommand& c) { return s->run(sc::resetPattern(s->project(), c.a, c.b)); });
    constexpr int kByte = 8, kByteMask = 0xFF; // lint-ok: c packs first step << 8 | count
    r.addCommand("steps.copy", [=](const UiCommand& c) {
        return s->clip.copySteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b, (c.c >> kByte) & kByteMask, c.c & kByteMask);
    });
    r.addCommand("steps.paste", [=](const UiCommand& c) {
        return s->run(s->clip.pasteSteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b, c.c));
    });
    r.addCommand("steps.delete", [=](const UiCommand& c) {
        return s->run(sc::clearSteps(s->project(), sceneOf(c.a), patternOf(c.a), c.b, (c.c >> kByte) & kByteMask,
                                     c.c & kByteMask));
    });
    r.addCommand("track.copy", [s, hasUnsavedTakeTrack](const UiCommand& c) {
        if (c.a < 0 || c.a >= base::kScenes || c.b < 0 || c.b >= base::kTracks || hasUnsavedTakeTrack(c.a, c.b))
            return false;
        if (s->ctx.plugins != nullptr)
            s->ctx.plugins->snapshotTrackStates(c.a, c.b);
        return s->clip.copyTrack(s->project(), c.a, c.b, c.c != 0);
    });
    r.addCommand("track.copyTo", [s, hasUnsavedTakeTrack, showToast](const UiCommand& c) {
        constexpr int kSlots = base::kScenes * base::kTracks;
        if (c.a < 0 || c.a >= kSlots || c.b < 0 || c.b >= kSlots)
            return false;
        const int srcScene = c.a / base::kTracks, srcTrack = c.a % base::kTracks;
        const int dstScene = c.b / base::kTracks, dstTrack = c.b % base::kTracks;
        if ((srcScene == dstScene && srcTrack == dstTrack) || hasUnsavedTakeTrack(srcScene, srcTrack))
            return false;
        if (s->ctx.plugins != nullptr)
            s->ctx.plugins->snapshotTrackStates(srcScene, srcTrack);
        const bool afsNotice = sc::copyTrackAfsNotice(s->project(), srcScene, srcTrack, dstScene, dstTrack);
        if (! s->run(sc::copyTrackTo(s->project(), srcScene, srcTrack, dstScene, dstTrack, c.c != 0)))
            return false;
        char buf[80] {};
        std::snprintf(buf, sizeof(buf), "Copied R%02d>T%02d -> R%02d>T%02d%s", srcScene + 1, srcTrack + 1,
                      dstScene + 1, dstTrack + 1, afsNotice ? " (AFS bypassed)" : "");
        showToast(buf);
        return true;
    });
    r.addCommand("track.copyToScenes", [s, hasUnsavedTakeTrack, showToast](const UiCommand& c) {
        constexpr int kSlots = base::kScenes * base::kTracks;
        if (c.a < 0 || c.a >= kSlots || c.b <= 0 || c.b > 0xFFFF)
            return false;
        const int srcScene = c.a / base::kTracks, srcTrack = c.a % base::kTracks;
        const auto rawMask = static_cast<std::uint16_t>(c.b);
        const auto targetMask = static_cast<std::uint16_t>(rawMask & ~(std::uint16_t {1} << srcScene));
        if (targetMask == 0 || hasUnsavedTakeTrack(srcScene, srcTrack))
            return false;
        if (s->ctx.plugins != nullptr)
            s->ctx.plugins->snapshotTrackStates(srcScene, srcTrack);
        bool afsNotice = false;
        for (int dstScene = 0; dstScene < base::kScenes; ++dstScene)
            if ((targetMask & (std::uint16_t {1} << dstScene)) != 0 &&
                sc::copyTrackAfsNotice(s->project(), srcScene, srcTrack, dstScene, srcTrack))
            {
                afsNotice = true;
                break;
            }
        if (! s->run(sc::copyTrackToScenes(s->project(), srcScene, srcTrack, targetMask, c.c != 0)))
            return false;
        const int count = std::popcount(targetMask);
        char buf[80] {};
        std::snprintf(buf, sizeof(buf), "Copied R%02d>T%02d to %d scene%s%s", srcScene + 1, srcTrack + 1, count,
                      count == 1 ? "" : "s", afsNotice ? " (AFS bypassed)" : "");
        showToast(buf);
        return true;
    });
    r.addCommand("track.paste", [s, showToast](const UiCommand& c) {
        const bool dstOwnedAfs = sc::trackOwnsAfs(s->project(), c.a, c.b);
        if (! s->run(s->clip.pasteTrack(s->project(), c.a, c.b, c.c != 0)))
            return false;
        if (dstOwnedAfs && ! sc::trackOwnsAfs(s->project(), c.a, c.b))
            showToast("AFS bypassed on destination track");
        return true;
    });
    r.addCommand("track.delete", [s](const UiCommand& c) {
        return s->run(sc::resetTrack(s->project(), c.a, c.b, c.c != 0));
    });
    r.addCommand("track.toggleMute", [s](const UiCommand& c) {
        const int scene = s->current().first;
        const int track = c.a & (base::kTracks - 1);
        const bool on = s->project().scenes[at(scene)].tracks[at(track)].mute;
        const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track});
        return s->run(std::make_unique<edit::SetParam>(params::ParamId::TrackMute, scope, on ? 0.0 : 1.0,
                                                       edit::Coalesce::No));
    });
    r.addCommand("track.toggleSolo", [s](const UiCommand& c) {
        const int scene = s->current().first;
        const int track = c.a & (base::kTracks - 1);
        const bool on = s->project().scenes[at(scene)].tracks[at(track)].solo;
        const auto scope = base::Scope::ofTrack(base::SceneIndex {scene}, base::TrackIndex {track});
        return s->run(std::make_unique<edit::SetParam>(params::ParamId::TrackSolo, scope, on ? 0.0 : 1.0,
                                                       edit::Coalesce::No));
    });
    r.addCommand("scene.focus", [s](const UiCommand& c) {
        // Sole owner of focusedScene (PR-B): always updates focusedScene and pushes FocusedRack even while playing;
        // only queue() + state.scene update when stopped so pendingScene queued launch is never clobbered.
        // Entering a focused rack clears the Global UI-only preview; returning to Global keeps the preview
        // set by the caller (e.g. RACKS header / BACK) so TRACKS keeps showing that rack immediately.
        if (c.a < 0)
        {
            if (s->ctx.host != nullptr)
                s->ctx.host->state().focusedScene = -1;
            if (s->ctx.engine != nullptr)
            {
                const int playingIdx = s->ctx.engine->feed().scene & (base::kScenes - 1);
                s->ctx.engine->bridge().control(engine::bridge::ControlId::FocusedRack, 0.0f, false, playingIdx);
            }
            return true;
        }
        const int target = c.a & (base::kScenes - 1);
        if (s->ctx.host != nullptr)
        {
            s->ctx.host->state().focusedScene = target;
            s->ctx.host->state().previewRack = -1;
        }
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::FocusedRack, 0.0f, false, target);
        if (! s->playing())
        {
            s->queue(target, s->current().second);
            if (s->ctx.host != nullptr)
                s->ctx.host->state().scene = target + 1;
        }
        return true;
    });
    r.addCommand("scene.selectGlobal", [s](const UiCommand& c) {
        // Sole owner of focusedScene (PR-B): Global View keeps focusedScene = -1, pushes FocusedRack even while
        // playing, and only queues / updates state.scene when stopped so a pending queued launch is never clobbered.
        // The UI-only preview follows the target so TRACKS refreshes immediately with zero focus change.
        const int target = c.a & (base::kScenes - 1);
        if (s->ctx.host != nullptr)
        {
            s->ctx.host->state().focusedScene = -1;
            s->ctx.host->state().previewRack = target;
        }
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::FocusedRack, 0.0f, false, target);
        if (! s->playing())
        {
            s->queue(target, s->current().second);
            if (s->ctx.host != nullptr)
                s->ctx.host->state().scene = target + 1;
        }
        return true;
    });
    r.addCommand("pattern.cycleScope", [s](const UiCommand&) {
        const int next = (static_cast<int>(s->project().settings.patternScope) + 1) % 3;
        s->run(std::make_unique<SetScopeOnlyQuiet>(static_cast<model::PatternScope>(next)));
        if (s->ctx.host != nullptr)
            s->ctx.host->state().patternScope = next;
        return true;
    });
    r.addCommand("devices.open", [s](const UiCommand& c) {
        if (s->ctx.host == nullptr)
            return false;
        (void) s->ctx.host->command({"device.openDefault", c.a, c.b, c.c});
        return s->ctx.host->open("device.fx");
    });
}

void registerMixerAndTransport(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView(params::RouteId::Mixer, [s] { return static_cast<const void*>(s->mixerView()); });
    r.addCommand("mixer.busPage", [s](const UiCommand& c) {
        s->busPage = std::clamp(c.a, 0, 2);
        return true;
    });
    r.addCommand("mixer.toggleLayer", [s](const UiCommand& c) {
        if (s->ctx.host != nullptr)
            s->ctx.host->state().mixerLayer = c.a != 0 ? 1 : 0;
        return true;
    });
    const auto updateRack = [s](int rack0, auto&& fn, edit::Coalesce col) {
        const int rack = rack0 & (base::kRacks - 1);
        model::RackBus next = s->project().scenes[at(rack)].bus;
        fn(next);
        return s->run(std::make_unique<edit::SetRackBus>(rack, next, col));
    };
    r.addCommand("rack.toggleMute", [updateRack](const UiCommand& c) {
        return updateRack(c.a, [](model::RackBus& rb) { rb.mute = ! rb.mute; }, edit::Coalesce::No);
    });
    r.addCommand("rack.toggleSolo", [updateRack](const UiCommand& c) {
        return updateRack(c.a, [](model::RackBus& rb) { rb.solo = ! rb.solo; }, edit::Coalesce::No);
    });
    r.addCommand("rack.muteOthers", [s](const UiCommand& c) {
        const auto& p = s->project();
        const int me = c.a & (base::kRacks - 1);
        bool othersMuted = true;
        for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
            if (rIdx != me && ! p.scenes[at(rIdx)].bus.mute)
                othersMuted = false;
        const bool unmuteAll = othersMuted && ! p.scenes[at(me)].bus.mute;
        auto group = std::make_unique<edit::CommandGroup>("RACK MUTE");
        for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
        {
            const bool want = unmuteAll ? false : (rIdx != me);
            model::RackBus next = p.scenes[at(rIdx)].bus;
            if (next.mute != want)
            {
                next.mute = want;
                group->add(std::make_unique<edit::SetRackBus>(rIdx, next, edit::Coalesce::No));
            }
        }
        return ! group->empty() && s->run(std::move(group));
    });
    r.addCommand("rack.setVolume", [updateRack](const UiCommand& c) {
        return updateRack(c.a, [v = c.b](model::RackBus& rb) { rb.volume = std::clamp(v, 0, 127); }, edit::Coalesce::Yes);
    });
    r.addCommand("rack.setPan", [updateRack](const UiCommand& c) {
        return updateRack(c.a, [v = c.b](model::RackBus& rb) { rb.pan = std::clamp(v, -64, 64); }, edit::Coalesce::Yes);
    });
    r.addCommand("rack.setSendA", [updateRack](const UiCommand& c) {
        return updateRack(c.a, [v = c.b](model::RackBus& rb) { rb.sendA = std::clamp(v, 0, 127); }, edit::Coalesce::Yes);
    });
    r.addCommand("rack.setSendB", [updateRack](const UiCommand& c) {
        return updateRack(c.a, [v = c.b](model::RackBus& rb) { rb.sendB = std::clamp(v, 0, 127); }, edit::Coalesce::Yes);
    });
    r.addCommand("afs.moveOwner", [s](const UiCommand& c) {
        auto a = domain::frame::afsOf(s->project(), s->current().first);
        const auto cfg = engine::scene::afsConfigOf(a);
        const int kind = std::clamp(c.a, 0, 2);
        const int rack = std::clamp(c.b, 0, base::kRacks - 1);
        const int track1 = std::clamp(c.c, 0, base::kTracks);
        a.enabled = true;
        a.targetKind = static_cast<model::AfsTargetKind>(kind);
        if (kind == 0)
        {
            a.targetRack = 0;
            a.sendTrack = -1;
            a.routeMode = model::AfsRouteMode::Master;
        }
        else if (kind == 1)
        {
            a.targetRack = rack;
            a.sendTrack = -1;
            a.routeMode = cfg.postFx ? model::AfsRouteMode::Post : model::AfsRouteMode::Pre;
            a.sendMode = cfg.postFx ? 1 : 0;
        }
        else
        {
            a.targetRack = rack;
            a.sendTrack = std::max(0, track1 - 1);
            a.routeMode = cfg.postFx ? model::AfsRouteMode::Post : model::AfsRouteMode::Pre;
            a.sendMode = cfg.postFx ? 1 : 0;
        }
        auto cmd = domain::frame::setAfs(s->project(), s->current().first, a);
        return cmd == nullptr || s->run(std::move(cmd));
    });
    r.addCommand("scene.launchQuantize", [s](const UiCommand& c) {
        const int q = std::clamp(c.a, 0, 4);
        if (s->ctx.host != nullptr)
            s->ctx.host->state().sceneLaunchQuantize = q;
        return s->run(std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize, base::Scope::project(),
                                                       static_cast<double>(q), edit::Coalesce::No));
    });
    r.addValues("afs.", &s->afs);
    r.addValues("rack.", &s->rackValues);
    r.addFrame([s](double) { s->afs.frame(); });

    r.addView(params::RouteId::BpmQuantize, [s] { return static_cast<const void*>(s->bpmView()); });
    r.addCommand("seq.recordQuantize", [s](const UiCommand& c) {
        if (c.a < 0 || c.a >= domain::frame::kRecordQuantizeCount)
            return false;
        s->rememberedQuantize = c.a;
        const auto unit = domain::frame::recordQuantizeUnit(c.a);
        if (s->project().settings.padQuantize != unit)
            s->ctx.bus->execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectPadQuantize,
                                                                 base::Scope::project(), static_cast<double>(unit)));
        return true;
    });
    r.addCommand("transport.metronome", [s](const UiCommand& c) {
        s->bpm.metronome = c.a != 0;
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Metronome, 0.0f, s->bpm.metronome);
        return true;
    });
    r.addCommand("sync.beatOne", [s](const UiCommand&) { // AUDIO IN sync: the beat heard now is beat 1
        if (s->ctx.midi == nullptr || ! s->ctx.midi->audioSync().running())
            return false;
        s->ctx.midi->audioSync().markDownbeat();
        return true;
    });
    r.addCommand("transport.nudge", [s](const UiCommand& c) {
        if (s->ctx.engine == nullptr)
            return false;
        return s->ctx.engine->bridge().control(engine::bridge::ControlId::Nudge,
                                               static_cast<float>(std::clamp(c.a, -1, 1)));
    });
    r.addCommand("transport.nudgeReset", [s](const UiCommand&) {
        if (s->ctx.engine == nullptr)
            return false;
        return s->ctx.engine->bridge().control(engine::bridge::ControlId::MidiNudgeReset, 0.0f);
    });
}
} // namespace

void registerXyFx(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView(params::RouteId::XyFx, [s] { return static_cast<const void*>(s->xyFxView()); });
    // Effect
    r.addCommand("xyfx.effect", [s](const UiCommand& c) {
        const int v = std::clamp(c.a, 0, engine::fxbank::kXyFxCount - 1);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Effect, static_cast<float>(v)));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, static_cast<float>(v), false,
                                          static_cast<int>(engine::fxbank::XyField::Effect));
        return true;
    });
    r.addCommand("xyfx.x", [s](const UiCommand& c) {
        const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::X, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false, static_cast<int>(engine::fxbank::XyField::X));
        return true;
    });
    r.addCommand("xyfx.y", [s](const UiCommand& c) {
        const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Y, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false, static_cast<int>(engine::fxbank::XyField::Y));
        return true;
    });
    r.addCommand("xyfx.touch", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false, static_cast<int>(engine::fxbank::XyField::Touch));
        return true;
    });
    r.addCommand("xyfx.hold", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Hold, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false, static_cast<int>(engine::fxbank::XyField::Hold));
        return true;
    });
    r.addCommand("xyfx.latch", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Latch, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Latch));
        return true;
    });
    r.addCommand("xyfx.mix", [s](const UiCommand& c) {
        const float v = std::clamp(static_cast<float>(c.a) / 100.0f, 0.0f, 1.0f);
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Mix, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v * 100.0f, false, static_cast<int>(engine::fxbank::XyField::Mix));
        return true;
    });
    r.addCommand("xyfx.strip", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Strip, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false, static_cast<int>(engine::fxbank::XyField::Strip));
        return true;
    });
    r.addCommand("xyfx.output", [s](const UiCommand& c) {
        const float v = static_cast<float>(std::clamp(c.a, 0, 15));
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Output, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false, static_cast<int>(engine::fxbank::XyField::Output));
        return true;
    });
    r.addCommand("xyfx.bypass", [s](const UiCommand& c) {
        const float v = c.a != 0 ? 1.0f : 0.0f;
        s->run(std::make_unique<XyFxCommand>(XyFxCommand::Field::Bypass, v));
        if (s->ctx.engine != nullptr)
            s->ctx.engine->bridge().control(engine::bridge::ControlId::Xy, v, false,
                                            static_cast<int>(engine::fxbank::XyField::Bypass));
        return true;
    });
}

void registerFrameArea(UiRouter& router, AppContext& context)
{
    if (context.bus == nullptr)
        return;
    auto state = std::make_shared<FrameState>(context);
    registerArranger(router, state);
    registerSceneManager(router, state);
    registerMixerAndTransport(router, state);
    frame::registerProjectViews(router, context);
    frame::registerRenderViews(router, context);
    registerXyFx(router, state);
}
} // namespace app
