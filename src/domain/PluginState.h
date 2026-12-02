// What a PLUGIN track's plug-in state is in the project (model Track::plugin.state: the content id of the state blob
// in the bundle's plugins/ store, "" = the plug-in's defaults). The host writes it back after an autosave of the
// plug-in's state; that is not an edit of the user's, so it is no undo step — but the scene's chunk is dirty and the
// document unsaved, so the next save carries the new id. SELECT PLUGIN and a preset load are the user's: undo steps.
#pragma once

#include "model/Track.h"

#include <string>
#include <string_view>

namespace edit
{
class CommandBus;
}

namespace domain::plugins
{
// False when (scene, track) is out of range or already holds `stateId`.
bool recordPluginState(edit::CommandBus& bus, int scene, int track, const std::string& stateId);
// SELECT PLUGIN: the track's plug-in in that scene (id "" = none), starting from the plug-in's defaults; one undo step.
// False when (scene, track) is out of range or already holds `id`.
bool setTrackPlugin(edit::CommandBus& bus, int scene, int track, const std::string& id, const std::string& name);
// PRESETS (app/PluginPresets): the track's plug-in got a preset, a user preset or INIT — the state it has now and
// the bundled preset it came from (Track::plugin.preset; "" = none), one undo step. Undo brings back the state the
// project named before: the host records the live state with recordPluginState just before. False when (scene,
// track) is out of range, holds no plug-in, or already names both. `label`: a literal.
// `mark`: the preset the screens name (model::PresetMark; null = kept).
bool setTrackPreset(edit::CommandBus& bus, int scene, int track, const std::string& stateId,
                    const std::string& presetRef, std::string_view label = "LOAD PRESET",
                    const model::PresetMark* mark = nullptr);
// The preset the track's plug-in names now (after SAVE PRESET or a rename), one undo step. False when unchanged or
// there is no plug-in.
bool setTrackPresetMark(edit::CommandBus& bus, int scene, int track, const model::PresetMark& mark,
                        std::string_view label = "SAVE PRESET");
} // namespace domain::plugins
