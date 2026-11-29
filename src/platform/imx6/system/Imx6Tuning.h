// The unit's system tuning (plan §7.1): the unit's core map (audio alone on core 1, the engine's helpers on core 3, the
// control threads on core 2, UI and render on core 0), the core mask widened (the boot scripts start us on core 0),
// the interrupts placed beside their threads (io/IrqPlan.h), the panel's and the strip's transfer kthreads moved to the
// control core once they exist, memory locked. restore() puts every interrupt back on core 0.
//
// Settings: realtime=off, thread_map=…, irq_pinning=0 (leave the interrupts alone), lock_memory=0.
#pragma once

#include "hal/Platform.h"

#include <cstdint>
#include <string>
#include <vector>

namespace platform::imx6
{
class Imx6Tuning final : public hal::SystemTuning
{
public:
    explicit Imx6Tuning(const hal::PlatformSettings& settings, std::string procRoot = "/proc")
        : settings_(settings), proc_(std::move(procRoot))
    {
    }
    base::threads::ThreadMap threadMap() const override { return base::threads::unitThreadMap(); }
    hal::TuningReport apply(base::threads::ThreadMap& map) override;
    void restore() noexcept override;

    // Moves the panel's and the strip's FIFO transfer kthreads onto `cores` (bit n = core n); how many moved.
    int pinInputDriverThreads(std::uint64_t cores) noexcept;

private:
    hal::PlatformSettings settings_;
    std::string proc_;
    std::vector<int> movedIrqs_;
};
} // namespace platform::imx6
