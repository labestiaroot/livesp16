#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace viewmodel
{
struct MixerView
{
    std::string_view sendFx = "NONE", sendBFx = "NONE", masterFx = "NONE";
    int busPage = 0; // 0 SEND A, 1 MASTER, 2 SEND B
    int sendADevices = 0, sendBDevices = 0, masterDevices = 0;
    std::array<bool, base::kTracks> trackSendAPre{};
    std::array<bool, base::kTracks> trackSendBPre{};
    std::array<bool, base::kRacks> rackSendAPre{};
    std::array<bool, base::kRacks> rackSendBPre{};
    bool armMuteMode = false;
    std::uint16_t armedRackMuteMask = 0;
    std::uint16_t armedTrackMuteMask = 0;             // focused rack's armed track mute bits
    std::array<bool, 2> sendReturnZero{false, false}; // [0]=Send A return==0, [1]=Send B return==0
    std::array<bool, 2> sendChainEmpty{false, false}; // [0]=Send A, [1]=Send B: no active non-bypassed FX
    std::array<bool, base::kRacks> rackMuted{};       // live rack mute state (rack 0..15)
    std::array<bool, base::kTracks> trackVolZero{};   // focused rack track volume == 0 (post-fader hint)
    std::array<bool, base::kRacks> rackVolZero{};     // rack volume == 0 (post-fader hint)
};
} // namespace viewmodel
