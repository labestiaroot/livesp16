// PRO DJ LINK packets (plan §9.3; A p.71–73). Parsing only: bytes in, plain structs out; no allocation. The module is
// sync/, its namespace pdjl (`sync` is a POSIX function).
//
// Layout from the public Deep Symmetry "dysentery" analysis of the protocol (field offsets below; every packet starts
// with the 10-byte magic "Qspt1WmJOL", byte 0x0a is the packet kind). To be confirmed against real CDJ / XDJ / DJM
// hardware (HIL, §17) — the offsets are the only protocol facts in this file:
//
//   port 50000  keep-alive  kind 0x06   name 0x0c (20), device number 0x24, MAC 0x26 (6), IP 0x2c (4); ≥ 0x36 bytes
//   port 50001  beat        kind 0x28   name 0x0b (20), device number 0x21, next beat / 2nd beat / next bar in ms at
//                                       0x24 / 0x28 / 0x2c (u32), pitch 0x54 (u32, 0x100000 = ±0 %), BPM × 100 0x5a
//                                       (u16), beat in bar 0x5c (1–4); ≥ 0x60 bytes
//   port 50002  CDJ status  kind 0x0a   name 0x0b, device number 0x21, flags 0x89 (0x40 playing, 0x20 master, 0x10
//                                       synced, 0x08 on air), pitch 0x8c (u32), BPM × 100 0x92 (u16), beat number 0xa0
//                                       (u32), beat in bar 0xa6; ≥ 0xd4 bytes
//               mixer status kind 0x29  name 0x0b, device number 0x21, flags 0x27 (0x20 master), pitch 0x28 (u32),
//                                       BPM × 100 0x2e (u16), beat in bar 0x37; ≥ 0x38 bytes
//
// All multi-byte fields are big-endian. A BPM of 0xffff means "no track loaded".
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace pdjl
{
inline constexpr std::array<std::uint8_t, 10> kMagic {0x51, 0x73, 0x70, 0x74, 0x31, 0x57, 0x6d, 0x4a, 0x4f, 0x4c};
inline constexpr std::uint16_t kPortAnnounce = 50000, kPortBeat = 50001, kPortStatus = 50002;
inline constexpr std::uint32_t kPitchNormal = 0x100000;
inline constexpr std::uint16_t kNoBpm = 0xffff;

enum class PacketKind : std::uint8_t { None, KeepAlive, Beat, CdjStatus, MixerStatus };

namespace flags
{
inline constexpr std::uint8_t kPlaying = 0x40, kMaster = 0x20, kSynced = 0x10, kOnAir = 0x08;
}

struct Packet
{
    PacketKind kind = PacketKind::None;
    int device = 0;                     // device (player) number: players 1–4 (6 on newer gear), mixer 33
    std::array<char, 21> name {};       // NUL-terminated device name ("CDJ-2000NXS2")
    std::array<std::uint8_t, 6> mac {}; // keep-alive
    std::array<std::uint8_t, 4> ip {};  // keep-alive
    std::uint8_t flags = 0;             // status
    std::uint32_t pitch = kPitchNormal; // beat, status
    std::uint16_t bpm100 = kNoBpm;      // beat, status: the track's BPM × 100 (pitch not applied)
    int beatInBar = 0;                  // beat, status: 1–4 (0 = unknown)
    std::uint32_t beatNumber = 0;       // CDJ status
    std::uint32_t nextBeatMs = 0, nextBarMs = 0; // beat

    std::string_view deviceName() const noexcept;
    bool master() const noexcept { return (flags & flags::kMaster) != 0; }
    bool playing() const noexcept { return (flags & flags::kPlaying) != 0; }
    // BPM with the pitch applied (0 = no track / invalid).
    double effectiveBpm() const noexcept
    {
        if (bpm100 == kNoBpm)
            return 0.0;
        const double p = static_cast<double>(pitch) / static_cast<double>(kPitchNormal);
        const double bpm = (static_cast<double>(bpm100) / 100.0) * p;
        // Finite/range sanity: no NaN/Inf or absurd tempo can escape parsing/follower logic.
        if (!std::isfinite(bpm) || bpm <= 0.0 || bpm > 500.0)
            return 0.0;
        return bpm;
    }
};

// Parses one datagram received on `port`; Packet::kind None = not a packet we follow (or malformed).
Packet parse(std::span<const std::byte> datagram, std::uint16_t port) noexcept;
} // namespace pdjl
