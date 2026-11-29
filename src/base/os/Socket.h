// Minimal UDP networking for PRO DJ LINK (UDP 50000–50002, broadcast) and network interface facts.
#pragma once

#include "base/Result.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace base::os
{
struct Ipv4
{
    std::array<std::uint8_t, 4> octets {};
    std::string text() const;
    static Ipv4 any() noexcept { return {}; }
    static Ipv4 loopback() noexcept { return {{127, 0, 0, 1}}; }
    static Ipv4 broadcast() noexcept { return {{255, 255, 255, 255}}; }
    bool operator== (const Ipv4&) const noexcept = default;
};

struct NetInterface
{
    std::string name;                     // "eth0"
    Ipv4 address;
    Ipv4 netmask;
    Ipv4 broadcastAddress;
    std::array<std::uint8_t, 6> mac {};
    bool up = false;
    bool loopback = false;
};

std::vector<NetInterface> networkInterfaces();

struct Datagram
{
    Ipv4 from;
    std::uint16_t fromPort = 0;
    std::size_t size = 0;
};

class UdpSocket
{
public:
    UdpSocket() noexcept = default;
    ~UdpSocket();
    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator= (const UdpSocket&) = delete;
    UdpSocket(UdpSocket&& o) noexcept;
    UdpSocket& operator= (UdpSocket&& o) noexcept;

    // Binds to `port` on `address` (any = every interface), port 0 = any free port. Broadcast send/receive enabled.
    static Result<UdpSocket> bind(Ipv4 address, std::uint16_t port, bool reuse = true);

    bool valid() const noexcept { return handle_ >= 0; }
    std::uint16_t localPort() const noexcept;
    bool sendTo(Ipv4 to, std::uint16_t port, std::span<const std::byte> payload) noexcept;
    // Non-blocking receive: false when nothing is waiting. Use a Poller to wait.
    bool receive(std::span<std::byte> buffer, Datagram& info) noexcept;
    int nativeHandle() const noexcept { return handle_; }

private:
    int handle_ = -1;
};
} // namespace base::os
