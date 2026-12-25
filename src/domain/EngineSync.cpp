#include "domain/EngineSync.h"

#include "domain/FxEdits.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/EngineMsg.h"
#include "engine/fx/FxModel.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/XyFx.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <array>
#include <memory>

namespace domain
{
namespace
{
using edit::Structure;
using engine::bridge::InstallKind;

void destroyMotionSet(const void* p) noexcept
{
    engine::mod::destroyMotion(static_cast<const engine::mod::MotionSet*>(p));
}

constexpr ::fx::SlotKind slotKindOf(ChainTarget target) noexcept
{
    switch (target)
    {
    case ChainTarget::Track:
    case ChainTarget::Rack:
        return ::fx::SlotKind::Insert;
    case ChainTarget::Send:
        return ::fx::SlotKind::Send;
    case ChainTarget::Master:
        return ::fx::SlotKind::Master;
    }
    return ::fx::SlotKind::Insert;
}

int resolvedSyncScene(int scene, const ChainAddress& addr) noexcept
{
    if (addr.target == ChainTarget::Rack)
        return static_cast<int>(addr.busIndex) & (base::kRacks - 1);
    if (addr.target == ChainTarget::Send || addr.target == ChainTarget::Master)
        return (scene >= 0 && scene < base::kScenes) ? scene : 0;
    return scene;
}

} // namespace

EngineSync::EngineSync(engine::bridge::EngineBridge& bridge, const engine::fxbank::FxSlotBank& fx) noexcept
    : bridge_(bridge), fx_(fx)
{
}

void EngineSync::sendParam(const model::Project& project, const edit::ParamChange& c)
{
    const auto& spec = params::spec(c.id);
    if (spec.has(params::kLockOnly))
        return; // a value that exists only as a step lock: the pattern carries it
    const auto v = params::get(project, c.id, c.scope);
    if (! v)
        return; // a scope that does not fit the parameter
    if (bridge_.setParam(c.id, c.scope, static_cast<float>(*v)))
        ++stats_.params;
    else
        ++stats_.failed;
}

bool EngineSync::syncFxSlot(const model::Project& project, int scene, const ChainAddress& addr)
{
    const int globalSlot = toGlobalFxSlot(addr);
    const int targetScene = resolvedSyncScene(scene, addr);
    if (targetScene < 0 || targetScene >= base::kScenes || globalSlot < 0)
        return false;
    const auto& modelSlot = chainSlotOf(project, targetScene, addr);
    const auto kind = slotKindOf(addr.target);
    const auto settings = engine::fxbank::settingsOf(modelSlot, kind, fx_.types(kind));
    bool ok = true;
    ok = bridge_.post(engine::bridge::FxMsg{engine::bridge::FxOp::Type, static_cast<std::uint8_t>(targetScene),
                                            static_cast<std::uint8_t>(globalSlot), settings.type, 0, 0.0f}) &&
         ok;
    ok = bridge_.post(engine::bridge::FxMsg{engine::bridge::FxOp::Bypass, static_cast<std::uint8_t>(targetScene),
                                            static_cast<std::uint8_t>(globalSlot), settings.type, 0,
                                            settings.bypass != 0 ? 1.0f : 0.0f}) &&
         ok;
    if (settings.type >= 0)
    {
        for (int k = 0; k < base::kKnobs; ++k)
            ok = bridge_.post(engine::bridge::FxMsg{engine::bridge::FxOp::Knob, static_cast<std::uint8_t>(targetScene),
                                                    static_cast<std::uint8_t>(globalSlot), settings.type,
                                                    static_cast<std::uint8_t>(k), settings.params[k]}) &&
                 ok;
        for (int i = 0; i < engine::fxbank::kSlotOptions; ++i)
            if (((settings.optionMask >> i) & 1u) != 0)
                ok = bridge_.post(engine::bridge::FxMsg{
                         engine::bridge::FxOp::Option, static_cast<std::uint8_t>(targetScene),
                         static_cast<std::uint8_t>(globalSlot), settings.type, static_cast<std::uint8_t>(i),
                         static_cast<float>(settings.options[i])}) &&
                     ok;
        bridge_.prefetchFxForRack(targetScene, globalSlot, settings.type);
    }
    ok = bridge_.setFxSidechain(targetScene, globalSlot, settings.sidechain) && ok;
    if (! ok)
        ++stats_.failed;
    return ok;
}

bool EngineSync::syncFxSidechain(const model::Project& project, int scene, const ChainAddress& addr)
{
    const int globalSlot = toGlobalFxSlot(addr);
    const int targetScene = resolvedSyncScene(scene, addr);
    if (targetScene < 0 || targetScene >= base::kScenes || globalSlot < 0)
        return false;
    const auto& modelSlot = chainSlotOf(project, targetScene, addr);
    if (bridge_.setFxSidechain(targetScene, globalSlot, modelSlot.sidechain))
        return true;
    ++stats_.failed;
    return false;
}

bool EngineSync::syncGlobalFx(const model::Project& project)
{
    const int scene = (project.settings.currentScene >= 0 && project.settings.currentScene < base::kScenes)
                          ? project.settings.currentScene
                          : 0;
    bool ok = true;
    for (int bus = 0; bus < base::kSendBuses; ++bus)
        for (int u = 0; u < base::kSendChainMax; ++u)
            ok = syncFxSlot(project, scene,
                            {ChainTarget::Send, static_cast<std::uint8_t>(bus), static_cast<std::uint8_t>(u)}) &&
                 ok;
    for (int u = 0; u < base::kMasterChainMax; ++u)
        ok = syncFxSlot(project, scene, {ChainTarget::Master, 0, static_cast<std::uint8_t>(u)}) && ok;
    const auto& s = project.xyFx;
    ok = bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(s.effect), false,
                         static_cast<int>(engine::fxbank::XyField::Effect)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.x, false, static_cast<int>(engine::fxbank::XyField::X), 1) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.y, false, static_cast<int>(engine::fxbank::XyField::Y), 1) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.mix * 100.0f, false,
                         static_cast<int>(engine::fxbank::XyField::Mix)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.hold ? 1.0f : 0.0f, false,
                         static_cast<int>(engine::fxbank::XyField::Hold)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.latch ? 1.0f : 0.0f, false,
                         static_cast<int>(engine::fxbank::XyField::Latch)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(s.output), false,
                         static_cast<int>(engine::fxbank::XyField::Output)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.stripEnabled ? 1.0f : 0.0f, false,
                         static_cast<int>(engine::fxbank::XyField::Strip)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.bypassed ? 1.0f : 0.0f, false,
                         static_cast<int>(engine::fxbank::XyField::Bypass)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(s.xParam), false,
                         static_cast<int>(engine::fxbank::XyField::XParam)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(s.yParam), false,
                         static_cast<int>(engine::fxbank::XyField::YParam)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.release, false,
                         static_cast<int>(engine::fxbank::XyField::Release)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.reverse ? 1.0f : 0.0f, false,
                         static_cast<int>(engine::fxbank::XyField::Reverse)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, s.limiter ? 1.0f : 0.0f, false,
                         static_cast<int>(engine::fxbank::XyField::Limiter)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(s.tracks), false,
                         static_cast<int>(engine::fxbank::XyField::Tracks)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(s.option), false,
                         static_cast<int>(engine::fxbank::XyField::Option),
                         std::clamp(s.effect, 0, engine::fxbank::kXyFxCount - 1) * engine::fxbank::XyFx::kOptions +
                             std::clamp(s.optionIndex, 0, engine::fxbank::XyFx::kOptions - 1)) &&
         ok;
    ok = bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(s.targetRack), false,
                         static_cast<int>(engine::fxbank::XyField::TargetRack)) &&
         ok;
    return ok;
}

