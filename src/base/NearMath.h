// Rounding and remainders without a libm call where the answer is near at hand (Cortex-A9 softfp friendly).
#pragma once

#include <cmath>
#include <cstdint>

namespace base
{
inline double floorExact(double x) noexcept
{
    constexpr double kWord = 2147483648.0; // 2^31
    if (! (x > -kWord && x < kWord))
        return std::floor(x);
    const double whole = static_cast<double>(static_cast<std::int32_t>(x));
    return whole == x ? x : (whole > x ? whole - 1.0 : whole);
}

inline double ceilExact(double x) noexcept
{
    constexpr double kWord = 2147483648.0; // 2^31
    if (! (x > -kWord && x < kWord))
        return std::ceil(x);
    const double whole = static_cast<double>(static_cast<std::int32_t>(x));
    if (whole == x)
        return x;
    const double up = whole < x ? whole + 1.0 : whole;
    return up == 0.0 ? -0.0 : up;
}

template <typename T> inline T fmodNear(T x, T y) noexcept
{
    if (y > T {0})
    {
        if (x >= T {0})
        {
            if (x < y)
                return x;
            if (x - y < y)
                return x - y;
        }
        else
        {
            if (x > -y)
                return x;
            if (x + y > -y)
                return x + y != T {0} ? x + y : -T {0};
        }
    }
    return std::fmod(x, y);
}
} // namespace base
