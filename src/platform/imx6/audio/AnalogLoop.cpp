// The analog filter board's controls (see AnalogLoop.h).
#include "platform/imx6/audio/AnalogLoop.h"

#include "base/Log.h"
#include "base/os/Time.h"
#include "platform/imx6/io/CodecMap.h"

#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>

namespace platform::imx6
{
namespace
{
// Stock LUT 0x0085d450: flat 4 for i <= 56, exponential 4 * (3276/4)^((i-56)/(1023-56)) above, clamped [4..3276].
unsigned evalStockDac7811Lut(int pot0to1023) noexcept
{
    const int i = std::clamp(pot0to1023, 0, 1023);
    if (i <= 56)
        return static_cast<unsigned>(io::kDacMin);
    const double t = static_cast<double>(i - 56) / static_cast<double>(1023 - 56);
    const double raw = 4.0 * std::pow(static_cast<double>(io::kDacMax) / static_cast<double>(io::kDacMin), t);
    return static_cast<unsigned>(std::clamp<int>(static_cast<int>(std::llround(raw)), io::kDacMin, io::kDacMax));
}
} // namespace
Imx6AnalogLoop::~Imx6AnalogLoop()
{
    for (int fd : {gpioFd_, dacFd_})
        if (fd >= 0)
            ::close(fd);
}

bool Imx6AnalogLoop::writeLine(int line, unsigned char level, const char* what) noexcept
{
    if (gpioFailed_)
        return false;
    if (gpioFd_ < 0 && (gpioFd_ = ::open(gpioPath_.c_str(), O_WRONLY | O_CLOEXEC)) < 0)
    {
        gpioFailed_ = true;
        APP_LOG_WARN("afs", "%s: cannot open %s: %s", what, gpioPath_.c_str(), std::strerror(errno));
        return false;
    }
    if (::lseek(gpioFd_, line, SEEK_SET) != line || ::write(gpioFd_, &level, 1) != 1)
    {
        gpioFailed_ = true;
        APP_LOG_WARN("afs", "%s: write to %s failed: %s", what, gpioPath_.c_str(), std::strerror(errno));
        return false;
    }
    return true;
}

void Imx6AnalogLoop::selectLoop()
{
    // ERR-11: keep GPIO 133 at 0 permanently in normal operation; ACTIVE ON/OFF routes purely via AnalogFilterSlot.
    if (! loopSelected_ && writeLine(kSelectLine, io::filterSelectLevel(true), "filter select"))
        loopSelected_ = true;
}

void Imx6AnalogLoop::setLimiter(bool on)
{
    if (lastLimiter_ == static_cast<int>(on))
        return;
    if (writeLine(kLimitLine, on ? 1 : 0, "limiter"))
        lastLimiter_ = on ? 1 : 0;
}

void Imx6AnalogLoop::setHighpassCv(std::uint16_t value)
{
    if (dacFailed_)
        return;
    const unsigned target = value > 1023 ? static_cast<unsigned>(std::clamp<int>(value, io::kDacMin, io::kDacMax))
                                         : evalStockDac7811Lut(static_cast<int>(value));
    const std::int64_t nowNs = base::os::monotonicNs();
    if (! hasSmoothed_)
    {
        smoothedCode_ = static_cast<float>(io::kDacMin);
        lastCvNs_ = nowNs;
        hasSmoothed_ = true;
    }
    constexpr float kTauMs = 50.0f;
    const float dtMs = std::clamp(static_cast<float>(nowNs - lastCvNs_) / 1'000'000.0f, 0.0f, kTauMs);
    lastCvNs_ = nowNs;
    const float alpha = dtMs / kTauMs;
    const float targetF = static_cast<float>(target);
    const float diff = targetF - smoothedCode_;
    if (std::fabs(diff) <= 1.0f)
        smoothedCode_ = targetF;
    else
    {
        smoothedCode_ += alpha * diff;
        if (std::fabs(targetF - smoothedCode_) <= 1.0f)
            smoothedCode_ = targetF;
    }
    const unsigned code = static_cast<unsigned>(
        std::clamp<int>(static_cast<int>(std::lround(smoothedCode_)), io::kDacMin, io::kDacMax));
    if (lastCode_ == static_cast<int>(code))
        return;
    if (dacFd_ < 0 && (dacFd_ = ::open(dacPath_.c_str(), O_WRONLY | O_CLOEXEC)) < 0)
    {
        dacFailed_ = true;
        APP_LOG_WARN("afs", "hp cutoff: cannot open %s: %s", dacPath_.c_str(), std::strerror(errno));
        return;
    }
    const unsigned char bytes[2] = {static_cast<unsigned char>(code & 0xFF),
                                    static_cast<unsigned char>((code >> 8) & 0x0F)}; // lint-ok: the DAC word's 12-bit high nibble
    if (! io::dacWriteOk(::write(dacFd_, bytes, 2)))
    {
        if (++dacErrors_ >= kDacRetries)
        {
            dacFailed_ = true;
            APP_LOG_WARN("afs", "hp cutoff: %s keeps failing: %s", dacPath_.c_str(), std::strerror(errno));
        }
        return;
    }
    dacErrors_ = 0;
    lastCode_ = static_cast<int>(code);
}
} // namespace platform::imx6
