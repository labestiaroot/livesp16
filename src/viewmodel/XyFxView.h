#pragma once

#include <string_view>

namespace viewmodel
{
struct XyFxView
{
    int effect = 0;
    std::string_view effectName {};
    int effectCount = 22;
    float x = 0.5f;
    float y = 0.5f;
    float mix = 1.0f;
    bool hold = false;
    bool latch = false;
    bool strip = false;
    int output = 0;
    bool active = false;
    bool running = false;
};
} // namespace viewmodel