// SPDX-License-Identifier: MIT
// The example synth's instance (ExampleSynth.cpp: the CLAP glue; ExampleScreen.cpp: org.sixteen.screen/2).
#pragma once

#include "SynthCore.h"

#include <clap/clap.h>
#include <sixteen/screen.h>

#include <atomic>

namespace sp16example
{
inline constexpr const char* kPluginId = "org.freesp16.example-synth";

struct Plugin
{
    clap_plugin_t plugin {};
    const clap_host_t* host = nullptr;
    const sixteen_host_screen_t* hostScreen = nullptr;
    SynthCore core;
    double sampleRate = 44100.0;
    std::atomic<bool> screenDirty {false};
    // screen state (main thread)
    uint16_t width = 0, height = 0;
    int selected = 0;
    std::array<int, kParamCount> drawn {}; // bar heights on the canvas (−1 = not drawn)
    void requestRedraw();
};

extern const sixteen_plugin_screen_t kScreenExt;
} // namespace sp16example
