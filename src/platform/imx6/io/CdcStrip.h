// The touch strip as hal::Strip (plan §13.1 "CdcStrip"; ported from v1 platform/imx6/strip/StripSource): the AD7147
// capacitive converter on /dev/cdc_spi2.0, 4-byte frames on change (StripCodec.h). A reader thread (Role::Strip,
// FIFO 65 on core 2 on the unit) decodes the frames into an SPSC queue pop() drains on the UI thread. The strip's
// LEDs are panel lamps (strip.led.1…8 in the TX frame), so setLeds() has nothing to do here.
#pragma once

#include "base/os/Thread.h"
#include "base/rt/SpscQueue.h"
#include "base/threads/ThreadMap.h"
#include "hal/Input.h"
#include "platform/imx6/io/SpiDevice.h"
#include "platform/imx6/io/StripCodec.h"

#include <atomic>
#include <functional>
#include <string>

namespace platform::imx6::io
{
inline constexpr const char* kStripDevice = "/dev/cdc_spi2.0";

class CdcStrip final : public hal::Strip
{
public:
    CdcStrip(const base::threads::ThreadMap& map, std::string device = kStripDevice, IoctlFn ioctl = &systemIoctl,
             int adoptFd = -1, std::function<void()> afterStart = {}, StripConfig config = {});
    ~CdcStrip() override;
    CdcStrip(const CdcStrip&) = delete;
    CdcStrip& operator= (const CdcStrip&) = delete;

    base::Result<void> start() override;
    void stop() override;
    bool pop(hal::StripEvent& out) noexcept override { return queue_.pop(out); }
    long frames() const noexcept { return frames_.load(std::memory_order_relaxed); }
    long dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

private:
    void run() noexcept;

    const base::threads::ThreadMap& map_;
    SpiDevice device_;
    std::function<void()> afterStart_;
    StripDecoder decoder_;
    base::rt::SpscQueue<hal::StripEvent, 256> queue_;
    base::os::Thread thread_;
    std::atomic<bool> quit_ {false};
    std::atomic<long> frames_ {0}, dropped_ {0};
};
} // namespace platform::imx6::io
