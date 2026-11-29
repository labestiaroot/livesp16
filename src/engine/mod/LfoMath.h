// The sine of a phase in turns without libm, for the per-block LFO (ported from v1 engine/modulation/Smoothers):
// quadrant reduction + an odd Taylor polynomial of degree 11 on [0, π/2] (truncation ≤ 6e−8, float evaluation ≤ 2e−7).
// Not a table: a 1024-point table's interpolation error (≈ 4.7e−6) is above the 1e−6 acceptance against the analytic
// sine, and the polynomial touches no memory.
#pragma once

#include <cstdint>

namespace engine::mod
{
// sin(2π · phase) for phase in turns, |phase| < 2^31 (reduced to [0, 1)).
inline float sinTurns(double phase) noexcept
{
    double p = phase - static_cast<double>(static_cast<std::int32_t>(phase)); // int32: one VFP op on the A9
    if (p < 0.0)
        p += 1.0;
    const double x = p * 4.0;
    const int q = static_cast<int>(x); // quadrant 0…3 (x < 4)
    float f = static_cast<float>(x - static_cast<double>(q));
    if ((q & 1) != 0)
        f = 1.0f - f; // quadrants 1 and 3 mirror
    const float u = f * 1.57079632679489662f;
    const float u2 = u * u;
    // u − u³/3! + u⁵/5! − u⁷/7! + u⁹/9! − u¹¹/11!
    const float s = u * (1.0f + u2 * (-1.66666667e-1f + u2 * (8.33333333e-3f + u2 * (-1.98412698e-4f +
                                                                                     u2 * (2.75573192e-6f + u2 * -2.50521084e-8f)))));
    return q >= 2 ? -s : s;
}
} // namespace engine::mod
