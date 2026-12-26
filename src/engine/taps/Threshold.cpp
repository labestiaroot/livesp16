#include "engine/taps/Threshold.h"

#include "dsp/BlockOps.h"

#include <array>
#include <cmath>

namespace engine::taps
{
namespace
{
// 10^(dB / 20) for dB = −60 … −20, built at compile time (no libm on the audio thread): −60 dB = 0.001 exactly, each
// further step × 10^(1/20).
constexpr std::array<float, kThresholdLevels> makeGains() noexcept
{
    std::array<float, kThresholdLevels> g {};
    constexpr double step = 1.1220184543019633; // 10^(1/20)
    double v = 0.001;
    for (auto& x : g)
    {
        x = static_cast<float>(v);
        v *= step;
    }
    return g;
}
constexpr auto kGains = makeGains();

inline float absf(float x) noexcept { return x < 0.0f ? -x : x; }
} // namespace

float thresholdGain(int index) noexcept
{
    return index >= 1 && index <= kThresholdLevels ? kGains[static_cast<std::size_t>(index - 1)] : 0.0f;
}

int firstAbove(const float* l, const float* r, int n, float thr) noexcept
{
    if (l == nullptr || n <= 0)
        return -1;
    if (r == nullptr)
        r = l;
    const float pl = dsp::peakAbs(l, n);
    const float pr = r == l ? pl : dsp::peakAbs(r, n);
    if (std::isfinite(pl) && pl <= thr && std::isfinite(pr) && pr <= thr)
        return -1;
    for (int i = 0; i < n; ++i)
        if (! std::isfinite(l[i]) || ! (absf(l[i]) <= thr) || ! std::isfinite(r[i]) || ! (absf(r[i]) <= thr))
            return i;
    return -1;
}
} // namespace engine::taps
