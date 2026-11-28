// The hardware panel link (see PanelLink.h). Device only: open/ioctl/poll on /dev/subucom_spi0.1.
#include "platform/imx6/panel/PanelLink.h"

#include "platform/imx6/panel/DriverIoctl.h"
#include "platform/imx6/panel/InputTrace.h"

#include "io/controllers/AppRequests.h"
#include "io/controllers/PanelPads.h"

#include "core/util/ThreadRole.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <mutex>

namespace platform::imx6
{
namespace
{
constexpr const char* panelPath = "/dev/subucom_spi0.1";
// Panel driver requests accepted by the emulator's hardware shim (hardware_stub.c).
constexpr unsigned long reqSetInterval = 0x40047002UL, reqSetBits = 0x40027003UL, reqSetBytes = 0x40047004UL,
                        reqSetEndian = 0x40017009UL, reqTransfer = 0x40107000UL;
struct SpiTransfer // hardware_stub.c struct spi_message (16 bytes)
{
    std::uint8_t multiId, reserved, partId, partCount;
    std::uint32_t bytes;
    std::uint64_t txBuf;
};
static_assert(sizeof(SpiTransfer) == 16, "the SPI transfer descriptor is 16 bytes");

double nowMs() noexcept
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}
} // namespace

PanelLink::PanelLink(engine::TriggerSink* triggers, std::shared_ptr<panel::LampBus> lamps, bool trace,
                     bool powerActiveLow, int touchDebounceFrames)
    : triggers_(triggers), lamps_(std::move(lamps)), trace_(trace), powerActiveLow_(powerActiveLow)
{
    for (auto& p : padAdcRaw_)
        p.store(-1, std::memory_order_relaxed);
    auto config = decoder_.config();
    config.powerActiveLow = powerActiveLow;
    config.touch = loadDefaultTouchCalibration();
    config.touchStableFrames = std::clamp(touchDebounceFrames, 3, 4);
    pendingTouch_ = config.touch;
    pendingDebounce_ = config.touchStableFrames;
    decoder_.configure(config);
    decoder_.setTriggers(triggers_);
}

bool PanelLink::loadTouchCalibrationFile(const char* path, panel::TouchCalibration& out) noexcept
{
    if (path == nullptr || *path == 0)
        return false;
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    struct stat st
    {
    };
    if (::fstat(fd, &st) != 0 || ! S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 4096)
    {
        ::close(fd);
        return false;
    }
    char buf[4096];
    std::size_t total = 0;
    while (total < static_cast<std::size_t>(st.st_size))
    {
        const ssize_t n = ::read(fd, buf + total, sizeof(buf) - total);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            ::close(fd);
            return false;
        }
        if (n == 0)
            break;
        total += static_cast<std::size_t>(n);
    }
    ::close(fd);
    return panel::parseTouchCalibration(std::string_view(buf, total), out);
}

panel::TouchCalibration PanelLink::loadDefaultTouchCalibration() noexcept
{
    panel::TouchCalibration cal;
    for (const char* path :
         {"/root/data/userTouchCalibration", "/root/data/userTouchCalibration.xml", "/root/data/touchcalibration"})
    {
        if (loadTouchCalibrationFile(path, cal))
            return cal;
    }
    return panel::TouchCalibration{}; // deterministic fallback: 940/72/87/866
}

bool PanelLink::setTouchCalibration(const panel::TouchCalibration& cal) noexcept
{
    if (! panel::isValidTouchCalibration(cal))
        return false;
    {
        std::lock_guard<core::PiMutex> lock(touchMutex_);
        pendingTouch_ = cal;
        if (! running_.load(std::memory_order_relaxed))
            (void)decoder_.setTouchCalibration(cal);
    }
    touchDirty_.store(true, std::memory_order_release);
    return true;
}

void PanelLink::setTouchDebounceFrames(int frames) noexcept
{
    const int clamped = std::clamp(frames, 3, 4);
    {
        std::lock_guard<core::PiMutex> lock(touchMutex_);
        pendingDebounce_ = clamped;
        if (! running_.load(std::memory_order_relaxed))
            decoder_.setTouchDebounceFrames(clamped);
    }
    touchDirty_.store(true, std::memory_order_release);
}

panel::TouchCalibration PanelLink::touchCalibration() const noexcept
{
    std::lock_guard<core::PiMutex> lock(touchMutex_);
    return pendingTouch_;
}

PanelLink::~PanelLink()
{
    if (touchTarget_)
    {
        std::lock_guard<core::PiMutex> lock(touchTarget_->mutex);
        if (touchTarget_->link == this)
            touchTarget_->link = nullptr;
    }
    stop();
}

void PanelLink::bindTouchTarget(std::shared_ptr<TouchTarget> target) noexcept
{
    touchTarget_ = std::move(target);
    if (touchTarget_)
    {
        std::lock_guard<core::PiMutex> lock(touchTarget_->mutex);
        touchTarget_->link = this;
    }
}

