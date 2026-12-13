// The unit's panel as hal::Panel + hal::TouchInput (plan §13.1 "PanelLink"; ported from v1 platform/imx6/panel/
// PanelLink): /dev/subucom_spi0.1, 128-byte RX frames in every 3 ms, 128-byte TX lamp frames out.
//
// One reader thread (Role::Panel, FIFO 72 on core 2 on the unit) polls the link and a wake pipe. Per RX frame it
// checks the CRC, decodes the controls (PanelDecoder: pad hits go straight to the TriggerSink, the < 1 ms path) into
// an SPSC queue the UI thread drains with pop(), decodes the LCD touch (TouchDecoder, 4-sample debounce) into the
// touch queue, and between frames sends the TX frame the LampSchedule says is due (on change ≤ 100/s, else the 4 Hz
// heartbeat). hardMute() and enterStandby() mark every following frame. The app uses only HardMute: its standby is the
// boot menu's handoff (app/StandbyHandoff.h), whose launcher sends the standby flag after the stick is unmounted.
// Only one process may own the link: this replaces the stock application. Never open M1 (/dev/subucom_spi0.0).
#pragma once

#include "base/os/Thread.h"
#include "base/rt/SpscQueue.h"
#include "base/rt/TripleBuffer.h"
#include "base/threads/ThreadMap.h"
#include "hal/Input.h"
#include "platform/imx6/io/LampSchedule.h"
#include "platform/imx6/io/PanelCodec.h"
#include "platform/imx6/io/SpiDevice.h"
#include "platform/imx6/io/TouchDecoder.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>

namespace platform::imx6::io
{
inline constexpr const char* kPanelDevice = "/dev/subucom_spi0.1";

struct PanelLinkOptions
{
    std::string device = kPanelDevice;
    IoctlFn ioctl = &systemIoctl;
    int adoptFd = -1; // tests: run over this descriptor instead of opening `device`
    DecoderConfig decoder {};
    TouchContact touch {};
    // Called on the starting thread once the driver's timer runs (the unit pins the driver's kthread then). May be null.
    std::function<void()> afterStart;
};

struct PanelStats
{
    long frames = 0, badCrc = 0, shortReads = 0, txFrames = 0, txErrors = 0, dropped = 0;
    bool running = false;
};

// The touch half of the panel frame.
class PanelTouch final : public hal::TouchInput
{
public:
    PanelTouch() : calibration_(factoryTouchCalibration()) {}
    bool pop(hal::TouchEvent& out) noexcept override { return queue_.pop(out); }
    void setCalibration(const hal::TouchCalibration& c) override
    {
        calibration_.write() = c;
        calibration_.publish();
    }

private:
    friend class PanelLink;
    base::rt::SpscQueue<hal::TouchEvent, 256> queue_;
    base::rt::TripleBuffer<hal::TouchCalibration> calibration_; // UI → reader
};

class PanelLink final : public hal::Panel
{
public:
    PanelLink(const base::threads::ThreadMap& map, PanelLinkOptions options = {});
    ~PanelLink() override;
    PanelLink(const PanelLink&) = delete;
    PanelLink& operator= (const PanelLink&) = delete;

    hal::PanelCaps caps() const noexcept override { return {true, true, true, true}; }
    base::Result<void> start(hal::TriggerSink* triggers) override;
    void stop() override;
    bool pop(hal::ControlEvent& out) noexcept override { return queue_.pop(out); }
    void setLamp(hal::Control c, hal::Rgb rgb, std::uint8_t level) noexcept override { staged_.setLamp(c, rgb, level); }
    void setBrightness(std::uint8_t level1to4) noexcept { staged_.setBrightness(level1to4); }
    void commitLamps() noexcept override;
    void hardMute(bool on) noexcept override;
    void setFixedVelocity(bool fixed) noexcept override;

    static constexpr std::int64_t kTrapCHoldNs = 20'000'000LL; // >= 12 ms Trap C hold before SPI timer stop

    hal::TouchInput& touch() noexcept { return touch_; }
    // The standby flag (with HardMute, every lamp dark) on every frame from now on, as after the stock application's
    // standby. False when the link is not running (nothing would carry the flag). The app never sets it: the tests do.
    bool enterStandby() noexcept;
    bool running() const noexcept { return running_.load(std::memory_order_acquire); }
    PanelStats stats() const noexcept;
    std::string describe() const;

private:
    void run() noexcept;
    void wake() noexcept;
    void sendDue(std::int64_t& waitNs, std::int64_t nowNs = -1) noexcept;

    const base::threads::ThreadMap& map_;
    PanelLinkOptions options_;
    SpiDevice device_;
    PanelDecoder decoder_;
    TouchDecoder touchDecoder_;
    PanelTouch touch_;
    LampSchedule lamps_;
    TxFrame staged_; // UI thread
    EventBatch batch_;
    base::rt::SpscQueue<hal::ControlEvent, 1024> queue_;
    std::atomic<hal::TriggerSink*> triggers_ {nullptr};
    int wakeRead_ = -1, wakeWrite_ = -1;
    base::os::Thread thread_;
    std::atomic<bool> quit_ {false}, running_ {false};
    std::atomic<bool> fixedVelocity_ {false};
    std::atomic<long> frames_ {0}, badCrc_ {0}, shortReads_ {0}, txFrames_ {0}, txErrors_ {0}, dropped_ {0};
};
} // namespace platform::imx6::io
