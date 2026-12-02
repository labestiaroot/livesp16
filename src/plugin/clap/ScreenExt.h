// org.sixteen.screen: the plug-in's own body screen on PLUGIN tracks (plan §10.2). The C headers live in the SDK
// (sdk/sp16-clap/include/sixteen/, MIT, so plug-ins of any licence can include them); the host uses them as they are.
//   /2  screen.h     the current version: preferred size, render on request with dirty rectangles, encoders through
//                    clap.remote-controls.
//   /1  screen-v1.h  PR #16's version, for plug-ins built for it: a fixed 780 x 285 canvas rendered every frame, and
//                    a six-knob bank of the plug-in's own (knobs()).
// A plug-in that offers both is hosted through /2. Main thread.
#pragma once

#include <sixteen/screen-v1.h>
#include <sixteen/screen.h>

namespace plugin::clap
{
class Instance;

// The plug-in's org.sixteen.screen/2 when usable (version, struct size up to render, render set), else null.
const sixteen_plugin_screen_t* screenV2(const Instance& instance) noexcept;
// The plug-in's org.sixteen.screen/1 when the host uses it (render set, no usable /2), else null.
const sixteen_plugin_screen_v1_t* screenV1(const Instance& instance) noexcept;
} // namespace plugin::clap
