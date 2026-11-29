// What a PLUGIN track's plug-in state is in the project (model Track::plugin.state: the content id of the state blob
// in the bundle's plugins/ store, "" = the plug-in's defaults). The host writes it back after an autosave of the
// plug-in's state; that is not an edit of the user's, so it is no undo step — but the scene's chunk is dirty and the
// document unsaved, so the next save carries the new id.
#pragma once

#include <string>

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
} // namespace domain::plugins
