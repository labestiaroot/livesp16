#include "hal/Clock.h"

#include "base/os/Time.h"

namespace hal
{
std::int64_t SystemClock::monotonicNs() const noexcept { return base::os::monotonicNs(); }
std::int64_t SystemClock::wallNs() const noexcept { return base::os::wallNs(); }
// 2020-01-01: a clock before that was not set (the unit starts at 2016 every boot).
bool SystemClock::wallTrusted() const noexcept { return base::os::wallNs() > 1'577'836'800'000'000'000LL; }
void SystemClock::sleepUntilNs(std::int64_t deadline) noexcept { base::os::sleepUntilNs(deadline); }
} // namespace hal
