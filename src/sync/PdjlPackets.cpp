#include "sync/PdjlPackets.h"

#include <cstring>

namespace pdjl
{
namespace
{
struct Reader
{
    std::span<const std::byte> d;
    std::uint8_t u8(std::size_t at) const noexcept { return static_cast<std::uint8_t>(d[at]); }
    std::uint16_t u16(std::size_t at) const noexcept { return static_cast<std::uint16_t>(u8(at) << 8 | u8(at + 1)); }
    std::uint32_t u32(std::size_t at) const noexcept
    {
        return static_cast<std::uint32_t>(u8(at)) << 24 | static_cast<std::uint32_t>(u8(at + 1)) << 16 |
               static_cast<std::uint32_t>(u8(at + 2)) << 8 | u8(at + 3);
    }
    void name(std::size_t at, Packet& p) const noexcept
    {
        for (std::size_t i = 0; i + 1 < p.name.size(); ++i)
            p.name[i] = static_cast<char>(u8(at + i));
    }
};

constexpr std::uint8_t kKindKeepAlive = 0x06, kKindBeat = 0x28, kKindCdjStatus = 0x0a, kKindMixerStatus = 0x29;
constexpr std::size_t kKind = 0x0a;
} // namespace

std::string_view Packet::deviceName() const noexcept
{
    return {name.data(), ::strnlen(name.data(), name.size())};
}

Packet parse(std::span<const std::byte> datagram, std::uint16_t port) noexcept
{
    Packet p;
    // Malformed/truncated/oversized: reject clearly invalid datagrams before any field read.
    constexpr std::size_t kMaxDatagram = 1500;
    if (datagram.size() <= kKind || datagram.size() > kMaxDatagram)
        return p;
    for (std::size_t i = 0; i < kMagic.size(); ++i)
        if (static_cast<std::uint8_t>(datagram[i]) != kMagic[i])
            return p;
    const Reader r {datagram};
    const std::uint8_t kind = r.u8(kKind);
    const std::size_t size = datagram.size();
    // Per-kind minimum sizes cover the highest field offset read (incl. 0x5c Beat, 0xa6 CDJ Status, 0x37 Mixer).
    if (port == kPortAnnounce && kind == kKindKeepAlive && size >= 0x36)
    {
        p.kind = PacketKind::KeepAlive;
        r.name(0x0c, p);
        p.device = r.u8(0x24);
        for (std::size_t i = 0; i < p.mac.size(); ++i)
            p.mac[i] = r.u8(0x26 + i);
        for (std::size_t i = 0; i < p.ip.size(); ++i)
            p.ip[i] = r.u8(0x2c + i);
    }
    else if (port == kPortBeat && kind == kKindBeat && size >= 0x60) // highest read: 0x5c (beatInBar)
    {
        p.kind = PacketKind::Beat;
        r.name(0x0b, p);
        p.device = r.u8(0x21);
        p.nextBeatMs = r.u32(0x24);
        p.nextBarMs = r.u32(0x2c);
        p.pitch = r.u32(0x54);
        p.bpm100 = r.u16(0x5a);
        p.beatInBar = static_cast<int>(r.u8(0x5c));
    }
    else if (port == kPortStatus && kind == kKindCdjStatus && size >= 0xd4) // highest read: 0xa6 (beatInBar)
    {
        p.kind = PacketKind::CdjStatus;
        r.name(0x0b, p);
        p.device = r.u8(0x21);
        p.flags = r.u8(0x89);
        p.pitch = r.u32(0x8c);
        p.bpm100 = r.u16(0x92);
        p.beatNumber = r.u32(0xa0);
        p.beatInBar = static_cast<int>(r.u8(0xa6));
    }
    else if (port == kPortStatus && kind == kKindMixerStatus && size >= 0x38) // highest read: 0x37 (beatInBar)
    {
        p.kind = PacketKind::MixerStatus;
        r.name(0x0b, p);
        p.device = r.u8(0x21);
        p.flags = r.u8(0x27);
        p.pitch = r.u32(0x28);
        p.bpm100 = r.u16(0x2e);
        p.beatInBar = static_cast<int>(r.u8(0x37));
    }

    // beatInBar is 1..4 on wire (0 = unknown). Clamp anything malformed.
    if (p.beatInBar < 0 || p.beatInBar > 4)
        p.beatInBar = 0;

    // BPM/pitch finite/range sanity: never leak NaN/Inf/absurd tempo downstream.
    if (p.bpm100 != kNoBpm)
    {
        const double pitchRatio = static_cast<double>(p.pitch) / static_cast<double>(kPitchNormal);
        const double bpm = (static_cast<double>(p.bpm100) / 100.0) * pitchRatio;
        if (p.pitch == 0 || !std::isfinite(pitchRatio) || !std::isfinite(bpm) || bpm <= 0.0 || bpm > 500.0)
        {
            p.bpm100 = kNoBpm;
            p.pitch = kPitchNormal;
        }
    }
    return p;
}
} // namespace pdjl
