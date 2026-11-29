#include "app/TouchCalibrate.h"

#include <cmath>

namespace app::touchcal
{
std::optional<hal::TouchCalibration> solve(const std::array<Point, 3>& from, const std::array<Point, 3>& to) noexcept
{
    // [x y 1] rows; Cramer's rule for (a b c) and (d e f).
    const auto d = [](float v) { return static_cast<double>(v); };
    const double x0 = d(from[0].x), y0 = d(from[0].y), x1 = d(from[1].x), y1 = d(from[1].y), x2 = d(from[2].x),
                 y2 = d(from[2].y);
    const double det = x0 * (y1 - y2) - y0 * (x1 - x2) + (x1 * y2 - x2 * y1);
    // Twice the triangle's area in logical px²: below 1000 the points are too close or on one line.
    if (std::abs(det) < 1000.0)
        return std::nullopt;
    const auto row = [&](double u0, double u1, double u2, float& a, float& b, float& c)
    {
        a = static_cast<float>((u0 * (y1 - y2) - y0 * (u1 - u2) + (u1 * y2 - u2 * y1)) / det);
        b = static_cast<float>((x0 * (u1 - u2) - u0 * (x1 - x2) + (x1 * u2 - x2 * u1)) / det);
        c = static_cast<float>((x0 * (y1 * u2 - y2 * u1) - y0 * (x1 * u2 - x2 * u1) + u0 * (x1 * y2 - x2 * y1)) / det);
    };
    hal::TouchCalibration m;
    row(d(to[0].x), d(to[1].x), d(to[2].x), m.a, m.b, m.c);
    row(d(to[0].y), d(to[1].y), d(to[2].y), m.d, m.e, m.f);
    return m;
}

hal::TouchCalibration compose(const hal::TouchCalibration& after, const hal::TouchCalibration& before) noexcept
{
    hal::TouchCalibration m;
    m.a = after.a * before.a + after.b * before.d;
    m.b = after.a * before.b + after.b * before.e;
    m.c = after.a * before.c + after.b * before.f + after.c;
    m.d = after.d * before.a + after.e * before.d;
    m.e = after.d * before.b + after.e * before.e;
    m.f = after.d * before.c + after.e * before.f + after.f;
    return m;
}

std::optional<hal::TouchCalibration> recalibrate(const hal::TouchCalibration& current,
                                                 const std::array<Point, 3>& touched,
                                                 const std::array<Point, 3>& targets) noexcept
{
    const auto fix = solve(touched, targets);
    if (! fix)
        return std::nullopt;
    const auto& m = *fix;
    const float sx = std::hypot(m.a, m.d), sy = std::hypot(m.b, m.e);
    if (! (sx > 0.5f && sx < 2.0f && sy > 0.5f && sy < 2.0f))
        return std::nullopt;
    // Where the screen's centre goes: farther than half the screen is not a drift.
    const float cx = m.a * 400.0f + m.b * 240.0f + m.c - 400.0f, cy = m.d * 400.0f + m.e * 240.0f + m.f - 240.0f;
    if (std::abs(cx) > 400.0f || std::abs(cy) > 240.0f)
        return std::nullopt;
    return compose(m, current);
}
} // namespace app::touchcal
