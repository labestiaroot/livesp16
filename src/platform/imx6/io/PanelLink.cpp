// The panel link (see PanelLink.h).
#include "platform/imx6/io/PanelLink.h"

#include "base/os/Time.h"
#include "base/threads/Spawn.h"

#include <fcntl.h>
#include <poll.h>
#include <unistd.h>

namespace platform::imx6::io
{
PanelLink::PanelLink(const base::threads::ThreadMap& map, PanelLinkOptions options)
    : map_(map), options_(std::move(options)), device_("panel", options_.device, options_.ioctl, options_.adoptFd),
      decoder_(options_.decoder), touchDecoder_(options_.touch),
      fixedVelocity_(options_.decoder.fixedVelocity)
{
    staged_.finish();
}

PanelLink::~PanelLink() { stop(); }

base::Result<void> PanelLink::start(hal::TriggerSink* triggers)
{
    triggers_.store(triggers, std::memory_order_release);
    if (running())
        return {};
    if (auto r = device_.open(kPanelSteps); ! r)
        return r;
    int fds[2];
    if (::pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0)
    {
        device_.close();
        return base::Result<void>::failure("The panel cannot be started", "pipe2 failed");
    }
    wakeRead_ = fds[0];
    wakeWrite_ = fds[1];
    decoder_.reset();
    touchDecoder_.reset();
    queue_.releaseOwnership(); // a new reader thread produces (a restart)
    touch_.queue_.releaseOwnership();
    quit_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    auto t = base::threads::spawn(map_, base::threads::Role::Panel, [this] { run(); }, "panel");
    if (! t)
    {
        running_.store(false, std::memory_order_release);
        stop();
        return base::Result<void>::failure("The panel cannot be started", t.error().detail);
    }
    thread_ = std::move(t.value());
    if (options_.afterStart)
        options_.afterStart();
    return {};
}

void PanelLink::stop()
{
    const bool inStandby = lamps_.standby();
    quit_.store(true, std::memory_order_release);
    wake();
    if (thread_.joinable())
        thread_.join();
    if (inStandby && device_.fd() >= 0)
    {
        // Trap C: transmit a final standby frame (TX[102]=1, TX[103]=1, TX[119]=0xAA) and hold >= 12 ms
        // before stopping the SPI timer in device_.close().
        TxFrame standbyFrame;
        standbyFrame.setHardMute(true);
        standbyFrame.setStandby(true);
        standbyFrame.finish();
        (void) device_.transmit(standbyFrame.data(), kFrameBytes);
        base::os::sleepForNs(kTrapCHoldNs);
    }
    device_.close(); // timer off first (the EBUSY rule)
    for (int* fd : {&wakeRead_, &wakeWrite_})
        if (*fd >= 0)
        {
            ::close(*fd);
            *fd = -1;
        }
    running_.store(false, std::memory_order_release);
    triggers_.store(nullptr, std::memory_order_release);
}

void PanelLink::wake() noexcept
{
    if (wakeWrite_ >= 0)
    {
        const char b = 1;
        (void) ! ::write(wakeWrite_, &b, 1);
    }
}

void PanelLink::commitLamps() noexcept
{
    staged_.finish();
    lamps_.publish(staged_);
    wake();
}

void PanelLink::hardMute(bool on) noexcept
{
    lamps_.setHardMute(on);
    wake();
}

void PanelLink::setFixedVelocity(bool fixed) noexcept
{
    fixedVelocity_.store(fixed, std::memory_order_release);
}

bool PanelLink::enterStandby() noexcept
{
    if (! running())
        return false;
    lamps_.enterStandby();
    wake();
    return true;
}

void PanelLink::sendDue(std::int64_t& waitNs, std::int64_t nowNs) noexcept
{
    if (nowNs < 0)
    {
        if (! lamps_.hasPending())
            return;
        nowNs = base::os::monotonicNs();
    }
    TxFrame frame;
    if (! lamps_.take(nowNs, frame, waitNs))
        return;
    if (device_.transmit(frame.data(), kFrameBytes))
        txFrames_.fetch_add(1, std::memory_order_relaxed);
    else
        txErrors_.fetch_add(1, std::memory_order_relaxed);
}

void PanelLink::run() noexcept
{
    std::uint8_t frame[kFrameBytes];
    std::int64_t waitNs = 0;
    sendDue(waitNs);
    while (! quit_.load(std::memory_order_acquire))
    {
        pollfd p[2] = {{device_.fd(), POLLIN, 0}, {wakeRead_, POLLIN, 0}};
        const int r = ::poll(p, 2, static_cast<int>(waitNs / 1'000'000) + 1);
        std::int64_t nowNs = -1;
        if (r > 0 && (p[1].revents & POLLIN))
        {
            char drain[16];
            while (::read(wakeRead_, drain, sizeof drain) > 0)
            {
            }
        }
        if (r > 0 && (p[0].revents & (POLLIN | POLLHUP | POLLERR)))
        {
            const int n = device_.read(frame, kFrameBytes);
            if (n == 0 && (p[0].revents & (POLLHUP | POLLERR)) == 0)
            {
                // Clean EAGAIN/EINTR idle read: do not misclassify as a torn frame or spin.
            }
            else if (n != kFrameBytes)
            {
                shortReads_.fetch_add(1, std::memory_order_relaxed);
                base::os::sleepForNs(10'000'000); // torn frame or broken link: bounded backoff, do not spin
            }
            else if (! rxFrameOk(frame))
                badCrc_.fetch_add(1, std::memory_order_relaxed);
            else
            {
                const std::int64_t t = base::os::monotonicNs();
                nowNs = t;
                const bool fixed = fixedVelocity_.load(std::memory_order_acquire);
                if (fixed != decoder_.config().fixedVelocity)
                    decoder_.setFixedVelocity(fixed);
                decoder_.setTriggers(triggers_.load(std::memory_order_acquire));
                batch_.count = 0;
                decoder_.decode(frame, t, batch_); // pad hits reach the TriggerSink inside
                frames_.fetch_add(1, std::memory_order_relaxed);
                for (int i = 0; i < batch_.count; ++i)
                    if (! queue_.push(batch_.events[static_cast<std::size_t>(i)]))
                        dropped_.fetch_add(1, std::memory_order_relaxed);
                if (touch_.calibration_.fresh())
                    touchDecoder_.setCalibration(touch_.calibration_.read());
                if (hal::TouchEvent e; touchDecoder_.decode(frame, t, e) && ! touch_.queue_.push(e))
                    dropped_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        if (r == 0 && nowNs < 0)
            nowNs = base::os::monotonicNs();
        sendDue(waitNs, nowNs);
    }
}

PanelStats PanelLink::stats() const noexcept
{
    PanelStats s;
    s.frames = frames_.load(std::memory_order_relaxed);
    s.badCrc = badCrc_.load(std::memory_order_relaxed);
    s.shortReads = shortReads_.load(std::memory_order_relaxed);
    s.txFrames = txFrames_.load(std::memory_order_relaxed);
    s.txErrors = txErrors_.load(std::memory_order_relaxed);
    s.dropped = dropped_.load(std::memory_order_relaxed);
    s.running = running();
    return s;
}

std::string PanelLink::describe() const
{
    return "panel " + device_.path() + " (128-byte frames, lamps on change + 4 Hz heartbeat, LCD touch)";
}
} // namespace platform::imx6::io
