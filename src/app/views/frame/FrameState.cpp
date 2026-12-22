// FrameState lifecycle, scene/pattern switching, engine feed following, and view builders.
#include "app/views/frame/FrameAreaInternal.h"

#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/SettingsValues.h"
#include "engine/Engine.h"
#include "engine/fx/XyFx.h"
#include "viewmodel/TransportView.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace app
{
namespace
{
namespace arr = domain::arrangement;
namespace sc = domain::scenes;
using SwitchMsg = engine::bridge::SwitchMsg;
using SwitchOp = engine::bridge::SwitchOp;

class SyncActivePatternsQuiet final : public edit::Command
{
public:
    explicit SyncActivePatternsQuiet(const engine::seq::ScenePatternSwitcher& sw) noexcept
        : Command(edit::CommandKind::Other)
    {
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < base::kTracks; ++t)
                patterns_[frameAt(s)][frameAt(t)] = sw.activePatternFor(s, t);
    }
    std::string_view label() const override { return "SYNC PATTERNS"; }
    void apply(model::Project& p) override
    {
        for (int s = 0; s < base::kScenes; ++s)
            p.scenes[frameAt(s)].trackPatterns = patterns_[frameAt(s)];
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; }
    void collectChanges(edit::ChangeSet&) const override {}
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    std::array<std::array<std::uint8_t, base::kTracks>, base::kScenes> patterns_{};
};
} // namespace

FrameState::FrameState(AppContext& c) : ctx(c), afs(c), rackValues(c) {}

viewmodel::SceneBpmPrompt FrameState::bpmPrompt() const noexcept
{
    return ctx.host != nullptr ? ctx.host->state().sceneBpmPrompt : viewmodel::SceneBpmPrompt{};
}

void FrameState::setBpmPrompt(const viewmodel::SceneBpmPrompt& p) noexcept
{
    if (ctx.host != nullptr)
        ctx.host->state().sceneBpmPrompt = p;
}

void FrameState::clearBpmPrompt() noexcept
{
    setBpmPrompt({});
}

const model::Project& FrameState::project() const
{
    return ctx.bus->project();
}

bool FrameState::run(std::unique_ptr<edit::Command> c)
{
    return ctx.bus->execute(std::move(c));
}

// The current scene / pattern (0-based): focusedScene when focused, else the UI's playing scene, else the model's.
std::pair<int, int> FrameState::current() const
{
    if (const auto* st = ctx.state())
    {
        const int scene =
            st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1)) : ((st->scene - 1) & (base::kScenes - 1));
        return {scene, (st->pattern - 1) & (base::kPatterns - 1)};
    }
    return {project().settings.currentScene & (base::kScenes - 1),
            project().settings.currentPattern & (base::kPatterns - 1)};
}

bool FrameState::playing() const
{
    return ctx.engine != nullptr && ctx.engine->feed().playing;
}

bool FrameState::queueDirect(int scene, int pattern, bool applyBpm)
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

bool FrameState::queue(int scene, int pattern)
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
            const auto& sbpm = project().scenes[frameAt(scene)].bpm;
            const auto bpmView = [&]() noexcept
            {
                if (ctx.engine == nullptr)
                    return viewmodel::projectTransportBpm(project().settings.tempo, 0.0f, 0, 0.0f, false);
                const auto feed = ctx.engine->feed();
                return viewmodel::projectTransportBpm(project().settings.tempo, feed.bpm,
                                                      static_cast<int>(feed.syncSource), feed.syncBpm, feed.syncLost);
            }();
            const double curBpm = bpmView.effectiveBpm;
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
void FrameState::follow()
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
            differs = project().scenes[frameAt(s)].trackPatterns[frameAt(t)] != sw.activePatternFor(s, t);
    if (differs)
        run(std::make_unique<SyncActivePatternsQuiet>(sw));
}

// A project was opened: the engine starts from its saved selection.
void FrameState::opened_(const edit::ChangeSet& changes)
{
    if (changes.touches(edit::Structure::Project))
    {
        if (bpmPrompt().pending)
            clearBpmPrompt();
        selectSaved();
    }
}

void FrameState::selectSaved()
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

