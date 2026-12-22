// Shared alert thresholds: the DSP >= 85% budget alert (UiSync, aligned with DspBudgetGovernor::highThreshold = 0.85f)
// and the Bootstrap cpuHigh rule (DSP >= 80%, CPU >= 85%) share one definition so UI/engine thresholds stay coherent.
#pragma once

namespace base
{
constexpr int kCpuHighDspPercent = 80;           // the DSP % at which cpuHigh is set
constexpr int kCpuHighCpuPercent = 85;           // the CPU % at which cpuHigh is set (case 2 / the CPU part of case 3)
constexpr float kDspBudgetWarnThreshold = 0.85f; // aligned with DspBudgetGovernor::highThreshold = 0.85f
} // namespace base
