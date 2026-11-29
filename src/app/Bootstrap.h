// Program start-up and shut-down (plan §14): log, platform, system tuning, audio, input, display, the UI loop.
// Everything here is wiring; no feature logic.
#pragma once

#include "hal/Platform.h"

namespace app
{
// Runs the program with `settings` until it is asked to quit. Returns the process exit code.
int run(hal::PlatformSettings settings);
} // namespace app
