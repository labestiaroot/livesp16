// The feature popups that live outside a screen folder (v1 registered them next to the screens that open them:
// trackmenu, miditrack, effects, touchstrip). Each register function adds its PopupSpecs (with their factories) to the
// registry; gui/screens/Screens.cpp registerPopups calls them all.
#pragma once

#include "gui/core/PopupSpec.h"

namespace gui::popups
{
void registerTrackPopups(PopupRegistry&); // track.type, track.midiChannel, midi.bankSelect / progChange, as1.*
void registerFxSelect(PopupRegistry&);    // fx.select, fx.pluginSelect
void registerPitchRange(PopupRegistry&);  // utility.touchStrip.pitchRange
void registerSourcePopup(PopupRegistry&); // track.source (THRU SOURCE), sampling.source (SAMPLING SOURCE)
// scale.type, midi.scale.type, lfo.shape / setting / destination, env.setting, slice.grid, motion.addParameter,
// browse.filterType / setting, sampling.discard / editList / saveSelection
void registerTrackScreenPopups(PopupRegistry&);
void registerUtilityPopups(PopupRegistry&); // utility.channelMapReset.*, utility.library.*, utility.touchStrip.*
void registerCopyTargetPopups(PopupRegistry&); // track.copyToTrack, track.copyToScene, scene.copyToScene, confirm.delete*
void registerSceneBpmPromptPopup(PopupRegistry&); // scene.bpmPrompt (scene.bpmPolicy == ASK confirmation)
} // namespace gui::popups
