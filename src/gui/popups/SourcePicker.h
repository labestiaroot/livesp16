// The SOURCE picker (gui/popups/SourcePopup.cpp), reusable by any screen: one panel, the devices on the left (INTERNAL
// LINE IN, the USB interface by name with its state), their channels on the right (STEREO pairs, MONO channels). A
// request says who takes the input (SourceUse: what code 3 means and whether it is offered), the code in use, the
// title and where the chosen code goes; choosing writes once and closes, BACK / ✕ change nothing.
//
// Openers: TRACK MENU › SOURCE of a THRU track (popup id "track.source"), the SOURCE chip of SAMPLING/EDIT (id
// "sampling.source"), LIVE SAMPLING's SOURCE rail button and UTILITY › SYNC › AUDIO IN SOURCE (openSourcePicker).
#pragma once

#include "gui/core/Popup.h"
#include "gui/popups/InputSourcesView.h"

#include <functional>
#include <memory>
#include <string>

namespace gui
{
class ScreenHost;
}

namespace gui::popups
{
struct SourceRequest
{
    SourceUse use = SourceUse::Thru;
    int current = 0;
    std::string title;
    std::function<void(int code)> write;
};

// The picker over the host's view "audio.inputs" (null: the devices are unknown, every channel offered).
std::unique_ptr<PopupWidget> makeSourcePicker(ScreenHost& host, SourceRequest request);
// Pushes it over the current screen or popup (null when the nesting depth refuses it).
PopupWidget* openSourcePicker(ScreenHost& host, SourceRequest request);

// The sampler's SOURCE (the session's sampling.source): SAMPLING/EDIT, LIVE SAMPLING (use Monitor: no RESAMPLE).
SourceRequest samplingSourceRequest(ScreenHost& host, std::string title = "SAMPLING SOURCE",
                                    SourceUse use = SourceUse::Sampling);
// The sampler's SOURCE code now.
int samplingSource(ScreenHost& host);
} // namespace gui::popups
