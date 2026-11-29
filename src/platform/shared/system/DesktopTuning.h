// System tuning for a general-purpose Linux/desktop machine (also headless): the desktop thread map (no pinning),
// real-time priorities fitted to what the system grants (RLIMIT_RTPRIO, or rtkit's range), memory locked when allowed.
// Settings: realtime=off makes every role normal; thread_map=… overrides entries (base/threads/ThreadMap.h).
#pragma once

#include "hal/Platform.h"

namespace platform::shared
{
class DesktopTuning final : public hal::SystemTuning
{
public:
    explicit DesktopTuning(const hal::PlatformSettings& settings) : settings_(settings) {}
    base::threads::ThreadMap threadMap() const override;
    hal::TuningReport apply(base::threads::ThreadMap& map) override;

private:
    hal::PlatformSettings settings_;
};
} // namespace platform::shared