void EngineSync::sendAllParams(const model::Project& project)
{
    for (const auto& spec : params::catalogue())
    {
        if (spec.has(params::kLockOnly))
            continue;
        switch (spec.scope)
        {
        case params::ParamScope::Project:
            sendParam(project, {spec.id, base::Scope::project()});
            break;
        case params::ParamScope::Scene:
            for (int s = 0; s < base::kScenes; ++s)
                sendParam(project, {spec.id, base::Scope::ofScene(base::SceneIndex{s})});
            break;
        case params::ParamScope::Track:
            break; // the SceneImages carry the tracks' values
        }
    }
}

void EngineSync::installScene(const model::Project& project, int scene)
{
    auto image = engine::scene::buildSceneImage(project, scene, fx_, quirkMask_);
    if (! image)
        return;
    bridge_.prefetchFxScene(image->fx); // D7: the instances the scene's slots need, ahead of the image
    if (bridge_.install(InstallKind::Scene, scene, 0, std::move(image)))
        ++stats_.scenes;
    else
        ++stats_.failed;
}

void EngineSync::installPattern(const model::Project& project, int scene, int pattern)
{
    const auto& p = project.scenes[static_cast<std::size_t>(scene)].patterns[static_cast<std::size_t>(pattern)];
    const auto* data = engine::seq::buildPattern(p);
    if (bridge_.installRaw(InstallKind::Pattern, scene, pattern, data, &engine::seq::destroyPattern))
        ++stats_.patterns;
    else
        ++stats_.failed; // installRaw freed it
}

