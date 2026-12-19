#include "gui/screens/Screens.h"

#include "gui/popups/Popups.h"
#include "gui/screens/plugin/PluginPresets.h"

namespace gui::screens
{
void registerAll(ScreenRegistry& screens, BodyRegistry& bodies)
{
    registerHome(screens, bodies);
    registerTrackMenu(screens, bodies);
    registerPlayback(screens, bodies);
    registerLfo(screens, bodies);
    registerSequence(screens, bodies);
    registerMotion(screens, bodies);
    registerMidiTrack(screens, bodies);
    registerEffects(screens, bodies);
    registerDeviceMatrix(screens, bodies);
    registerTrackSetting(screens, bodies);
    registerBrowse(screens, bodies);
    registerAmpEnvelope(screens, bodies);
    registerSetScale(screens, bodies);
    registerSetSlice(screens, bodies);
    registerSamplingEdit(screens, bodies);
    registerLiveSampling(screens, bodies);
    registerUtility(screens, bodies);
    registerControllers(screens, bodies);
    registerTouchStrip(screens, bodies);
    registerTouchCalibration(screens, bodies);
    registerBpmQuantize(screens, bodies);
    registerMixer(screens, bodies);
    registerOutput(screens, bodies);
    registerAfs(screens, bodies);
    registerArranger(screens, bodies);
    registerProject(screens, bodies);
    registerRender(screens, bodies);
    registerSceneManager(screens, bodies);
    registerPluginPage(screens, bodies);
    registerXyFx(screens, bodies);
}

void registerPopups(PopupRegistry& popups)
{
    registerBpmQuantizePopup(popups);
    popups::registerTrackPopups(popups);
    popups::registerFxSelect(popups);
    popups::registerPitchRange(popups);
    popups::registerSourcePopup(popups);
    popups::registerTrackScreenPopups(popups);
    popups::registerUtilityPopups(popups);
    popups::registerCopyTargetPopups(popups);
    popups::registerSceneBpmPromptPopup(popups);
    registerPluginPresets(popups);
}
} // namespace gui::screens
