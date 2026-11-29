// What the hardware looks like to the engine and the GUI (plan §5.6, §13, decision D6): logical output and input
// ports, whether there is an analog loop. Board profiles are constexpr data (platform/imx6/boards/*.h); the Linux
// desktop builds one at run time from the chosen device's channels.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace hal
{
// Logical stereo outputs of the instrument (A: OUTPUT ASSIGN; FILTER SEND = the analog loop's send).
enum class OutputPort : std::uint8_t
{
    Main,
    Out34,
    Out56,
    Out78,
    Phones,
    FilterSend,
    Count
};

inline constexpr std::array<std::string_view, static_cast<std::size_t>(OutputPort::Count)> kOutputPortNames {
    "MAIN", "OUT 3-4", "OUT 5-6", "OUT 7-8", "PHONES", "FILTER SEND"};

enum class InputPort : std::uint8_t
{
    LineIn,
    FilterReturn,
    Count
};

struct BoardProfile
{
    std::string_view id;          // "sp16", "djs1000", "desktop"
    std::string_view name;
    std::uint32_t outputs = 0;    // bit per OutputPort present
    std::uint32_t inputs = 0;     // bit per InputPort present
    bool analogLoop = false;
    int displayWidth = 800, displayHeight = 480;

    constexpr bool has(OutputPort p) const noexcept { return (outputs >> static_cast<int>(p) & 1u) != 0; }
    constexpr bool has(InputPort p) const noexcept { return (inputs >> static_cast<int>(p) & 1u) != 0; }
};

constexpr std::uint32_t bit(OutputPort p) noexcept { return 1u << static_cast<int>(p); }
constexpr std::uint32_t bit(InputPort p) noexcept { return 1u << static_cast<int>(p); }
} // namespace hal
