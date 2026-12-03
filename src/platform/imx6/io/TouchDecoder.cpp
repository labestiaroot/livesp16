// LCD touch of the panel frame (see TouchDecoder.h). Device-independent.
#include "platform/imx6/io/TouchDecoder.h"

#include "platform/imx6/io/PanelMap.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace platform::imx6::io
{
namespace
{
constexpr int kRawLeft = 940, kRawRight = 72, kRawTop = 87, kRawBottom = 866;
constexpr int kSpanX = 720, kSpanY = 405, kOffsetX = 40, kOffsetY = 29;
constexpr int kScreenW = 800, kScreenH = 480; // the panel's own LCD (this is the unit's platform)
inline int be16(const std::uint8_t* p) noexcept { return p[0] << 8 | p[1]; }
} // namespace

hal::TouchCalibration factoryTouchCalibration() noexcept
{
    hal::TouchCalibration c;
    const double sx = static_cast<double>(kSpanX) / (kRawLeft - kRawRight);
    const double sy = static_cast<double>(kSpanY) / (kRawBottom - kRawTop);
    c.a = static_cast<float>(-sx);
    c.b = 0;
    c.c = static_cast<float>(kRawLeft * sx + kOffsetX);
    c.d = 0;
    c.e = static_cast<float>(sy);
    c.f = static_cast<float>(kOffsetY - kRawTop * sy);
    return c;
}

void touchToScreen(const hal::TouchCalibration& c, int rawX, int rawY, int& x, int& y) noexcept
{
    const double sx = static_cast<double>(c.a) * rawX + static_cast<double>(c.b) * rawY + static_cast<double>(c.c);
    const double sy = static_cast<double>(c.d) * rawX + static_cast<double>(c.e) * rawY + static_cast<double>(c.f);
    x = std::clamp(static_cast<int>(std::lround(sx)), 0, kScreenW - 1);
    y = std::clamp(static_cast<int>(std::lround(sy)), 0, kScreenH - 1);
}

bool solveTouchCalibration(const int raw[3][2], const int screen[3][2], hal::TouchCalibration& out) noexcept
{
    // [x y 1] · [a d; b e; c f] = [X Y] for the three pairs (Cramer's rule).
    const double x1 = raw[0][0], y1 = raw[0][1], x2 = raw[1][0], y2 = raw[1][1], x3 = raw[2][0], y3 = raw[2][1];
    const double det = x1 * (y2 - y3) - y1 * (x2 - x3) + (x2 * y3 - x3 * y2);
    if (std::abs(det) < 1e-9)
        return false;
    auto solve = [&](int k, float& p, float& q, float& r) {
        const double v1 = screen[0][k], v2 = screen[1][k], v3 = screen[2][k];
        p = static_cast<float>((v1 * (y2 - y3) - y1 * (v2 - v3) + (v2 * y3 - v3 * y2)) / det);
        q = static_cast<float>((x1 * (v2 - v3) - v1 * (x2 - x3) + (x2 * v3 - x3 * v2)) / det);
        r = static_cast<float>((x1 * (y2 * v3 - y3 * v2) - y1 * (x2 * v3 - x3 * v2) + v1 * (x2 * y3 - x3 * y2)) / det);
    };
    solve(0, out.a, out.b, out.c);
    solve(1, out.d, out.e, out.f);
    return true;
}

void TouchDecoder::reset() noexcept
{
    down_ = false;
    candidate_ = outside_ = reloc_ = 0;
    lastRawX_ = lastRawY_ = relocRawX_ = relocRawY_ = x_ = y_ = 0;
}

bool TouchDecoder::decode(const std::uint8_t* f, std::int64_t t, hal::TouchEvent& out) noexcept
{
    const int rx = be16(f + kTouchXOffset), ry = be16(f + kTouchYOffset);
    const auto& r = contact_;
    const bool inside = rx >= r.minX && rx <= r.maxX && ry >= r.minY && ry <= r.maxY;
    const bool steady = std::max(std::abs(rx - lastRawX_), std::abs(ry - lastRawY_)) <= r.jumpMax;
    auto emit = [&](hal::TouchEvent::Kind k) {
        out = {k, x_, y_, 0, t};
        return true;
    };
    if (! down_)
    {
        lastRawX_ = rx;
        lastRawY_ = ry;
        candidate_ = inside ? (candidate_ > 0 && steady ? candidate_ + 1 : 1) : 0;
        if (candidate_ < r.stableFrames)
            return false;
        touchToScreen(calibration_, rx, ry, x_, y_);
        down_ = true;
        outside_ = 0;
        reloc_ = 0;
        return emit(hal::TouchEvent::Kind::Down);
    }
    if (! inside)
    {
        reloc_ = 0;
        if (++outside_ < std::max(1, r.releaseFrames))
            return false;
        down_ = false;
        candidate_ = 0;
        outside_ = 0;
        lastRawX_ = rx;
        lastRawY_ = ry;
        return emit(hal::TouchEvent::Kind::Up);
    }
    outside_ = 0;
    if (! steady)
    {
        // Reject single/transient raw ADC spikes while held; allow relocation only if sustained for stableFrames.
        const bool relocSteady =
            reloc_ > 0 && std::max(std::abs(rx - relocRawX_), std::abs(ry - relocRawY_)) <= r.jumpMax;
        reloc_ = relocSteady ? reloc_ + 1 : 1;
        relocRawX_ = rx;
        relocRawY_ = ry;
        if (reloc_ < std::max(1, r.stableFrames))
            return false;
        reloc_ = 0;
    }
    else
        reloc_ = 0;

    lastRawX_ = rx;
    lastRawY_ = ry;
    int x = 0, y = 0;
    touchToScreen(calibration_, rx, ry, x, y);
    const int db = std::max(1, r.deadbandPx);
    if (std::max(std::abs(x - x_), std::abs(y - y_)) < db)
        return false;
    x_ = x;
    y_ = y;
    return emit(hal::TouchEvent::Kind::Move);
}
} // namespace platform::imx6::io