void EngineSync::installMotion(const model::Project& project, int scene)
{
    const auto& sc = project.scenes[static_cast<std::size_t>(scene)];
    for (int p = 0; p < base::kPatterns; ++p)
    {
        const auto* set = engine::mod::buildMotion(sc, p);
        if (bridge_.installRaw(InstallKind::Motion, scene, p, set, &destroyMotionSet))
            ++stats_.motions;
        else
            ++stats_.failed;
    }
}

void EngineSync::installArrangement(const model::Project& project)
{
    auto plan = std::make_unique<engine::seq::ArrangementPlan>();
    engine::seq::buildArrangementPlan(project, *plan);
    if (bridge_.install(InstallKind::Arrangement, 0, 0, std::move(plan)))
        ++stats_.arrangements;
    else
        ++stats_.failed;
}

void EngineSync::installProject(const model::Project& project)
{
    installProject(project, {});
}

void EngineSync::installProject(const model::Project& project, const std::function<void()>& onBatch)
{
    sendAllParams(project);
    if (onBatch)
        onBatch();
    for (int s = 0; s < base::kScenes; ++s)
    {
        installScene(project, s);
        for (int p = 0; p < base::kPatterns; ++p)
            installPattern(project, s, p);
        installMotion(project, s);
        if (onBatch)
            onBatch();
    }
    installArrangement(project);
    if (sampleHook_)
        for (int s = 0; s < base::kScenes; ++s)
        {
            for (int t = 0; t < base::kTracks; ++t)
            {
                sampleHook_(project, s, t);
                ++stats_.samples;
            }
            if (onBatch)
                onBatch();
        }
    if (onBatch)
        onBatch();
    // Replay XY FX persistent state.
    const auto& xs = project.xyFx;
    bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(xs.effect), false,
                    static_cast<int>(engine::fxbank::XyField::Effect));
    bridge_.control(engine::bridge::ControlId::Xy, xs.x, false, static_cast<int>(engine::fxbank::XyField::X), 1);
    bridge_.control(engine::bridge::ControlId::Xy, xs.y, false, static_cast<int>(engine::fxbank::XyField::Y), 1);
    bridge_.control(engine::bridge::ControlId::Xy, xs.mix * 100.0f, false,
                    static_cast<int>(engine::fxbank::XyField::Mix));
    bridge_.control(engine::bridge::ControlId::Xy, xs.hold ? 1.0f : 0.0f, false,
                    static_cast<int>(engine::fxbank::XyField::Hold));
    bridge_.control(engine::bridge::ControlId::Xy, xs.latch ? 1.0f : 0.0f, false,
                    static_cast<int>(engine::fxbank::XyField::Latch));
    bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(xs.output), false,
                    static_cast<int>(engine::fxbank::XyField::Output));
    bridge_.control(engine::bridge::ControlId::Xy, xs.stripEnabled ? 1.0f : 0.0f, false,
                    static_cast<int>(engine::fxbank::XyField::Strip));
    bridge_.control(engine::bridge::ControlId::Xy, xs.bypassed ? 1.0f : 0.0f, false,
                    static_cast<int>(engine::fxbank::XyField::Bypass));
    bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(xs.xParam), false,
                    static_cast<int>(engine::fxbank::XyField::XParam));
    bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(xs.yParam), false,
                    static_cast<int>(engine::fxbank::XyField::YParam));
    bridge_.control(engine::bridge::ControlId::Xy, xs.release, false,
                    static_cast<int>(engine::fxbank::XyField::Release));
    bridge_.control(engine::bridge::ControlId::Xy, xs.reverse ? 1.0f : 0.0f, false,
                    static_cast<int>(engine::fxbank::XyField::Reverse));
    bridge_.control(engine::bridge::ControlId::Xy, xs.limiter ? 1.0f : 0.0f, false,
                    static_cast<int>(engine::fxbank::XyField::Limiter));
    bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(xs.tracks), false,
                    static_cast<int>(engine::fxbank::XyField::Tracks));
    bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(xs.option), false,
                    static_cast<int>(engine::fxbank::XyField::Option),
                    std::clamp(xs.effect, 0, engine::fxbank::kXyFxCount - 1) * engine::fxbank::XyFx::kOptions +
                        std::clamp(xs.optionIndex, 0, engine::fxbank::XyFx::kOptions - 1));
    bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(xs.targetRack), false,
                    static_cast<int>(engine::fxbank::XyField::TargetRack));
    bridge_.control(engine::bridge::ControlId::ResetDspGovernor, 0.0f);
}

