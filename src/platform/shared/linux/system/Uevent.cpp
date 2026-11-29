#include "platform/shared/linux/system/Uevent.h"

#include <linux/netlink.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace platform::shared::linux_sys
{
std::optional<Uevent> parseUevent(std::span<const char> message)
{
    const std::string_view all(message.data(), message.size());
    const auto headerEnd = all.find('\0');
    const std::string_view header = all.substr(0, headerEnd);
    const auto at = header.find('@');
    if (at == std::string_view::npos || at == 0 || header.starts_with("libudev"))
        return std::nullopt;
    Uevent e;
    e.action = std::string(header.substr(0, at));
    e.devpath = std::string(header.substr(at + 1));
    for (auto pos = headerEnd; pos != std::string_view::npos && pos + 1 < all.size();)
    {
        const auto start = pos + 1;
        pos = all.find('\0', start);
        const auto field = all.substr(start, pos == std::string_view::npos ? std::string_view::npos : pos - start);
        const auto eq = field.find('=');
        if (eq == std::string_view::npos || eq == 0)
            continue;
        e.vars.emplace(std::string(field.substr(0, eq)), std::string(field.substr(eq + 1)));
    }
    if (const auto s = e.var("SUBSYSTEM"); ! s.empty())
        e.subsystem = std::string(s);
    if (const auto a = e.var("ACTION"); ! a.empty())
        e.action = std::string(a);
    return e;
}

UeventListener::~UeventListener()
{
    if (handle_ >= 0)
        ::close(handle_);
}

UeventListener::UeventListener(UeventListener&& o) noexcept : handle_(o.handle_) { o.handle_ = -1; }

UeventListener& UeventListener::operator= (UeventListener&& o) noexcept
{
    if (this != &o)
    {
        if (handle_ >= 0)
            ::close(handle_);
        handle_ = o.handle_;
        o.handle_ = -1;
    }
    return *this;
}

base::Result<UeventListener> UeventListener::open()
{
    const int fd = ::socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    if (fd < 0)
        return base::Result<UeventListener>::failure("Hot-plug events are not available", std::strerror(errno));
    sockaddr_nl addr {};
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = 1; // the kernel's group (udev re-broadcasts on 2)
    sockaddr local {};
    std::memcpy(&local, &addr, sizeof addr < sizeof local ? sizeof addr : sizeof local);
    if (::bind(fd, &local, sizeof addr) != 0)
    {
        const int error = errno;
        ::close(fd);
        return base::Result<UeventListener>::failure("Hot-plug events are not available", std::strerror(error));
    }
    return UeventListener(fd);
}

std::optional<Uevent> UeventListener::next()
{
    if (handle_ < 0)
        return std::nullopt;
    char buffer[8192];
    for (;;)
    {
        sockaddr_nl from {};
        iovec iov {buffer, sizeof buffer};
        msghdr msg {};
        msg.msg_name = &from;
        msg.msg_namelen = sizeof from;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        const ssize_t n = ::recvmsg(handle_, &msg, 0);
        if (n < 0)
        {
            if (errno == EINTR)
                continue;
            return std::nullopt; // EAGAIN: nothing waiting (ENOBUFS: events were lost; the owner re-lists anyway)
        }
        if (from.nl_pid != 0 || (msg.msg_flags & MSG_TRUNC) != 0)
            continue; // not from the kernel, or cut
        if (auto e = parseUevent({buffer, static_cast<std::size_t>(n)}))
            return e;
    }
}

HotplugWatch::HotplugWatch(std::initializer_list<std::string_view> subsystems)
{
    if (auto l = UeventListener::open())
        listener_ = std::move(l.value());
    subsystems_ = ",";
    for (auto s : subsystems)
        (subsystems_ += s) += ',';
}

std::uint64_t HotplugWatch::count()
{
    while (auto e = listener_.next())
        if (subsystems_.find("," + e->subsystem + ",") != std::string::npos)
            ++count_;
    return count_;
}
} // namespace platform::shared::linux_sys
