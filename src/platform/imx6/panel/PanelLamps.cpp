// Panel lamps and the TX schedule (see PanelLamps.h). Device-independent: tests/unit/panel compiles it on the host.
#include "platform/imx6/panel/PanelLamps.h"

#include <algorithm>

namespace platform::imx6::panel
{
namespace
{
std::uint32_t echoColour(io::Control c) noexcept
{
    switch (c)
    {
    case io::Control::Rec:
        return io::lampcolour::red;
    case io::Control::Play:
        return io::lampcolour::green;
    case io::Control::AfsActive:
        return io::lampcolour::red;
    default:
        return io::lampcolour::white;
    }
}
} // namespace

LampBus::LampBus()
{
    echo_[io::Control::StripModePitch] = {io::LampMode::On, io::lampcolour::white, 0};
    renderEcho(0);
}

void LampBus::setWake(void (*wake)(void*), void* arg) noexcept
{
    std::lock_guard<core::PiMutex> lock(mutex_);
    wake_ = wake;
    wakeArg_ = arg;
}

void LampBus::publish(const TxFrame& f)
{
    void (*wake)(void*) = nullptr;
    void* arg = nullptr;
    {
        std::lock_guard<core::PiMutex> lock(mutex_);
        if (standby())
            return;
        external_.store(true, std::memory_order_release);
        if (! (f == frame_))
        {
            frame_ = f;
            changed_ = true;
            wake = wake_;
            arg = wakeArg_;
        }
    }
    if (wake != nullptr)
        wake(arg);
}

bool LampBus::enterStandby()
{
    void (*wake)(void*) = nullptr;
    void* arg = nullptr;
    {
        std::lock_guard<core::PiMutex> lock(mutex_);
        if (wake_ == nullptr)
            return false; // no panel link: nothing would carry the flag
        TxFrame f;
        f.setHardMute(true);
        f.setStandby(true);
        f.finish();
        frame_ = f;
        changed_ = true;
        external_.store(true, std::memory_order_release); // no echo render replaces the frame
        standby_.store(true, std::memory_order_release);
        hardMute_ = true;
        wake = wake_;
        arg = wakeArg_;
    }
    wake(arg);
    return true;
}

void LampBus::hardMute()
{
    void (*wake)(void*) = nullptr;
    void* arg = nullptr;
    {
        std::lock_guard<core::PiMutex> lock(mutex_);
        if (hardMute_)
            return;
        hardMute_ = true;
        changed_ = true;
        wake = wake_;
        arg = wakeArg_;
    }
    if (wake != nullptr)
        wake(arg);
}

void LampBus::echo(const io::ControlEvent& e)
{
    if (external())
        return;
    using Kind = io::ControlEvent::Kind;
    void (*wake)(void*) = nullptr;
    void* arg = nullptr;
    {
        std::lock_guard<core::PiMutex> lock(mutex_);
        const auto info = io::controlInfo(e.control);
        if (io::isPad(e.control) && e.kind == Kind::Press)
        {
            echo_[e.control] = {io::LampMode::Flash, 0, e.timeMs}; // white → dark over 1 s (UI-151)
            echoAnimUntilMs_ = std::max(echoAnimUntilMs_, e.timeMs + io::kFlashMs);
        }
        else if (info.kind == io::ControlKind::Button && info.lamp != io::LampKind::None &&
                 (e.kind == Kind::Press || e.kind == Kind::Release))
            echo_[e.control] = {e.kind == Kind::Press ? io::LampMode::On : io::LampMode::Off, echoColour(e.control), 0};
        else if (e.control == io::Control::Strip)
            io::stripLamps(e.value, e.kind != Kind::Release, false, io::StripMode::Pitch, echo_);
        else
            return;
        echoDirty_ = true; // rendered once by the next take(), however many events a frame carries
        wake = wake_;
        arg = wakeArg_;
    }
    if (wake != nullptr)
        wake(arg);
}

void LampBus::renderEcho(double nowMs)
{
    lastEchoRenderMs_ = nowMs;
    echoDirty_ = false;
    TxFrame f;
    for (const auto c : io::lampControls())
    {
        const auto out = io::resolve(echo_[c], nowMs);
        f.setLamp(c, out.rgb, out.level);
    }
    f.finish();
    if (! (f == frame_))
    {
        frame_ = f;
        changed_ = true;
    }
}

bool LampBus::setDiagnosticSweep(bool enabled)
{
    void (*wake)(void*) = nullptr;
    void* arg = nullptr;
    {
        std::lock_guard<core::PiMutex> lock(mutex_);
        if (enabled && standby())
            return false;
        diagSweep_.store(enabled, std::memory_order_release);
        diagStep_ = 0;
        lastDiagRenderMs_ = -1e12;
        changed_ = true;
        wake = wake_;
        arg = wakeArg_;
    }
    if (wake != nullptr)
        wake(arg);
    return true;
}

TxFrame LampBus::renderDiagSweep() const noexcept
{
    TxFrame f;
    const int phase = (diagStep_ / 16) & 3;
    const int pos = diagStep_ & 15;
    constexpr std::uint8_t kPeak = static_cast<std::uint8_t>(kRgbFullScale);
    constexpr std::uint8_t kDim = static_cast<std::uint8_t>(kRgbFullScale / 4);
    for (int i = 0; i < 16; ++i)
    {
        const std::uint8_t v =
            std::clamp<std::uint8_t>(i == pos ? kPeak : kDim, 0, static_cast<std::uint8_t>(kRgbFullScale));
        const std::uint8_t r = (phase == 0 || phase == 3) ? v : 0;
        const std::uint8_t g = (phase == 1 || phase == 3) ? v : 0;
        const std::uint8_t b = (phase == 2 || phase == 3) ? v : 0;
        f.setRgb(0x10 + i, r, g, b); // 16 pads
        f.setRgb(i, r, g, b);        // 16 step keys
    }
    const int monoIdx = diagStep_ % 15;
    if (monoIdx < 15)
        f.setMono(monoIdx, true, false);
    f.setMono(15 + (diagStep_ & 7), true, false); // strip LEDs
    f.finish();
    return f;
}

bool LampBus::take(double nowMs, TxFrame& out, double& waitMs)
{
    std::lock_guard<core::PiMutex> lock(mutex_);
    if (diagSweep_.load(std::memory_order_acquire) && ! standby())
    {
        const double diagSince = nowMs - lastDiagRenderMs_;
        const bool stepDue = changed_ || diagSince >= kDiagTickMs;
        if (stepDue)
        {
            out = renderDiagSweep();
            if (hardMute_)
            {
                out.setHardMute(true);
                out.finish();
            }
            lastDiagRenderMs_ = nowMs;
            lastSentMs_ = nowMs;
            changed_ = false;
            diagStep_ = (diagStep_ + 1) & 63;
        }
        const double rem = kDiagTickMs - (nowMs - lastDiagRenderMs_);
        waitMs = rem < 1.0 ? 1.0 : rem;
        return stepDue;
    }
    // A running echo fade is recomputed until one render lands after its end.
    const bool fading = lastEchoRenderMs_ <= echoAnimUntilMs_;
    if (! external() && (echoDirty_ || (fading && nowMs - lastEchoRenderMs_ >= kEchoTickMs)))
        renderEcho(nowMs);
    const bool animating = ! external() && lastEchoRenderMs_ <= echoAnimUntilMs_;
    const double since = nowMs - lastSentMs_;
    const bool due = (changed_ && since >= kMinGapMs) || since >= kHeartbeatMs;
    if (due)
    {
        out = frame_;
        if (hardMute_ && ! standby())
        {
            out.setHardMute(true);
            out.finish(); // the CRC again
        }
        changed_ = false;
        lastSentMs_ = nowMs;
    }
    const double nextBeat = kHeartbeatMs - (nowMs - lastSentMs_);
    waitMs = animating ? std::min(kEchoTickMs, nextBeat) : (changed_ ? kMinGapMs - since : nextBeat);
    if (waitMs < 1.0)
        waitMs = 1.0;
    return due;
}

void PanelLamps::flush()
{
    frame_.finish();
    bus_->publish(frame_);
    if (board_)
    {
        board_->setHpCutoff(hpCutoff_); // first: the filter switches in with its high-pass already set
        board_->setFilterIn(filterInUse_ && board_->loop());
    }
}
} // namespace platform::imx6::panel
