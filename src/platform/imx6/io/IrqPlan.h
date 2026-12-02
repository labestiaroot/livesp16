// Where the unit's interrupts and driver kthreads run (plan §7.1 "SystemTuning"): the audio DMA (sdma) beside the
// audio thread on core 1; UART2 (DIN MIDI), the SPI controllers (panel, strip), the USB host (EHCI) and USB-B
// (S2R72V27) beside the control threads on core 2; every other movable SPI interrupt on core 0. The panel's and the
// strip's FIFO-98 transfer kthreads (they appear once their timers start) go to core 2 too. Pure parsing of /proc
// text; the writes are Imx6Tuning's.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace platform::imx6::io
{
struct IrqLine
{
    int irq = -1;
    std::string name; // the action names at the end of the /proc/interrupts line ("sdma", "spi_imx", "ehci_hcd:usb1")
};
// The numbered lines of a /proc/interrupts text (IPI, LOC, Err … rows are skipped).
std::vector<IrqLine> parseInterrupts(std::string_view text);

struct IrqRule
{
    const char* match; // a substring of the name
    int irq;           // or this number (−1 = by name only)
    int core;
};
// UART2 is irq 59 (32 + 27, MX6Q_INT_UART2): every i.MX UART asks for its interrupt under the same driver name.
// USB-B is IC4100 S2R72V27 (s1r72v27_udc, irq 381 on stock Linux 3.0.101).
inline constexpr IrqRule kIrqRules[] = {
    {"sdma", -1, 1}, {nullptr, 59, 2}, {"spi_imx", -1, 2}, {"ehci", -1, 2}, {"s1r72v27", 381, 2},
};
// ARM GICv1: IRQs 0..31 are per-CPU SGI/PPI (not movable); IRQs >= 32 are movable SPIs.
constexpr bool isMovableSpiIrq(const IrqLine& line) noexcept { return line.irq >= 32; }
// The core of one line under kIrqRules (0 when no rule matches).
int irqCore(const IrqLine& line) noexcept;

// One thread of /proc/<pid>/stat: its name, scheduling policy and real-time priority.
struct ThreadStat
{
    std::string comm;
    int rtPriority = 0;
    int policy = 0; // 1 = SCHED_FIFO, 2 = SCHED_RR
    bool ok = false;
};
ThreadStat parseStat(std::string_view stat);
// A driver transfer kthread of the panel or the strip: a FIFO thread whose name names the SPI input drivers.
bool isInputDriverThread(const ThreadStat& s) noexcept;
} // namespace platform::imx6::io
