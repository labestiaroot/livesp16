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
    std::uint16_t armedTrackMuteMask = 0; // focused rack's armed track mute bits
};
} // namespace viewmodel
