// Pure audio -> UI snapshot structs shared between app and gui (zero gui/app dependencies).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

namespace viewmodel
{
inline constexpr std::string_view kSystemInfoView = "system.info";
inline constexpr std::string_view kFxTelemetryView = "fx.telemetry";
inline constexpr std::string_view kSurfaceStateView = "surface.state";
inline constexpr std::string_view kFocusedModView = "mod.focused";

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

struct FocusedModSnapshot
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

    [[nodiscard]] constexpr bool trackActive(ModTickSlot slot) const noexcept
    {
        const auto idx = static_cast<unsigned>(slot);
        return valid != 0 && idx < trackVal01.size() && ((trackMask >> idx) & 1u) != 0u;
    }
    [[nodiscard]] constexpr float trackValue(ModTickSlot slot) const noexcept
    {
        const auto idx = static_cast<std::size_t>(slot);
        return idx < trackVal01.size() ? trackVal01[idx] : 0.0f;
    }
    [[nodiscard]] constexpr bool rackActive(RackModTickSlot slot) const noexcept
    {
        const auto idx = static_cast<unsigned>(slot);
        return valid != 0 && idx < rackVal01.size() && ((rackMask >> idx) & 1u) != 0u;
    }
    [[nodiscard]] constexpr float rackValue(RackModTickSlot slot) const noexcept
    {
        const auto idx = static_cast<std::size_t>(slot);
        return idx < rackVal01.size() ? rackVal01[idx] : 0.0f;
    }
    [[nodiscard]] constexpr bool fxKnobActive(int knob) const noexcept
    {
        return valid != 0 && knob >= 0 && knob < static_cast<int>(fxVal01.size()) &&
               ((fxMask >> static_cast<unsigned>(knob)) & 1u) != 0u;
    }
    [[nodiscard]] constexpr float fxKnobValue(int knob) const noexcept
    {
        return (knob >= 0 && knob < static_cast<int>(fxVal01.size())) ? fxVal01[static_cast<std::size_t>(knob)] : 0.0f;
    }
};
static_assert(std::is_trivially_copyable_v<FocusedModSnapshot>);
static_assert(sizeof(FocusedModSnapshot) <= 128);

struct HardwareSurfaceState
{
    std::uint8_t padMode = 0;        // 0=Play, 1=Track, 2=Mute, 3=Slice, 4=Scale
    std::uint8_t heldPadMode = 0;    // 0..4, valid when modeHoldActive == 1
    std::uint8_t modeHoldActive = 0; // 0/1
    std::uint8_t stripMode = 0;      // 0=Pitch, 1=Repeat, 2=User1, 3=User2, 4=Scratch
    std::uint8_t stripTouched = 0;   // 0/1, active while touched or latched under HOLD
    std::uint8_t padsCaptured = 0;   // 0/1, 1 when active screen has surface::kCapturePads (e.g. sampling.edit)
    std::uint8_t globalRackPads = 0; // 0/1, 1 when surface::isGlobalRackView(*port_) is true
    std::uint8_t pad_ = 0;
    float stripPosition = 0.0f;    // exact value from Performer::stripPosition()
    float modeHoldProgress = 0.0f; // [0.0f..1.0f], hold progress of pad mode key before latching
};
static_assert(std::is_trivially_copyable_v<HardwareSurfaceState>);

struct FxTelemetrySnapshot
{
    std::array<float, 32> rtaBands{};
    std::array<float, 96> grHistory{};
    std::array<float, 96> inHistory{};
    std::uint8_t historyHead = 0;
    std::uint8_t scActive = 0;
    std::uint8_t active = 0;
    std::uint8_t valid = 0;
    std::array<float, 2> inDb{{-96.0f, -96.0f}};
    std::array<float, 2> outDb{{-96.0f, -96.0f}};
    float grDb = 0.0f;
    float scDb = -96.0f;
    float lfoPhase01 = 0.0f;
    float envFollow01 = 0.0f;
    float correlation = 1.0f;
    std::array<float, 8> delayTapLevels{};
    std::array<float, 48> wavePre{};
    std::array<float, 48> wavePost{};
    std::uint32_t seq = 0;
};
static_assert(std::is_trivially_copyable_v<FxTelemetrySnapshot>);

struct SystemInfoTelemetry
{
    std::uint16_t activeVoices = 0;
    std::uint16_t maxVoices = static_cast<std::uint16_t>(base::kGlobalVoices);
    std::uint16_t activeChains = 0;
    std::uint16_t maxChains = static_cast<std::uint16_t>(base::kMaxActiveTrackChains);
    float dspLoadPct = 0.0f;
    std::uint64_t internalFreeBytes = 0;
    std::uint64_t internalTotalBytes = 0;
    std::uint64_t usbFreeBytes = 0;
    std::uint64_t usbTotalBytes = 0;
    bool usbMounted = false;
    std::uint64_t ramFreeBytes = 0;
    std::uint64_t ramTotalBytes = 0;
};
static_assert(std::is_trivially_copyable_v<SystemInfoTelemetry>);

struct MeterSnapshot
{
    std::array<std::array<float, 2>, base::kTracks> trackPeak{}; // linear
    std::array<float, 2> masterPeak{}, sendPeak{}, sendBPeak{}, headphonePeak{};
    std::array<std::array<float, 2>, base::kRacks> rackPeak{}; // linear
    std::array<float, base::kRacks> rackGrDb{};
};

struct PlayheadSnapshot
{
    std::array<float, base::kTracks> trackPosition{}; // 0–1, negative = idle
    PlayheadSnapshot() noexcept { trackPosition.fill(-1.0f); }
};
} // namespace viewmodel
