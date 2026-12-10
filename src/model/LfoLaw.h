// The track LFO's value laws (LFO-002/003/004/008; ported from v1 core/util/lfo/LfoLaw), shared by the engine
// (engine/mod/Lfo*), the LFO screen's captions and the view-models. Pure, header-only, RT-safe (speedHz uses libm and is
// called on parameter changes only, never per sample).
//
//   lfo.speed        knob 0–127 (fine 0.1). Free: 0.01 · 4000^(v/127) Hz, an exponential knob from 0.01 to 40 Hz
//                    (LFO-002, v1's law). SYNC: the knob picks one division of the active table in equal zones, slow →
//                    fast like the free knob. The default table counts steps as the manual does (A p.42: 128 … 1/2
//                    step, plan §5.5); v1's musical table (16 BARS … 1/32T) is kept as an option.
//   lfo.depth        0–127 → depth/127 of the destination's normalised range, bipolar (LFO-003)
//   lfo.phase        0–127 → v/128 of a cycle (every value a distinct start phase) (LFO-004)
//   lfo.randomSeeds  0–127 → the xorshift32 seed of the Random shape (LFO-008): the same number, the same sequence
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>

namespace model::lfo
{
constexpr float kMinHz = 0.01f, kMaxHz = 40.0f;
constexpr float kKnobMax = 127.0f;

inline float speedHz(float knob) noexcept
{
    const float v = ! (knob >= 0.0f) ? 0.0f : (knob > kKnobMax ? kKnobMax : knob);
    return kMinHz * std::exp2(v / kKnobMax * 11.965784284662087f); // log2(4000): 0 → 0.01 Hz, 127 → 40 Hz
}

// One SYNC division: quarters per LFO cycle and its caption.
struct SyncDivision
{
    double quarters;
    std::string_view label;
};
enum class SyncTable : std::uint8_t { Steps, Musical };

// The manual's step counts, longest first (a step = 1/16 note = 0.25 quarter).
inline constexpr std::array<SyncDivision, 12> kStepDivisions {{
    {32.0, "128"}, {16.0, "64"}, {12.0, "48"}, {8.0, "32"}, {4.0, "16"}, {3.0, "12"},
    {2.0, "8"},    {1.0, "4"},   {0.75, "3"},  {0.5, "2"},  {0.25, "1"}, {0.125, "1/2"},
}};
// v1's musical divisions, longest first (03-ui/enumerations.md "Speed, sync"; ours).
inline constexpr std::array<SyncDivision, 17> kMusicalDivisions {{
    {64.0, "16 BARS"}, {32.0, "8 BARS"}, {16.0, "4 BARS"},    {8.0, "2 BARS"},      {4.0, "1 BAR"},
    {2.0, "1/2"},      {1.5, "1/4."},    {1.0, "1/4"},        {0.75, "1/8."},       {2.0 / 3.0, "1/4T"},
    {0.5, "1/8"},      {0.375, "1/16."}, {1.0 / 3.0, "1/8T"}, {0.25, "1/16"},       {1.0 / 6.0, "1/16T"},
    {0.125, "1/32"},   {1.0 / 12.0, "1/32T"},
}};

constexpr std::span<const SyncDivision> divisions(SyncTable t) noexcept
{
    return t == SyncTable::Musical ? std::span<const SyncDivision> {kMusicalDivisions}
                                   : std::span<const SyncDivision> {kStepDivisions};
}

// The division a SPEED knob value selects in SYNC.
constexpr int syncDivisionIndex(float knob, SyncTable t = SyncTable::Steps) noexcept
{
    const int n = static_cast<int>(divisions(t).size());
    const float v = ! (knob >= 0.0f) ? 0.0f : (knob > kKnobMax ? kKnobMax : knob);
    const int i = static_cast<int>(v * static_cast<float>(n) / (kKnobMax + 1.0f));
    return i < n ? i : n - 1;
}
// The lowest knob value of a division (the value the UI writes when it steps through the divisions).
constexpr float syncDivisionKnob(int index, SyncTable t = SyncTable::Steps) noexcept
{
    const int n = static_cast<int>(divisions(t).size());
    if (n <= 0)
        return 0.0f;
    const int i = index < 0 ? 0 : (index >= n ? n - 1 : index);
    const int k = (i * 128 + n - 1) / n; // ceil(i · 128 / n)
    return static_cast<float>(k);
}
constexpr double syncQuarters(float knob, SyncTable t = SyncTable::Steps) noexcept
{
    return divisions(t)[static_cast<std::size_t>(syncDivisionIndex(knob, t))].quarters;
}

constexpr float depth01(float v) noexcept { return (! (v >= 0.0f) ? 0.0f : (v > kKnobMax ? kKnobMax : v)) / kKnobMax; }
constexpr float phase01(float v) noexcept { return (! (v >= 0.0f) ? 0.0f : (v > kKnobMax ? kKnobMax : v)) / 128.0f; }

// A non-zero xorshift32 state for a Random Start number (splitmix-style scramble, so neighbouring numbers differ).
constexpr std::uint32_t seedOf(int randomStart) noexcept
{
    std::uint32_t x = static_cast<std::uint32_t>(randomStart) * 0x9E3779B9u + 0x7F4A7C15u;
    x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
    x = (x ^ (x >> 13)) * 0xC2B2AE35u;
    x ^= x >> 16;
    return x != 0 ? x : 0x6D2B79F5u;
}
// One xorshift32 step (Marsaglia 13/17/5): the Random shape's sequence.
constexpr std::uint32_t xorshift32(std::uint32_t x) noexcept
{
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}
// A state as a value in [−1, 1] (24 significant bits, exact in float).
constexpr float bipolar(std::uint32_t x) noexcept
{
    return static_cast<float>(static_cast<std::int32_t>(x >> 8) - 0x800000) / 8388608.0f;
}
} // namespace model::lfo
