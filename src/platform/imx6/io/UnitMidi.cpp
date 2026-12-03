// The unit's MIDI hardware helpers (see UnitMidi.h).
#include "platform/imx6/io/UnitMidi.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cerrno>

static_assert(S_IFMT == 0170000u && S_IFCHR == 0020000u, "POSIX st_mode char-device mask mismatch");

namespace platform::imx6::io
{
UnitPort classifyMidiCard(std::string_view id, std::string_view name) noexcept
{
    if (id == "snddinmidi" || name == "snd-din-midi")
        return UnitPort::Din;
    if (id == "gmidi" || name == "g_midi")
        return UnitPort::Usb;
    return UnitPort::None;
}

int dinRealtimeCode(std::uint8_t status) noexcept
{
    switch (status)
    {
    case 0xF8: return 0; // timing clock
    case 0xFA: return 1; // start
    case 0xFB: return 2; // continue
    case 0xFC: return 3; // stop
    case 0xFE: return 4; // active sensing
    case 0xFF: return 5; // system reset
    default: return -1;
    }
}

bool verifyDinMidiFd(int fd) noexcept
{
    if (fd < 0)
        return false;
    struct stat st {};
    if (::fstat(fd, &st) != 0)
        return false;
    return isDinMidiCharDevice(static_cast<unsigned>(st.st_mode), static_cast<unsigned>(major(st.st_rdev)),
                               static_cast<unsigned>(minor(st.st_rdev)));
}

int dinIoctlSubmit(int fd, std::uint32_t* code) noexcept
{
    if (! verifyDinMidiFd(fd))
    {
        errno = ENODEV;
        return -1;
    }
    return ::ioctl(fd, kDinRealtimeIoctl, code);
}

QueueResult queueDinRealtime(int fd, int code, QueueSubmit submit) noexcept
{
    if (submit == nullptr)
    {
        errno = EINVAL;
        return QueueResult::Disable;
    }
    auto request = static_cast<std::uint32_t>(code);
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        if (submit(fd, &request) == 0)
            return QueueResult::Queued;
        const int e = errno;
        if (e == EINTR)
            continue;
        if (e == EAGAIN || e == EWOULDBLOCK || e == EBUSY || e == ENOBUFS)
            return QueueResult::RawThisTime;
        return QueueResult::Disable;
    }
    return QueueResult::RawThisTime;
}

QueueResult queueDinRealtimeVerified(int fd, int code, QueueSubmit submit, FdVerify verify) noexcept
{
    if (verify != nullptr && ! verify(fd))
    {
        errno = ENODEV;
        return QueueResult::Disable;
    }
    return queueDinRealtime(fd, code, submit);
}

bool setDinHardwareThru(bool on, const char* path) noexcept
{
    const int fd = ::open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const char c = on ? '1' : '0';
    const bool ok = ::write(fd, &c, 1) == 1;
    ::close(fd);
    return ok;
}
} // namespace platform::imx6::io
