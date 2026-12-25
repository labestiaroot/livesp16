// Engine-side POD snapshot of active live modulation values for the focused rack/track and metered FX slot.
// Pure engine::mod types (zero viewmodel:: dependency); mirrored field-for-field by viewmodel::FocusedModSnapshot.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace engine::mod
{
enum class ModTickSlot : std::uint8_t
{
    Level = 0,
    Pan,
    SendA,
    SendB,
    Pitch,
    FilterCutoff,
    FilterReso,
    AmpAttack,
    AmpHold,
    AmpDecay,
    AmpSustain,
    AmpRelease,
    SampleStart,
    SampleEnd,
    Slice,
    StepProb,
    StepMute,
    AmpVelocity,
    Count
};
inline constexpr std::size_t kModTickTrackSlots = 17;
static_assert(static_cast<std::size_t>(ModTickSlot::StepMute) + 1u == kModTickTrackSlots);
static_assert(static_cast<std::size_t>(ModTickSlot::Count) <= 18u);

enum class RackModTickSlot : std::uint8_t
{
    Volume = 0,
    Pan,
    SendA,
    SendB,
    Count
};
static_assert(static_cast<std::size_t>(RackModTickSlot::Count) == 4u);

struct FocusedModFeed
{
    std::uint8_t rack = 0;       // focused rack 0..15
    std::uint8_t track = 0;      // focused track 0..15
    std::uint8_t valid = 0;      // 1 when snapshot populated
    std::uint8_t fxMask = 0;     // bits 0..5: knob 0..5 of currently metered FX slot has active modulation
    std::uint32_t trackMask = 0; // bit static_cast<unsigned>(ModTickSlot) = active modulation on focused track
    std::uint8_t rackMask = 0;   // bit static_cast<unsigned>(RackModTickSlot) = active modulation on focused rack bus
    std::uint8_t pad_ = 0;
    std::uint16_t fxSlot = 0xFFFFu; // logical FX slot 0..102 of currently metered FX, or 0xFFFF if none
    std::array<float, 18> trackVal01{};
    std::array<float, 4> rackVal01{};
    std::array<float, 6> fxVal01{};
};
static_assert(std::is_trivially_copyable_v<FocusedModFeed>);
static_assert(sizeof(FocusedModFeed) <= 128);
} // namespace engine::mod