bool PanelLink::start(std::string& info)
{
    fd_ = ::open(panelPath, O_RDWR | O_CLOEXEC);
    if (fd_ < 0)
    {
        info = std::string("panel: cannot open ") + panelPath + ": " + std::strerror(errno);
        return false;
    }
    // Timer off first: the driver refuses bits/bytes while it runs, and the stock app leaves it on (DriverIoctl.h).
    std::uint16_t bits = 32;
    std::uint8_t endian = 1, timerOff = 0, timerOn = 1;
    std::uint32_t bytes = panel::kFrameBytes, interval = 3;
    if (! driverIoctl(fd_, "panel", "timer off", reqSetTimer, &timerOff, info) ||
        ! driverIoctl(fd_, "panel", "set bits", reqSetBits, &bits, info) ||
        ! driverIoctl(fd_, "panel", "set endian", reqSetEndian, &endian, info) ||
        ! driverIoctl(fd_, "panel", "set bytes", reqSetBytes, &bytes, info) ||
        ! driverIoctl(fd_, "panel", "set interval", reqSetInterval, &interval, info) ||
        ! driverIoctl(fd_, "panel", "timer on", reqSetTimer, &timerOn, info))
    {
        ::close(fd_);
        fd_ = -1;
        return false;
    }
    int pipeFds[2];
    if (::pipe(pipeFds) == 0)
    {
        wakeRead_ = pipeFds[0];
        wakeWrite_ = pipeFds[1];
        for (int fd : pipeFds)
        {
            ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
            ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        }
    }
    if (lamps_)
        lamps_->setWake(&PanelLink::wake, this);
    quit_ = false;
    running_ = true;
    thread_ = std::thread([this] { run(); });
    info = std::string("panel: 128-byte RX frames from ") + panelPath + ", TX lamp frames on change + 4 Hz heartbeat" +
           (lamps_ ? "" : " (no lamps)");
    return true;
}

void PanelLink::stop()
{
    quit_ = true;
    wake(this);
    if (thread_.joinable())
        thread_.join();
    if (lamps_)
        lamps_->setWake(nullptr, nullptr);
    if (fd_ >= 0)
        driverTimerOff(fd_); // leave the device idle for the stock app
    for (int* fd : {&fd_, &wakeRead_, &wakeWrite_})
        if (*fd >= 0)
        {
            ::close(*fd);
            *fd = -1;
        }
    running_ = false;
}

void PanelLink::wake(void* self)
{
    auto* link = static_cast<PanelLink*>(self);
    if (link->wakeWrite_ >= 0)
    {
        const char b = 1;
        (void)! ::write(link->wakeWrite_, &b, 1);
    }
}

void PanelLink::sendDue(double now, double& waitMs)
{
    waitMs = 100.0;
    if (! lamps_)
        return;
    panel::TxFrame frame;
    if (! lamps_->take(now, frame, waitMs))
        return;
    SpiTransfer t{0, 0, 0, 1, panel::kFrameBytes, reinterpret_cast<std::uintptr_t>(frame.data())};
    if (ioctl(fd_, reqTransfer, &t) == 0)
        txFrames_.fetch_add(1, std::memory_order_relaxed);
    else
        txErrors_.fetch_add(1, std::memory_order_relaxed);
}

