// The SPI input drivers' descriptor (see SpiDevice.h).
#include "platform/imx6/io/SpiDevice.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace platform::imx6::io
{
int systemIoctl(int fd, unsigned long request, void* arg) noexcept { return ::ioctl(fd, request, arg); }

void SpiDevice::timer(bool on) noexcept
{
    std::uint8_t v = on ? 1 : 0;
    (void) ioctl_(fd_, kReqSetTimer, &v);
}

bool SpiDevice::step(const SpiStep& s, std::string& error) noexcept
{
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        std::uint8_t u8 = static_cast<std::uint8_t>(s.value);
        std::uint16_t u16 = static_cast<std::uint16_t>(s.value);
        std::uint32_t u32 = s.value;
        void* arg = s.size == 1 ? static_cast<void*>(&u8) : s.size == 2 ? static_cast<void*>(&u16) : &u32;
        if (ioctl_(fd_, s.request, arg) == 0)
            return true;
        const int err = errno;
        if (err == EBUSY && attempt == 0)
        {
            timer(false); // another process (or the stock app's leftover) switched it on: off, once more
            continue;
        }
        char text[160];
        std::snprintf(text, sizeof text, "%s: %s (0x%08lx) failed: %s", name_.c_str(), s.name, s.request,
                      std::strerror(err));
        error = text;
        return false;
    }
    return false;
}

base::Result<void> SpiDevice::open(std::span<const SpiStep> steps)
{
    close();
    if (adopted_ >= 0)
    {
        fd_ = adopted_;
        adopted_ = -1;
    }
    else
        fd_ = ::open(path_.c_str(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0)
        return base::Result<void>::failure("The " + name_ + " is not available", path_ + ": " + std::strerror(errno));
    timer(false); // first: the driver refuses bits/bytes while it runs
    std::string error;
    for (const auto& s : steps)
        if (! step(s, error))
        {
            close();
            return base::Result<void>::failure("The " + name_ + " cannot be configured", error);
        }
    std::uint8_t on = 1;
    if (ioctl_(fd_, kReqSetTimer, &on) != 0)
    {
        const int err = errno;
        close();
        return base::Result<void>::failure("The " + name_ + " cannot be started",
                                           name_ + ": timer on failed: " + std::strerror(err));
    }
    return {};
}

void SpiDevice::close() noexcept
{
    if (fd_ < 0)
        return;
    timer(false); // leave the device idle for whoever opens it next
    ::close(fd_);
    fd_ = -1;
}

int SpiDevice::read(std::uint8_t* buffer, int bytes) noexcept
{
    if (fd_ < 0 || buffer == nullptr || bytes <= 0)
        return -1;
    const auto n = ::read(fd_, buffer, static_cast<std::size_t>(bytes));
    if (n >= 0)
        return static_cast<int>(n);
    return errno == EAGAIN || errno == EINTR ? 0 : -1;
}

bool SpiDevice::transmit(const std::uint8_t* frame, int bytes) noexcept
{
    SpiTransfer t {0, 0, 0, 1, static_cast<std::uint32_t>(bytes), reinterpret_cast<std::uintptr_t>(frame)};
    return ioctl_(fd_, kReqTransfer, &t) == 0;
}
} // namespace platform::imx6::io
