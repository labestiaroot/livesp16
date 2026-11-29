// What the engine knows of the device (plan §5.6): which logical outputs and inputs exist and whether there is an
// analog insert loop. The app builds it from hal::BoardProfile (same port order, checked there); the engine never
// sees physical channels.
#pragma once

#include <cstdint>

namespace engine
{
// Logical stereo outputs (hal::OutputPort order).
enum class OutPort : std::uint8_t
{
    Main,
    Out34,
    Out56,
    Out78,
    Phones,
    FilterSend,
    Count
};
constexpr int kPorts = static_cast<int>(OutPort::Count);

struct AudioTopology
{
    std::uint8_t outputs = 1u << static_cast<int>(OutPort::Main); // bit per OutPort present
    std::uint8_t inputs = 0;                                      // bit per hal::InputPort present
    bool analogLoop = false;
    bool invertAnalogReturn = false; // RED-01: unit's analog filter return arrives phase-inverted 180 deg

    constexpr bool has(OutPort p) const noexcept { return (outputs >> static_cast<int>(p) & 1u) != 0; }
};

constexpr std::uint8_t bit(OutPort p) noexcept { return static_cast<std::uint8_t>(1u << static_cast<int>(p)); }
} // namespace engine
