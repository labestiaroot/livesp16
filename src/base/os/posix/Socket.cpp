#include "base/os/Socket.h"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__linux__)
 #include <netpacket/packet.h>
#endif

namespace base::os
{
namespace
{
Ipv4 fromSockaddr(const sockaddr* sa) noexcept
{
    Ipv4 ip;
    if (sa != nullptr && sa->sa_family == AF_INET)
    {
        sockaddr_in in {}; // copied: sockaddr is less aligned than sockaddr_in on ARM
        std::memcpy(&in, sa, sizeof in);
        std::memcpy(ip.octets.data(), &in.sin_addr.s_addr, 4);
    }
    return ip;
}

sockaddr_in toSockaddr(Ipv4 ip, std::uint16_t port) noexcept
{
    sockaddr_in in {};
    in.sin_family = AF_INET;
    in.sin_port = htons(port);
    std::memcpy(&in.sin_addr.s_addr, ip.octets.data(), 4);
    return in;
}
} // namespace

std::string Ipv4::text() const
{
    return std::to_string(octets[0]) + "." + std::to_string(octets[1]) + "." + std::to_string(octets[2]) + "."
         + std::to_string(octets[3]);
}

std::vector<NetInterface> networkInterfaces()
{
    std::vector<NetInterface> out;
    ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0)
        return out;
    auto find = [&](const char* name) -> NetInterface& {
        for (auto& i : out)
            if (i.name == name)
                return i;
        out.push_back({});
        out.back().name = name;
        return out.back();
    };
    for (ifaddrs* a = list; a != nullptr; a = a->ifa_next)
    {
        if (a->ifa_addr == nullptr)
            continue;
        NetInterface& ni = find(a->ifa_name);
        ni.up = (a->ifa_flags & IFF_UP) != 0;
        ni.loopback = (a->ifa_flags & IFF_LOOPBACK) != 0;
        if (a->ifa_addr->sa_family == AF_INET)
        {
            const Ipv4 addr = fromSockaddr(a->ifa_addr);
            if (ni.address == Ipv4::any() || (ni.loopback && addr == Ipv4::loopback()))
            {
                ni.address = addr;
                ni.netmask = fromSockaddr(a->ifa_netmask);
                ni.broadcastAddress =
                    (a->ifa_flags & IFF_BROADCAST) != 0 ? fromSockaddr(a->ifa_broadaddr) : Ipv4::any();
            }
        }
#if defined(__linux__)
        else if (a->ifa_addr->sa_family == AF_PACKET)
        {
            sockaddr_ll ll {};
            std::memcpy(&ll, a->ifa_addr, sizeof ll);
            if (ll.sll_halen == 6)
                std::memcpy(ni.mac.data(), ll.sll_addr, 6);
        }
#endif
    }
    ::freeifaddrs(list);
    return out;
}

Result<UdpSocket> UdpSocket::bind(Ipv4 address, std::uint16_t port, bool reuse)
{
    const int fd = ::socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return Result<UdpSocket>::failure("Could not open the network", std::strerror(errno));
    const int one = 1;
    if (reuse)
        ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    ::setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
    const sockaddr_in in = toSockaddr(address, port);
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&in), sizeof in) != 0)
    {
        const int e = errno;
        ::close(fd);
        return Result<UdpSocket>::failure("Could not open the network port",
                                          address.text() + ":" + std::to_string(port) + ": " + std::strerror(e));
    }
    UdpSocket s;
    s.handle_ = fd;
    return s;
}

UdpSocket::~UdpSocket()
{
    if (handle_ >= 0)
        ::close(handle_);
}

UdpSocket::UdpSocket(UdpSocket&& o) noexcept : handle_(o.handle_) { o.handle_ = -1; }

UdpSocket& UdpSocket::operator= (UdpSocket&& o) noexcept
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

std::uint16_t UdpSocket::localPort() const noexcept
{
    sockaddr_in in {};
    socklen_t len = sizeof in;
    if (handle_ < 0 || ::getsockname(handle_, reinterpret_cast<sockaddr*>(&in), &len) != 0)
        return 0;
    return ntohs(in.sin_port);
}

bool UdpSocket::sendTo(Ipv4 to, std::uint16_t port, std::span<const std::byte> payload) noexcept
{
    const sockaddr_in in = toSockaddr(to, port);
    return ::sendto(handle_, payload.data(), payload.size(), MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&in),
                    sizeof in)
        == static_cast<ssize_t>(payload.size());
}

bool UdpSocket::receive(std::span<std::byte> buffer, Datagram& info) noexcept
{
    sockaddr_in in {};
    socklen_t len = sizeof in;
    const ssize_t n = ::recvfrom(handle_, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&in), &len);
    if (n < 0)
        return false;
    info.from = fromSockaddr(reinterpret_cast<const sockaddr*>(&in));
    info.fromPort = ntohs(in.sin_port);
    info.size = static_cast<std::size_t>(n);
    return true;
}
} // namespace base::os
