// The one model → engine forwarder (plan §3, §4.3, §5.1): the CommandBus apply hook. Every edit reaches the engine
// through here, as typed parameter messages for parameter changes and as rebuilt plain images for structural ones:
//
//   ParamChange (id, scope)          → EngineBridge::setParam(id, scope, value now in the model)
//   Structure::Project               → installProject: 16 SceneImages, every playable pattern and motion set, the
//                                      arrangement, every project / scene / track parameter, the samples (hook)
//   Scene / Track / Effect / LfoTarget → that scene's SceneImage (+ FX instance prefetch, D7)
//   Pattern / Cells / Locks          → that pattern's PatternData (+ the SceneImage for a Pattern change: length, masks)
//   Motion                           → the scene's motion sets
//   Arrangement                      → the ArrangementPlan
//   Sample                           → the sample hook for every track of the scope (the app's library loads it)
//   Name, Ribbon, MidiSettings, MidiLearn → nothing in the engine (the GUI, the surface and the MIDI layer read them)
//
// Message thread only. A full bridge queue drops nothing silently: failures are counted (stats()) and the next
// installProject (or the same edit again) repairs the engine state.
#pragma once

#include "domain/ModelSlots.h"
#include "edit/ChangeSet.h"

#include <cstdint>
#include <functional>

namespace model
{
struct Project;
}

namespace engine
{
namespace bridge
{
class EngineBridge;
}
namespace fxbank
{
class FxSlotBank;
}
} // namespace engine

namespace domain
{
class EngineSync
{
public:
    // The sample of (scene 0–15, track 0–15) must be (re)loaded: the app's library resolves the track's sample id
    // through the project's pool and installs the decoded buffer with EngineBridge::installSample when it is ready.
    using SampleHook = std::function<void(const model::Project&, int scene, int track)>;

    EngineSync(engine::bridge::EngineBridge& bridge, const engine::fxbank::FxSlotBank& fx) noexcept;

    void setSampleHook(SampleHook hook) { sampleHook_ = std::move(hook); }
    void setQuirkMask(std::uint32_t mask) noexcept { quirkMask_ = mask; }

    // The CommandBus apply hook.
    void apply(const edit::ChangeSet& changes, const model::Project& project);
    // Everything of the project (open, new, import, a resync after a dropped message).
    void installProject(const model::Project& project);
    // Incremental project install (used by offline render to drain the bridge between scenes and prevent SPSC overflow).
    void installProject(const model::Project& project, const std::function<void()>& onBatch);

    void installScene(const model::Project& project, int scene);
    void installPattern(const model::Project& project, int scene, int pattern);
    void installMotion(const model::Project& project, int scene);
    void installArrangement(const model::Project& project);
    void sendParam(const model::Project& project, const edit::ParamChange& change);
    // Incremental 0..173 DeviceChain & SidechainSource synchronization via EngineBridge FxMsg.
    bool syncFxSlot(const model::Project& project, int scene, const ChainAddress& addr);
    bool syncFxSidechain(const model::Project& project, int scene, const ChainAddress& addr);
    // Syncs project-global Send A (160..163), Send B (164..167), and Master (168..173) regardless of currentScene().
    bool syncGlobalFx(const model::Project& project);

    struct Stats
    {
        std::uint64_t params = 0, scenes = 0, patterns = 0, motions = 0, arrangements = 0, samples = 0;
        std::uint64_t failed = 0; // a bridge queue was full: the state is repaired by the next installProject
    };
    const Stats& stats() const noexcept { return stats_; }

private:
    void sendAllParams(const model::Project& project);

    engine::bridge::EngineBridge& bridge_;
    const engine::fxbank::FxSlotBank& fx_;
    SampleHook sampleHook_;
    std::uint32_t quirkMask_ = 0;
    Stats stats_ {};
};
} // namespace domain