void EngineSync::apply(const edit::ChangeSet& changes, const model::Project& project)
{
    for (const auto& c : changes.structural())
        if (c.kind == Structure::Project)
        {
            installProject(project); // covers everything else in the set
            return;
        }
    for (const auto& c : changes.params())
        sendParam(project, c);
    // Structural changes: each scene image / pattern once per set, however many changes name it.
    std::uint16_t scenes = 0, motions = 0, samplesAll = 0, rackBuses = 0;
    std::array<std::uint64_t, base::kScenes> patterns{};
    std::array<std::uint16_t, base::kScenes> sampleTracks{};
    static_assert(base::kPatterns <= 8 * sizeof(std::uint64_t) && base::kTracks <= 8 * sizeof(std::uint16_t) &&
                  base::kScenes <= 8 * sizeof(std::uint16_t));
    bool arrangement = false;
    bool syncXyTarget = false;
    bool syncGlobal = false;
    for (const auto& c : changes.structural())
    {
        const int s = c.scope.scene.valid() ? c.scope.scene.value() : -1;
        const auto sceneBit = static_cast<std::uint16_t>(s >= 0 ? 1u << s : 0u);
        switch (c.kind)
        {
        case Structure::Project:
            break;
        case Structure::Scene:
            if (s >= 0)
            {
                scenes |= sceneBit;
                patterns[static_cast<std::size_t>(s)] = ~0ull;
                motions |= sceneBit;
                samplesAll |= sceneBit;
            }
            break;
        case Structure::RackBus:
            if (s >= 0)
                rackBuses |= sceneBit;
            break;
        case Structure::Track:
            scenes |= sceneBit;
            if (s >= 0 && c.scope.track.valid())
                sampleTracks[static_cast<std::size_t>(s)] |= static_cast<std::uint16_t>(1u << c.scope.track.value());
            break;
        case Structure::Effect:
            if (s < 0)
            {
                if (! c.pattern.valid())
                    scenes = static_cast<std::uint16_t>((1u << base::kScenes) - 1u);
                syncXyTarget = true;
                syncGlobal = true;
            }
            else
                scenes |= sceneBit;
            break;
        case Structure::Afs:
            if (s < 0)
                scenes = static_cast<std::uint16_t>((1u << base::kScenes) - 1u);
            else
                scenes |= sceneBit;
            break;
        case Structure::LfoTarget:
            scenes |= sceneBit;
            break;
        case Structure::TrackPattern:
            if (s >= 0)
                scenes |= sceneBit;
            break;
        case Structure::Pattern:
            scenes |= sceneBit; // length and masks live in the image
            if (s >= 0)
                motions |= sceneBit; // trackLoops rebuild MotionPlayer grids
            [[fallthrough]];
        case Structure::Cells:
        case Structure::Locks:
            if (s >= 0 && c.pattern.valid())
                patterns[static_cast<std::size_t>(s)] |= 1ull << c.pattern.value();
            break;
        case Structure::Motion:
            motions |= sceneBit;
            break;
        case Structure::Arrangement:
            arrangement = true;
            break;
        case Structure::Sample:
            if (s < 0)
                samplesAll =
                    static_cast<std::uint16_t>((1u << base::kScenes) - 1); // the pool: every track that uses a sample
            else if (c.scope.track.valid())
                sampleTracks[static_cast<std::size_t>(s)] |= static_cast<std::uint16_t>(1u << c.scope.track.value());
            else
                samplesAll |= sceneBit;
            break;
        case Structure::Name:
        case Structure::Ribbon:
        case Structure::MidiSettings:
        case Structure::MidiLearn:
            break;
        }
    }
    for (int s = 0; s < base::kScenes; ++s)
    {
        const auto sceneBit = static_cast<std::uint16_t>(1u << s);
        if ((rackBuses & sceneBit) != 0 && (scenes & sceneBit) == 0)
        {
            const auto& src = project.scenes[static_cast<std::size_t>(s)].bus;
            engine::mix::RackBusParams p;
            p.volume = static_cast<std::uint8_t>(std::clamp(src.volume, 0, 127));
            p.send = static_cast<std::uint8_t>(std::clamp(src.sendA, 0, 127));
            p.sendB = static_cast<std::uint8_t>(std::clamp(src.sendB, 0, 127));
            p.pan = static_cast<std::int8_t>(std::clamp(src.pan, -64, 64));
            p.mute = src.mute;
            p.solo = src.solo;
            p.outAssign = static_cast<std::uint8_t>(src.output);
            p.sendAPreFader = src.sendAPreFader;
            p.sendBPreFader = src.sendBPreFader;
            if (bridge_.setRackBus(s, s, p))
                ++stats_.params;
            else
                ++stats_.failed;
        }
        if (scenes & sceneBit)
            installScene(project, s);
        for (int p = 0; p < base::kPatterns; ++p)
            if (patterns[static_cast<std::size_t>(s)] & (1ull << p))
                installPattern(project, s, p);
        if (motions & (1u << s))
            installMotion(project, s);
        if (! sampleHook_)
            continue;
        for (int t = 0; t < base::kTracks; ++t)
            if ((samplesAll & (1u << s)) || (sampleTracks[static_cast<std::size_t>(s)] & (1u << t)))
            {
                sampleHook_(project, s, t);
                ++stats_.samples;
            }
    }
    if (syncXyTarget)
        bridge_.control(engine::bridge::ControlId::Xy, static_cast<float>(project.xyFx.targetRack), false,
                        static_cast<int>(engine::fxbank::XyField::TargetRack));
    if (syncGlobal)
        syncGlobalFx(project);
    if (arrangement)
        installArrangement(project);
}
} // namespace domain
