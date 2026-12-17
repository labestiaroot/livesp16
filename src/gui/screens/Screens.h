// The screen catalogue (plan §12.2): every screen registers its descriptor and body factory here, explicitly (v1 used
// static registrars; v2 forbids them). registerAll fills both registries with every screen of the application;
// registerPopups fills the popup registry with every popup a feature registers (ids ScreenHost::open presents).
#pragma once

#include "gui/core/PopupSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"

namespace gui::screens
{
void registerHome(ScreenRegistry&, BodyRegistry&);
void registerTrackMenu(ScreenRegistry&, BodyRegistry&);
void registerPlayback(ScreenRegistry&, BodyRegistry&);
void registerLfo(ScreenRegistry&, BodyRegistry&);
void registerSequence(ScreenRegistry&, BodyRegistry&);
void registerMotion(ScreenRegistry&, BodyRegistry&);
void registerMidiTrack(ScreenRegistry&, BodyRegistry&);
void registerEffects(ScreenRegistry&, BodyRegistry&);
void registerDeviceMatrix(ScreenRegistry&, BodyRegistry&);
void registerTrackSetting(ScreenRegistry&, BodyRegistry&);
void registerBrowse(ScreenRegistry&, BodyRegistry&);
void registerAmpEnvelope(ScreenRegistry&, BodyRegistry&);
void registerSetScale(ScreenRegistry&, BodyRegistry&);
void registerSetSlice(ScreenRegistry&, BodyRegistry&);
void registerSamplingEdit(ScreenRegistry&, BodyRegistry&);
void registerLiveSampling(ScreenRegistry&, BodyRegistry&);
void registerUtility(ScreenRegistry&, BodyRegistry&);      // UTILITY and its list pages (utility/SettingsList.cpp)
void registerControllers(ScreenRegistry&, BodyRegistry&);  // CONTROLLERS, KEYBOARD MAP (controllers/)
void registerTouchStrip(ScreenRegistry&, BodyRegistry&);   // TOUCH STRIP SETTING (USER1 / USER2) (touchstrip/)
void registerTouchCalibration(ScreenRegistry&, BodyRegistry&); // TOUCH PANEL CALIBRATION (touchcal/)
void registerBpmQuantize(ScreenRegistry&, BodyRegistry&); // the BPM/QUANTIZE panel body
void registerBpmQuantizePopup(PopupRegistry&);            // … and its Modal popup `bpmQuantize`
void registerMixer(ScreenRegistry&, BodyRegistry&);
void registerOutput(ScreenRegistry&, BodyRegistry&);
void registerAfs(ScreenRegistry&, BodyRegistry&);
void registerArranger(ScreenRegistry&, BodyRegistry&);
void registerProject(ScreenRegistry&, BodyRegistry&);
void registerRender(ScreenRegistry&, BodyRegistry&);
void registerSceneManager(ScreenRegistry&, BodyRegistry&);
void registerPluginPage(ScreenRegistry&, BodyRegistry&); // PLUGIN (a PLUGIN track's OPEN UI, plugin/)
void registerXyFx(ScreenRegistry&, BodyRegistry&);       // XY FX screen

void registerAll(ScreenRegistry&, BodyRegistry&);
void registerPopups(PopupRegistry&);
} // namespace gui::screens
