// Shared alert thresholds: the DSP >= 80% budget alert (UiSync) and the Bootstrap cpuHigh rule (DSP >= 80%,
// CPU >= 85%) share one definition so the UI code never drifts on the 80% threshold.
#pragma once

namespace base
{
constexpr int kCpuHighDspPercent = 80;     // the DSP % at which cpuHigh is set
constexpr int kCpuHighCpuPercent = 85;    // the CPU % at which cpuHigh is set (case 2 / the CPU part of case 3)
constexpr float kDspBudgetWarnThreshold = 0.80f; // = kCpuHighDspPercent / 100
} // namespace base
