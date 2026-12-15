#include "domain/PluginState.h"

#include "base/Limits.h"
#include "domain/ModelSlots.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "edit/SetValue.h"
#include "model/Project.h"

#include <memory>

namespace domain::plugins
{
namespace
{
class RecordState final : public edit::Command
{
public:
    RecordState(int scene, int track, std::string id)
        : Command(edit::CommandKind::Other), scene_(scene), track_(track), id_(std::move(id))
    {
    }
    std::string_view label() const override { return "PLUG-IN STATE"; }
    void apply(model::Project& p) override
    {
        p.scenes[static_cast<std::size_t>(scene_)].tracks[static_cast<std::size_t>(track_)].plugin.state = id_;
    }
    std::unique_ptr<edit::Command> inverse(const model::Project&) const override { return nullptr; } // no undo step
    void collectChanges(edit::ChangeSet& c) const override
    {
        c.add(edit::StructuralChange{
            edit::Structure::Track, base::Scope::ofTrack(base::SceneIndex{scene_}, base::TrackIndex{track_}), {}});
    }
    std::size_t sizeBytes() const override { return sizeof(*this) + id_.capacity(); }

private:
    int scene_, track_;
    std::string id_;
};
} // namespace

bool recordPluginState(edit::CommandBus& bus, int scene, int track, const std::string& stateId)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    if (bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin.state ==
        stateId)
        return false;
    bus.execute(std::make_unique<RecordState>(scene, track, stateId));
    bus.markModified({}); // dirty without an undo step (the chunk itself came with the change)
    return true;
}

bool setTrackPlugin(edit::CommandBus& bus, int scene, int track, const std::string& id, const std::string& name)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return false;
    const auto& now =
        bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    if (now.id == id)
        return false;
    model::PluginInstrument next;
    next.id = id;
    next.name = id.empty() ? std::string{} : name;
    const edit::ExchangeSlot<model::PluginInstrument> slot{
        [](model::Project& p, const edit::StructuralChange& w) noexcept -> model::PluginInstrument&
        { return slots::trackOf(p, w).plugin; }, slots::trackChange(edit::Structure::Track, scene, track)};
    bus.execute(edit::makeSetValue("SELECT PLUGIN", slot, std::move(next), edit::Coalesce::No));
    return true;
}

PresetResult setTrackPresetResult(edit::CommandBus& bus, int scene, int track, const std::string& stateId,
                                  const std::string& presetRef, std::string_view label, const model::PresetMark* mark)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return PresetResult::EmptyPlugin;
    const auto& now =
        bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    if (now.id.empty())
        return PresetResult::EmptyPlugin;
    if (now.state == stateId && now.preset == presetRef && (mark == nullptr || now.mark == *mark))
        return PresetResult::NoChange;
    model::PluginInstrument next = now;
    next.state = stateId;
    next.preset = presetRef;
    if (mark != nullptr)
        next.mark = *mark;
    const edit::ExchangeSlot<model::PluginInstrument> slot{
        [](model::Project& p, const edit::StructuralChange& w) noexcept -> model::PluginInstrument&
        { return slots::trackOf(p, w).plugin; }, slots::trackChange(edit::Structure::Track, scene, track)};
    bus.execute(edit::makeSetValue(label, slot, std::move(next), edit::Coalesce::No));
    return PresetResult::Applied;
}

bool setTrackPreset(edit::CommandBus& bus, int scene, int track, const std::string& stateId,
                    const std::string& presetRef, std::string_view label, const model::PresetMark* mark)
{
    return setTrackPresetResult(bus, scene, track, stateId, presetRef, label, mark) == PresetResult::Applied;
}

PresetResult setTrackPresetMarkResult(edit::CommandBus& bus, int scene, int track, const model::PresetMark& mark,
                                      std::string_view label)
{
    if (scene < 0 || scene >= base::kScenes || track < 0 || track >= base::kTracks)
        return PresetResult::EmptyPlugin;
    const auto& now =
        bus.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].plugin;
    return setTrackPresetResult(bus, scene, track, now.state, now.preset, label, &mark);
}

bool setTrackPresetMark(edit::CommandBus& bus, int scene, int track, const model::PresetMark& mark,
                        std::string_view label)
{
    return setTrackPresetMarkResult(bus, scene, track, mark, label) == PresetResult::Applied;
}
} // namespace domain::plugins
