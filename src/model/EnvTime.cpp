#include "model/EnvTime.h"

#include <cmath>
#include <cstdio>
#include <limits>

namespace model::ampenv
{
namespace
{
// The stock's table as its breakpoints (index, units); linear between them.
struct Knot
{
    int index;
    double units;
};
constexpr Knot kAttack[] = {{0, 0}, {20, 1}, {30, 2}, {60, 8}, {92, 16}, {98, 19}, {111, 32}, {127, 64}};
constexpr Knot kHoldRelease[] = {{0, 0}, {20, 1}, {30, 2}, {60, 8}, {92, 16}, {96, 18}, {110, 32}, {126, 64}, {127, 65}};
} // namespace

std::uint8_t clampIndex(EnvStage s, float value) noexcept
{
    const std::uint8_t topIdx = hasInfinity(s) ? kInfinityIndex : kMaxFiniteIndex;
    if (! std::isfinite(value))
        return value > 0.0f ? topIdx : std::uint8_t {0};
    if (value <= 0.0f)
        return 0;
    const float top = static_cast<float>(topIdx);
    const float r = std::floor(value + 0.5f);
    return static_cast<std::uint8_t>(r > top ? topIdx : static_cast<std::uint8_t>(r));
}

double envUnits(EnvStage s, std::uint8_t index) noexcept
{
    const int i = index > kMaxFiniteIndex ? kMaxFiniteIndex : index;
    const auto& knots = s == EnvStage::Attack ? kAttack : kHoldRelease;
    const Knot* k = knots;
    while (k[1].index < i)
        ++k;
    return k->units + (k[1].units - k->units) * (i - k->index) / (k[1].index - k->index);
}

double envSecondsExact(EnvStage s, std::uint8_t index, bool sync, double bpm) noexcept
{
    if (isInfinite(s, index))
        return std::numeric_limits<double>::infinity();
    const double b = ! std::isfinite(bpm) ? 120.0 : (bpm < 20.0 ? 20.0 : (bpm > 999.0 ? 999.0 : bpm));
    return envUnits(s, index) * (sync ? 15.0 / b : kUnitSeconds);
}

float envSeconds(EnvStage s, std::uint8_t index, bool sync, double bpm) noexcept
{
    return static_cast<float>(envSecondsExact(s, index, sync, bpm));
}

namespace
{
double storedScale(EnvStage s) noexcept { return hasInfinity(s) ? 128.0 : 127.0; }
} // namespace

double storedFromIndex(EnvStage s, std::uint8_t index) noexcept
{
    if (index >= kInfinityIndex)
        return 1.0; // attack: 127 / 127; hold / release: INFINITY
    return static_cast<double>(index) / storedScale(s);
}

std::uint8_t indexFromStored(EnvStage s, double v) noexcept
{
    const std::uint8_t topIdx = hasInfinity(s) ? kInfinityIndex : kMaxFiniteIndex;
    if (! std::isfinite(v))
        return v > 0.0 ? topIdx : std::uint8_t {0};
    if (v <= 0.0)
        return 0;
    if (v >= 1.0)
        return topIdx;
    const double r = std::floor(v * storedScale(s) + 0.5);
    return static_cast<std::uint8_t>(r > kMaxFiniteIndex ? kMaxFiniteIndex : static_cast<std::uint8_t>(r));
}

int formatEnvTime(EnvStage s, std::uint8_t index, bool sync, char* buf, int bufSize) noexcept
{
    const auto n = static_cast<std::size_t>(bufSize > 0 ? bufSize : 0);
    if (isInfinite(s, index))
        return std::snprintf(buf, n, "INF");
    if (sync)
        return std::snprintf(buf, n, "%g ST", envUnits(s, index));
    const double t = envSecondsExact(s, index, false, 120.0);
    if (t < 0.01)
        return t == 0.0 ? std::snprintf(buf, n, "0 ms") : std::snprintf(buf, n, "%.1f ms", t * 1000.0);
    if (t < 1.0)
        return std::snprintf(buf, n, "%.0f ms", t * 1000.0);
    if (t < 10.0)
        return std::snprintf(buf, n, "%.2f s", t);
    return std::snprintf(buf, n, "%.1f s", t);
}
} // namespace model::ampenv
