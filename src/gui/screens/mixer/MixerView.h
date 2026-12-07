// What MIXER shows that is not a parameter value (v1 read fx::environment()): the effect names of the two bus slots of
// the current scene for the FX SETTING card, and the bus page MASTER/SEND FX opens on (the last "mixer.busPage"). View
// name "mixer"; null = both NONE, the page last shown.
#pragma once

#include <string_view>

namespace gui::screens
{
struct MixerView
{
    std::string_view sendFx = "NONE", sendBFx = "NONE", masterFx = "NONE";
    int busPage = 0; // 0 SEND A, 1 MASTER, 2 SEND B
    int sendADevices = 0, sendBDevices = 0, masterDevices = 0;
};
} // namespace gui::screens
