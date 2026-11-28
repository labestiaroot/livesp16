#include "platform/imx6/panel/AnalogBoard.h"

#include "ProjectIdentity.h"

#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace platform::imx6::panel
{
namespace
{
constexpr const char* kGpioDevice = "/dev/gpiodrv";
constexpr const char* kDacDevice = "/dev/dac_spi4.0";

void analogLog(const char* what, const char* device, int err) noexcept
{
    std::printf("[sp16-mod] %s ANALOG %s %s%s%s\n", identity::envPrefix, what, device, err != 0 ? ": " : "",
                err != 0 ? std::strerror(err) : "");
    std::fflush(stdout);
}
double monotonicMs() noexcept
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) * 1000.0 + static_cast<double>(ts.tv_nsec) * 1.0e-6;
}
} // namespace

AnalogBoard::~AnalogBoard()
{
    if (gpioFd_ >= 0)
        ::close(gpioFd_);
    if (dacFd_ >= 0)
        ::close(dacFd_);
}

unsigned AnalogBoard::dacCode(int value1023, DacCurveMode mode) noexcept
{
    const int clamped = std::clamp(value1023, 0, 1023);
    if (mode == DacCurveMode::ExponentialLut)
    {
        if (clamped <= 56)
            return static_cast<unsigned>(kDacMin);
        const double ratio = static_cast<double>(clamped - 56) / static_cast<double>(1023 - 56);
        const double scaled = static_cast<double>(kDacMin) * std::pow(static_cast<double>(kDacMax) / kDacMin, ratio);
        const int code = static_cast<int>(std::lround(scaled));
        return static_cast<unsigned>(std::clamp(code, kDacMin, kDacMax));
    }
    const double x = static_cast<double>(clamped) / 1023.0;
    const auto code = static_cast<int>(kDacMin + (kDacMax - kDacMin) * x * x * x + 0.5);
    return static_cast<unsigned>(std::clamp(code, kDacMin, kDacMax));
}

int AnalogBoard::shadowPin(int line) const noexcept
{
    for (std::size_t i = 0; i < kWriteOnlyPins.size(); ++i)
        if (kWriteOnlyPins[i] == line)
            return shadowPins_[i].load(std::memory_order_relaxed);
    return -1;
}

bool AnalogBoard::writeLine(int line, unsigned char level, const char* what) noexcept
{
    // H-05: /dev/gpiodrv is strictly O_WRONLY | O_CLOEXEC with userspace RAM shadowing.
    if (gpioFd_ < 0)
    {
        gpioFd_ = ::open(kGpioDevice, O_WRONLY | O_CLOEXEC);
        if (gpioFd_ < 0)
        {
            gpioFailed_ = true;
            analogLog("gpio FAILED open", kGpioDevice, errno);
            return false;
        }
    }
    if (::lseek(gpioFd_, line, SEEK_SET) != line || ::write(gpioFd_, &level, 1) != 1)
    {
        gpioFailed_ = true;
        analogLog(what, kGpioDevice, errno);
        return false;
    }
    for (std::size_t i = 0; i < kWriteOnlyPins.size(); ++i)
        if (kWriteOnlyPins[i] == line)
            shadowPins_[i].store(static_cast<std::int8_t>(level != 0 ? 1 : 0), std::memory_order_relaxed);
    return true;
}

void AnalogBoard::setFilterIn(bool in) noexcept
{
    if (! enabled_.load(std::memory_order_relaxed) || gpioFailed_ || lastIn_ == static_cast<int>(in))
        return;
    if (! limitDone_ && limit_.load(std::memory_order_relaxed))
    {
        if (! writeLine(kLimitLine, 1, "limiter FAILED write"))
            return;
        analogLog("limiter ON (GPIO5_IO06 = 1)", kGpioDevice, 0);
    }
    limitDone_ = true;
    if (! writeLine(kSelectLine, selectLevel(in), "filter-select FAILED write"))
        return;
    std::printf("[sp16-mod] %s ANALOG filter-select %s (GPIO5_IO05 = %d)\n", identity::envPrefix,
                in ? "FILTER" : "THRU", selectLevel(in));
    std::fflush(stdout);
    lastIn_ = in ? 1 : 0;
}

void AnalogBoard::setHpCutoff(int value1023) noexcept
{
    if (! enabled_.load(std::memory_order_relaxed) || dacFailed_)
        return;
    const float target = static_cast<float>(dacCode(value1023, curveMode_.load(std::memory_order_relaxed)));
    const double nowMs = monotonicMs();
    if (lastCode_ < 0)
    {
        smoothedCode_ = target;
    }
    else
    {
        const float dtMs = lastCutoffMs_ >= 0.0
                               ? std::clamp(static_cast<float>(nowMs - lastCutoffMs_), kMinStepMs, kSlewTauMs)
                               : kMinStepMs;
        const float alpha = std::clamp(dtMs / kSlewTauMs, kMinStepMs / kSlewTauMs, 1.0f);
        smoothedCode_ += alpha * (target - smoothedCode_);
        if (std::fabs(target - smoothedCode_) < 0.5f)
            smoothedCode_ = target;
    }
    lastCutoffMs_ = nowMs;
    const unsigned code =
        static_cast<unsigned>(std::clamp(static_cast<int>(std::lround(smoothedCode_)), kDacMin, kDacMax));
    if (lastCode_ == static_cast<int>(code))
        return;
    if (dacFd_ < 0)
    {
        dacFd_ = ::open(kDacDevice, O_WRONLY | O_CLOEXEC);
        if (dacFd_ < 0)
        {
            dacFailed_ = true;
            analogLog("hp-cutoff FAILED open", kDacDevice, errno);
            return;
        }
    }
    const unsigned char bytes[2] = {static_cast<unsigned char>(code & 0xFF),
                                    static_cast<unsigned char>((code >> 8) & 0x0F)};
    if (! dacWriteOk(::write(dacFd_, bytes, 2)))
    {
        // A transient error (EINTR, EAGAIN) is retried at the next change or frame (lastCode_ stays); a device that
        // keeps failing is given up after kDacRetries attempts, logged once.
        const int err = errno;
        if (dacErrors_++ == 0)
            analogLog("hp-cutoff write error (retrying)", kDacDevice, err);
        if (dacErrors_ >= kDacRetries)
        {
            dacFailed_ = true;
            analogLog("hp-cutoff FAILED write", kDacDevice, err);
        }
        return;
    }
    dacErrors_ = 0;
    if (lastCode_ < 0)
        analogLog("hp-cutoff ok (12-bit code 4…3276 per HP CUTOFF change)", kDacDevice, 0);
    lastCode_ = static_cast<int>(code);
}
} // namespace platform::imx6::panel