void PanelLink::run()
{
    // Pad hits leave this thread for the engine (UI-118): real-time, on the control core (core/util/ThreadRole.h).
    (void)core::threads::apply(core::threads::Role::Panel, "panel");
    std::uint8_t frame[panel::kFrameBytes];
    double waitMs = 0;
    sendDue(nowMs(), waitMs);
    while (! quit_)
    {
        pollfd p[2] = {{fd_, POLLIN, 0}, {wakeRead_, POLLIN, 0}};
        const int r = ::poll(p, wakeRead_ >= 0 ? 2 : 1, static_cast<int>(waitMs) + 1);
        if (r > 0 && wakeRead_ >= 0 && (p[1].revents & POLLIN))
        {
            char drain[16];
            while (::read(wakeRead_, drain, sizeof drain) > 0)
            {
            }
        }
        if (r > 0 && (p[0].revents & POLLIN))
        {
            const auto n = ::read(fd_, frame, sizeof frame);
            if (n != panel::kFrameBytes)
            {
                shortReads_.fetch_add(1, std::memory_order_relaxed);
                if (n < 0 && errno != EAGAIN && errno != EINTR)
                    ::usleep(10000);
            }
            else if (! panel::rxFrameOk(frame))
                badCrc_.fetch_add(1, std::memory_order_relaxed);
            else
            {
                if (io::PanelPadPrefs prefs; io::takePanelPads(padPrefsSeen_, prefs)) // UTILITY changed a pad row
                {
                    io::PadCalibration c;
                    io::PadResponse resp;
                    io::applyPanelPadPrefs(prefs, padBase_, c, resp);
                    decoder_.setPads(c, resp);
                }
                if (touchDirty_.exchange(false, std::memory_order_acquire))
                {
                    panel::TouchCalibration cal;
                    int debounce = 3;
                    {
                        std::lock_guard<core::PiMutex> lock(touchMutex_);
                        cal = pendingTouch_;
                        debounce = pendingDebounce_;
                    }
                    (void)decoder_.setTouchCalibration(cal);
                    decoder_.setTouchDebounceFrames(debounce);
                }
                batch_.count = 0;
                const double t = nowMs();
                decoder_.decode(frame, t, batch_); // pad hits reach the TriggerSink inside (UI-118)
                for (int i = 0; i < 16; ++i)
                    padAdcRaw_[static_cast<std::size_t>(i)].store(decoder_.padRawPressure(i),
                                                                  std::memory_order_relaxed);
                touchRawX_.store(decoder_.touchRawX(), std::memory_order_relaxed);
                touchRawY_.store(decoder_.touchRawY(), std::memory_order_relaxed);
                touchPressed_.store(decoder_.touchPressed(), std::memory_order_relaxed);
                potDriveRaw_.store(decoder_.potRaw(0), std::memory_order_relaxed);
                potMasterRaw_.store(decoder_.potRaw(1), std::memory_order_relaxed);
                potHpfRaw_.store(decoder_.potRaw(2), std::memory_order_relaxed);
                frames_.fetch_add(1, std::memory_order_relaxed);
                powerLevel_.store(decoder_.powerLevel(), std::memory_order_relaxed);
                if (decoder_.takePowerPress()) // the POWER/STANDBY key on the back: the app powers off
                    io::requestStandby();
                if (const int usbEdge = decoder_.takeUsbStopEdge(); usbEdge != 0)
                {
                    const io::ControlEvent usbEvent{usbEdge > 0 ? io::ControlEvent::Kind::Press
                                                                : io::ControlEvent::Kind::Release,
                                                    io::Control::UsbStop, 0, io::kSourcePanel, t};
                    if (! queue_.push(usbEvent))
                        dropped_.fetch_add(1, std::memory_order_relaxed);
                    if (lamps_)
                        lamps_->echo(usbEvent);
                }
                for (int i = 0; i < batch_.count; ++i)
                {
                    const auto& e = batch_.events[static_cast<std::size_t>(i)];
                    if (! queue_.push(e))
                        dropped_.fetch_add(1, std::memory_order_relaxed);
                    if (lamps_)
                        lamps_->echo(e);
                }
            }
        }
        sendDue(nowMs(), waitMs);
    }
}

void PanelLink::poll(std::vector<io::ControlEvent>& out)
{
    // The power key's raw bit, at its first frame and at every change (no control event: diagnostics only).
    if (const int level = powerLevel_.load(std::memory_order_relaxed); trace_ && level != powerTraced_)
    {
        powerTraced_ = level;
        const bool pressed = (level == 0) == powerActiveLow_;
        std::printf("[sp16-mod] %s INPUT panel power raw %d (%s, %s)\n", identity::envPrefix, level,
                    pressed ? "pressed" : "up", powerActiveLow_ ? "active-low" : "active-high");
        std::fflush(stdout);
    }
    io::ControlEvent e;
    while (queue_.pop(e))
    {
        if (trace_)
            traceInput(id(), e);
        out.push_back(e);
    }
}

PanelStats PanelLink::stats() const
{
    PanelStats s;
    s.frames = frames_.load();
    s.badCrc = badCrc_.load();
    s.shortReads = shortReads_.load();
    s.txFrames = txFrames_.load();
    s.txErrors = txErrors_.load();
    s.dropped = dropped_.load();
    s.running = running_.load();
    return s;
}

PanelLiveTelemetry PanelLink::liveTelemetry() const noexcept
{
    PanelLiveTelemetry t;
    for (int i = 0; i < 16; ++i)
        t.padAdcRaw[static_cast<std::size_t>(i)] =
            padAdcRaw_[static_cast<std::size_t>(i)].load(std::memory_order_relaxed);
    t.touchRawX = touchRawX_.load(std::memory_order_relaxed);
    t.touchRawY = touchRawY_.load(std::memory_order_relaxed);
    t.touchPressed = touchPressed_.load(std::memory_order_relaxed);
    auto normPot = [](int raw) noexcept
    { return raw >= 0 ? static_cast<float>(raw) / static_cast<float>(panel::kAnalogFullScale) : -1.0f; };
    t.potDrive = normPot(potDriveRaw_.load(std::memory_order_relaxed));
    t.potMaster = normPot(potMasterRaw_.load(std::memory_order_relaxed));
    t.potHpf = normPot(potHpfRaw_.load(std::memory_order_relaxed));
    return t;
}
} // namespace platform::imx6
