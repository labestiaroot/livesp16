// The touch strip's shared vocabulary (RIB-001…006, UI-157; ported from v1 core/util/ribbon/Ribbon): the four modes,
// the position laws of PITCH / REPEAT / USER and the 8-LED mask — constexpr, used by the engine (engine/mod/Ribbon),
// the controllers and the screens, so the sound, the LEDs and the screens agree. No state, no allocation.
#pragma once

#include "model/Project.h"

#include <array>
#include <cstdint>

namespace model::ribbon
{
enum class Mode : std::uint8_t
{
    Pitch,
    Repeat,
    User1,
    User2,
    Scratch
}; // MODE cycles Pitch..User2 in order (RIB-001), PITCH at start-up; Scratch via SHIFT+MODE
enum class RepeatZones : std::uint8_t
{
    Four = 0,
    Six = 1,
    Eight = 2
};
enum class RepeatPriority : std::uint8_t
{
    HeldFirst = 0,
    ModeOnly = 1
};
constexpr int kModes = 4;
constexpr int kUserSets = kRibbonUserSets, kUserItems = kRibbonItems; // USER1/USER2 × 8 items (RIB-004, M p.43)
constexpr int kPositions = 128;              // 0 bottom … 127 top
constexpr int kCentre = 64;                  // PITCH: no bend
constexpr int kLeds = 8;

constexpr Mode nextMode(Mode m) noexcept
{
    if (m == Mode::Scratch)
        return Mode::Pitch;
    return static_cast<Mode>((static_cast<int>(m) + 1) % kModes);
}
constexpr Mode nextMode(Mode m, bool includeScratch) noexcept
{
    if (! includeScratch)
        return nextMode(m);
    constexpr int kAllModes = 5;
    return static_cast<Mode>((static_cast<int>(m) + 1) % kAllModes);
}
constexpr const char* modeName(Mode m) noexcept
{
    switch (m)
    {
    case Mode::Pitch: return "PITCH";
    case Mode::Repeat: return "REPEAT";
    case Mode::User1: return "USER1";
    case Mode::User2: return "USER2";
    case Mode::Scratch: return "SCRATCH";
    }
    return "PITCH";
}
constexpr int clampPosition(int p) noexcept { return p < 0 ? 0 : (p > kPositions - 1 ? kPositions - 1 : p); }

// RIB-002: centre 64 = 0 cents, linear to topCents at 127 and to bottomCents at 0 (default +200 / −200).
constexpr float pitchCents(int position, int bottomCents, int topCents) noexcept
{
    const int p = clampPosition(position);
    return p >= kCentre ? static_cast<float>(topCents) * static_cast<float>(p - kCentre) / 63.0f
                        : static_cast<float>(bottomCents) * static_cast<float>(kCentre - p) / 64.0f;
}
// Incoming MIDI pitch bend (RIB-007): 14-bit value, 8192 = centre, onto the same range.
constexpr float bendCents(int value14, int bottomCents, int topCents) noexcept
{
    const int v = value14 < 0 ? 0 : (value14 > 16383 ? 16383 : value14);
    return v >= 8192 ? static_cast<float>(topCents) * static_cast<float>(v - 8192) / 8191.0f
                     : static_cast<float>(bottomCents) * static_cast<float>(8192 - v) / 8192.0f;
}

// RIB-003 / OQ-21: 4, 6 or 8 repeat zones from the bottom.
constexpr int repeatZone(int position, RepeatZones zones = RepeatZones::Four) noexcept
{
    const int p = clampPosition(position);
    switch (zones)
    {
    case RepeatZones::Six:
    {
        const int z = p * 6 / kPositions;
        return z > 5 ? 5 : z;
    }
    case RepeatZones::Eight:
    {
        const int z = p * 8 / kPositions;
        return z > 7 ? 7 : z;
    }
    case RepeatZones::Four:
    default:
        return p / 32;
    }
}
constexpr double repeatQuarters(int zone, RepeatZones zones = RepeatZones::Four) noexcept // the interval in quarter notes
{
    constexpr std::array<double, 4> kFour {1.0, 0.5, 0.25, 0.125};
    constexpr std::array<double, 6> kSix {1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125};
    constexpr std::array<double, 8> kEight {2.0, 1.0, 0.5, 1.0 / 3.0, 0.25, 1.0 / 6.0, 0.125, 0.0625};
    switch (zones)
    {
    case RepeatZones::Six:
        return kSix[static_cast<std::size_t>(zone <= 0 ? 0 : (zone >= 5 ? 5 : zone))];
    case RepeatZones::Eight:
        return kEight[static_cast<std::size_t>(zone <= 0 ? 0 : (zone >= 7 ? 7 : zone))];
    case RepeatZones::Four:
    default:
        return kFour[static_cast<std::size_t>(zone <= 0 ? 0 : (zone >= 3 ? 3 : zone))];
    }
}
constexpr const char* repeatName(int zone, RepeatZones zones = RepeatZones::Four) noexcept
{
    constexpr std::array<const char*, 4> kFour {"1/4", "1/8", "1/16", "1/32"};
    constexpr std::array<const char*, 6> kSix {"1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32"};
    constexpr std::array<const char*, 8> kEight {"1/2", "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/64"};
    switch (zones)
    {
    case RepeatZones::Six:
        return kSix[static_cast<std::size_t>(zone <= 0 ? 0 : (zone >= 5 ? 5 : zone))];
    case RepeatZones::Eight:
        return kEight[static_cast<std::size_t>(zone <= 0 ? 0 : (zone >= 7 ? 7 : zone))];
    case RepeatZones::Four:
    default:
        return kFour[static_cast<std::size_t>(zone <= 0 ? 0 : (zone >= 3 ? 3 : zone))];
    }
}

// RIB-004: an item maps the position linearly from BOTTOM VALUE (0) to TOP VALUE (127), normalised 0–1.
constexpr float userValue(int position, float bottom01, float top01) noexcept
{
    return bottom01 + (top01 - bottom01) * static_cast<float>(clampPosition(position)) / 127.0f;
}

// RIB-006 / UI-157: bit i = LED i (bottom → top). PITCH and USER light up to the touched segment (position / 16);
// REPEAT lights its rate zone (1 or 2 LEDs depending on RepeatZones). shown = touched, or HOLD keeps a value.
constexpr int ledSegment(int position) noexcept { return clampPosition(position) * kLeds / kPositions; }
constexpr std::uint8_t ledMask(Mode m, int position, bool shown, RepeatZones zones = RepeatZones::Four) noexcept
{
    if (! shown)
        return 0;
    if (m == Mode::Scratch)
        return static_cast<std::uint8_t>(1u << ledSegment(position));
    if (m == Mode::Repeat)
    {
        const int z = repeatZone(position, zones);
        switch (zones)
        {
        case RepeatZones::Six:
            return static_cast<std::uint8_t>(z <= 1 ? (1u << z) : z == 2 ? (3u << 2) : z == 3 ? (3u << 4) : (1u << (z + 2)));
        case RepeatZones::Eight:
            return static_cast<std::uint8_t>(1u << z);
        case RepeatZones::Four:
        default:
            return static_cast<std::uint8_t>(3u << (2 * z));
        }
    }
    return static_cast<std::uint8_t>((2u << ledSegment(position)) - 1u);
}

// Where PITCH and USER act (our preference ribbon.applyTo, RIB-002): the held pads' tracks (the reference), the
// selected track or every track. REPEAT always repeats the held pads.
enum class ApplyTo : std::uint8_t
{
    HeldPads,
    SelectedTrack,
    AllTracks
};
} // namespace model::ribbon