const gui::screens::ArrangerView* FrameState::arrangerView()
{
    const auto& p = project();
    const int n = arr::rowCount(p);
    arrangerRows.resize(frameAt(n));
    for (int r = 0; r < n; ++r)
    {
        const auto& s = p.arrangement.sections[frameAt(r)];
        auto& row = arrangerRows[frameAt(r)];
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

const gui::screens::SceneManagerView* FrameState::sceneManagerView()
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
            const auto& scene = p.scenes[frameAt(s)];
            auto& slot = slots[frameAt(s)];
            slot.name = scene.name;
            slot.hasContent = sc::hasContent(p, s);
            for (int pat = 0; pat < base::kPatterns; ++pat)
            {
                const auto& src = scene.patterns[frameAt(pat)];
                auto& dst = slot.patterns[frameAt(pat)];
                dst.length = src.length;
                dst.hasContent = false;
                for (int t = 0; t < base::kTracks; ++t)
                {
                    std::uint64_t bits = 0;
                    const auto& cells = src.cells[frameAt(t)];
                    for (int st = 0; st < base::kStepsPerPattern; ++st)
                        if (cells[frameAt(st)].trig == model::Trig::Full ||
                            cells[frameAt(st)].trig == model::Trig::Half)
                            bits |= std::uint64_t{1} << st;
                    dst.triggers[frameAt(t)] = bits;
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

const gui::screens::MixerView* FrameState::mixerView()
{
    const auto& proj = project();
    const auto chainName = [](auto getter, int count, int& activeOut) -> std::string_view
    {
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
    mixer.sendFx = chainName([&proj](int u) -> const auto& { return proj.sendChainSlot(u); }, proj.sendChainCount(),
                             mixer.sendADevices);
    mixer.sendBFx = chainName([&proj](int u) -> const auto& { return proj.sendBChainSlot(u); }, proj.sendBChainCount(),
                              mixer.sendBDevices);
    mixer.masterFx = chainName([&proj](int u) -> const auto& { return proj.masterChainSlot(u); },
                               proj.masterChainCount(), mixer.masterDevices);
    mixer.busPage = busPage;
    const int activeScene = current().first & (base::kScenes - 1);
    const auto& scRef = proj.scenes[frameAt(activeScene)];
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = frameAt(t);
        mixer.trackSendAPre[ti] = scRef.tracks[ti].send.preFader;
        mixer.trackSendBPre[ti] = scRef.tracks[ti].send.preFaderB;
    }
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto ri = frameAt(r);
        mixer.rackSendAPre[ri] = proj.scenes[ri].bus.sendAPreFader;
        mixer.rackSendBPre[ri] = proj.scenes[ri].bus.sendBPreFader;
    }
    return &mixer;
}

const gui::screens::BpmQuantizeView* FrameState::bpmView()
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

const viewmodel::XyFxView* FrameState::xyFxView()
{
    xyFx.targetRack = static_cast<int>(project().xyFx.targetRack);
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
        xyFx.outputName = viewmodel::xyOutputName(xyFx.output);
        xyFx.xParam = x.xParam();
        xyFx.yParam = x.yParam();
        xyFx.knobCount = engine::fxbank::kXyKnobs;
        xyFx.axisOff = engine::fxbank::kXyAxisOff;
        xyFx.release = x.releaseMs();
        xyFx.releaseMax = engine::fxbank::kXyReleaseMaxMs;
        xyFx.optionIndex = std::clamp(project().xyFx.optionIndex, 0, engine::fxbank::XyFx::kOptions - 1);
        xyFx.option = x.option(eff, xyFx.optionIndex);
        xyFx.optionCount = std::clamp(x.optionCount(eff), 0, engine::fxbank::XyFx::kOptions);
        for (int i = 0; i < engine::fxbank::XyFx::kOptions; ++i)
            xyFx.optionValues[static_cast<std::size_t>(i)] = x.option(eff, i);
        xyFx.reverse = x.reversed();
        xyFx.limiter = x.limiter();
        xyFx.tracks = x.tracks();
        xyFx.looper = engine::fxbank::kXyFxEffects[eff].looper;
        xyFx.looperSpeed = x.looperRate();
        xyFx.active = x.running() || x.engaged();
        xyFx.running = x.running();
    }
    return &xyFx;
}
} // namespace app
