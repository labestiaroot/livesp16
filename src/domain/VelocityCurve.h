// Pad velocity curves (UTILITY › PAD CURVE `pads.velocityCurve`, PAD VELOCITY `pads.velocity`; v1
// ui/input/pads/VelocityCurve, spec PAD-002, UI-114): the reference's list HARD 3, HARD 2, HARD 1, LINEAR (default),
// SOFT 1, SOFT 2, SOFT 3, plus freesp16's FIXED (every hit at the fixed velocity).
//
// Shape (own-design, the same law as v1's io::PadCurve): x = raw / 127, HARD n = x^(1 + n/2), SOFT n = x^(1 / (1 + n/2)),
// rounded, at least 1 for a hit; LINEAR is the identity. PAD VELOCITY OFF plays every hit at full velocity (127), as
// the stock unit does. raw ≤ 0 is no hit (0). Pure; any thread.
#pragma once

#include <cstdint>

namespace domain
{
enum class VelocityCurve : std::uint8_t { Hard3, Hard2, Hard1, Linear, Soft1, Soft2, Soft3, Fixed };

struct PadFeel
{
    VelocityCurve curve = VelocityCurve::Linear;
    int fixed = 100;           // FIXED's velocity 1–127
    bool velocityOn = true;    // PAD VELOCITY: OFF = every hit at 127
};

int applyVelocityCurve(int raw, VelocityCurve curve, int fixed) noexcept;
int padVelocity(int raw, const PadFeel& feel) noexcept;
} // namespace domain
