// The application's screen areas (app/UiRouter.h): each registers the views and commands of a group of screens.
// One file per area (app/views/<Area>.cpp); Register.cpp calls them all.
//
//   Frame   MIXER, OUTPUT, AFS, ARRANGER, SCENE MANAGER, PROJECT (+ OPEN / DELETE), RENDER AUDIO, BPM/QUANTIZE
//   Track   TRACK MENU, PLAYBACK, SET SLICE, SET SCALE, AMP ENVELOPE, LFO, SEQUENCE, MOTION, MIDI NOTE/CC, FX1/FX2,
//           TRACK SETTING, BROWSE, SAMPLING / LIVE SAMPLING, the track popups (SELECT CH, BANK/PROG, SELECT FX)
//   System  UTILITY and its pages, CONTROLLERS, KEYBOARD MAP, TOUCH STRIP SETTING, PITCH RANGE
#pragma once

namespace app
{
class UiRouter;
struct AppContext;

void registerFrameArea(UiRouter&, AppContext&);
void registerTrackArea(UiRouter&, AppContext&);
void registerSystemArea(UiRouter&, AppContext&);

inline void registerAreas(UiRouter& r, AppContext& c)
{
    registerFrameArea(r, c);
    registerTrackArea(r, c);
    registerSystemArea(r, c);
}
} // namespace app
