// The 0–127 index gain law of faders, sends, returns, master and headphones (ported from v1 core/util/GainLaw.h; the
// mixer goldens carry its table and check it bit for bit):
//   0        silence
//   1–9      linear in dB from −54 dB (1) to −41 dB (9)   (freesp16's interpolation of the coarse ladder)
//   10–100   (i/100)^2                                    (100 = 0 dB, the default)
//   101–127  2^(ln(i/100) / ln 1.27)                      (127 = ×2, +6.02 dB)
// Sends and headphones use the same table × 0.5 (their 127 = unity).
#pragma once

#include <array>
#include <cmath>
#include <concepts>
#include <limits>

namespace dsp
{
class GainLaw
{
public:
    static constexpr int kMaxIndex = 127;

    static int clampIndex(int index) noexcept
    {
        return index < 0 ? 0 : (index > kMaxIndex ? kMaxIndex : index);
    }

    template <std::floating_point F>
    static int clampIndex(F index) noexcept
    {
        if (! std::isfinite(index) || index <= static_cast<F>(0))
            return 0;
        if (index >= static_cast<F>(kMaxIndex))
            return kMaxIndex;
        return static_cast<int>(index);
    }

    static double gainExact(int index) noexcept
    {
        if (index <= 0)
            return 0.0;
        if (index > kMaxIndex)
            index = kMaxIndex;
        if (index < 10)
        {
            const double db = -54.0 + (index - 1) * (13.0 / 8.0);
            return std::pow(10.0, db / 20.0);
        }
        const double x = index / 100.0;
        if (index <= 100)
            return x * x;
        return std::exp2(std::log(x) / std::log(1.27));
    }

    template <std::floating_point F>
    static double gainExact(F index) noexcept
    {
        return gainExact(clampIndex(index));
    }

    // Table lookup, safe on the audio thread (the table is built on the first call: make that call off the audio
    // thread, as the mixer's constructor does).
    static float gain(int index) noexcept
    {
        static const std::array<float, kMaxIndex + 1> table = []
        {
            std::array<float, kMaxIndex + 1> t {};
            for (int i = 0; i <= kMaxIndex; ++i)
                t[static_cast<std::size_t>(i)] = static_cast<float>(gainExact(i));
            return t;
        }();
        return table[static_cast<std::size_t>(clampIndex(index))];
    }

    template <std::floating_point F>
    static float gain(F index) noexcept
    {
        return gain(clampIndex(index));
    }

    static double decibels(int index) noexcept
    {
        const double g = gainExact(index);
        return g > 0.0 ? 20.0 * std::log10(g) : -std::numeric_limits<double>::infinity();
    }

    template <std::floating_point F>
    static double decibels(F index) noexcept
    {
        return decibels(clampIndex(index));
    }
};
} // namespace dsp
