#include "domain/VelocityCurve.h"

#include <cmath>
#include <cstdlib>

namespace domain
{
namespace
{
constexpr int kMaxVelocity = 127;

int clampVelocity(long v) noexcept
{
    return v < 1 ? 1 : (v > kMaxVelocity ? kMaxVelocity : static_cast<int>(v));
}
} // namespace

int applyVelocityCurve(int raw, VelocityCurve curve, int fixed) noexcept
{
    if (raw <= 0)
        return 0;
    if (curve == VelocityCurve::Fixed)
        return clampVelocity(fixed);
    const int v = raw > kMaxVelocity ? kMaxVelocity : raw;
    const int n = static_cast<int>(curve) - static_cast<int>(VelocityCurve::Linear); // −3 … +3
    if (n == 0)
        return v;
    const double k = 1.0 + 0.5 * std::abs(n);
    const double exponent = n < 0 ? k : 1.0 / k; // HARD: steeper (soft hits quieter); SOFT: flatter
    return clampVelocity(std::lround(kMaxVelocity * std::pow(static_cast<double>(v) / kMaxVelocity, exponent)));
}

int padVelocity(int raw, const PadFeel& feel) noexcept
{
    if (raw <= 0)
        return 0;
    if (! feel.velocityOn)
        return kMaxVelocity;
    return applyVelocityCurve(raw, feel.curve, feel.fixed);
}
} // namespace domain
