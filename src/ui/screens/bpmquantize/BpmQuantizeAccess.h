// Test & runtime access to the BPM/QUANTIZE panel (the body of the `bpmQuantize` Modal): the focused field,
// 0 BPM · 1 SWING · 2 QUANTIZE; -1 when `body` is not the panel; plus AudioBpmEnv for real-time Line In BPM.
#pragma once

#include "ui/widgets/Widget.h"

#include <functional>

namespace ui
{
struct AudioBpmReading
{
    float bpm = 0.0f;        // measured BPM [40.0 .. 220.0]
    float confidence = 0.0f; // 0..1
    bool signalPresent = false;
    bool hasLock = false;
};

struct AudioBpmEnv
{
    std::function<AudioBpmReading()> read;
};

AudioBpmEnv& audioBpmEnv() noexcept;
int bpmQuantizeFocus(Widget* body);
} // namespace ui
