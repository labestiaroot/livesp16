#pragma once

#include <array>
#include <string_view>

namespace viewmodel
{
// The engine's XyField output order (engine::OutPort): the XY FX output is one of the device's stereo pairs.
inline constexpr std::array<std::string_view, 16> kXyOutputNames{
    "MASTER", "OUT 3-4", "OUT 5-6", "OUT 7-8", "PHONES", "FILTER SEND", "OFF", "OFF",
    "OFF",    "OFF",     "OFF",     "OFF",     "OFF",    "OFF",         "OFF", "OFF"};

inline std::string_view xyOutputName(int output) noexcept
{
    return output >= 0 && output < static_cast<int>(kXyOutputNames.size())
               ? kXyOutputNames[static_cast<std::size_t>(output)]
               : std::string_view("OFF");
}

struct XyFxView
{
    int effect = 0;
    std::string_view effectName{};
    int effectCount = 22;
    std::array<std::string_view, 22> effectNames{};
    float x = 0.5f;
    float y = 0.5f;
    float mix = 1.0f;
    bool hold = false;
    bool latch = false;
    bool strip = false;
    bool bypass = false;
    int output = 0;
    std::string_view outputName{};
    bool active = false;
    bool running = false;

    // The advanced fields (XyField XParam / YParam / Release / Option / Reverse / Limiter / Tracks) and the
    // looper's effective rate: pure values, filled by the frame view from the engine.
    int xParam = -1, yParam = -1; // -1 = the effect's own knob; -2 = off; else knob 0..11
    int knobCount = 12, axisOff = -2;
    float release = 0.0f, releaseMax = 4000.0f; // ms
    int option = 0, optionIndex = 0, optionCount = 0;
    std::array<int, 16> optionValues{};
    bool reverse = false;
    bool limiter = true;
    int tracks = -1; // input mask: 0 = bypass, -1 output, -2 group A, -3 group B, else bit t-1 = track t
    int tracksCount = 16;
    int targetRack = -1; // -1 = MASTER, 0..15 = RACK 01..16
    bool looper = false;
    float looperSpeed = 1.0f;
};
} // namespace viewmodel
