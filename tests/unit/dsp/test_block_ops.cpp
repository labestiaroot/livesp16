// dsp/BlockOps: each output sample is the single rounded operation of the scalar definition (any n, unaligned
// pointers, the 4-wide body and the scalar tail); peakSum's peak is exact, its sum agrees to float rounding.
#include "dsp/BlockOps.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <array>

namespace
{
using Buf = std::array<float, 72>;

Buf noise(std::uint32_t seed)
{
    Buf v {};
    for (auto& x : v)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        x = static_cast<float>(seed >> 8) / 8388608.0f - 1.0f;
    }
    return v;
}
} // namespace

TEST_CASE("dsp.blockOps: add, scale, mulAdd, multiply, mono folds and copyGain equal the per-sample definition for any n and offset", "[dsp]")
{
    for (int n : {0, 1, 3, 4, 7, 64, 67})
        for (int off : {0, 1})
        {
            INFO("n " << n << " offset " << off);
            const Buf src = noise(3), g = noise(5), base = noise(7);
            Buf d1 = base, d2 = base;
            dsp::add(d1.data() + off, src.data() + off, n);
            for (int i = 0; i < n; ++i)
                d2[static_cast<std::size_t>(i + off)] += src[static_cast<std::size_t>(i + off)];
            CHECK(d1 == d2);

            d1 = base, d2 = base;
            dsp::scale(d1.data() + off, src.data() + off, 0.37f, n);
            for (int i = 0; i < n; ++i)
                d2[static_cast<std::size_t>(i + off)] = src[static_cast<std::size_t>(i + off)] * 0.37f;
            CHECK(d1 == d2);

            d1 = base, d2 = base;
            dsp::mulAdd(d1.data() + off, src.data() + off, g.data() + off, n);
            for (int i = 0; i < n; ++i)
            {
                const auto j = static_cast<std::size_t>(i + off);
                d2[j] += src[j] * g[j];
            }
            CHECK(d1 == d2);

            d1 = base, d2 = base;
            dsp::multiply(d1.data() + off, g.data() + off, n);
            for (int i = 0; i < n; ++i)
                d2[static_cast<std::size_t>(i + off)] *= g[static_cast<std::size_t>(i + off)];
            CHECK(d1 == d2);

            const Buf r = noise(11);
            d1 = base, d2 = base;
            dsp::addMono(d1.data() + off, src.data() + off, r.data() + off, n);
            for (int i = 0; i < n; ++i)
            {
                const auto j = static_cast<std::size_t>(i + off);
                d2[j] = d2[j] + (src[j] + r[j]) * 0.5f;
            }
            CHECK(d1 == d2);

            d1 = base, d2 = base;
            dsp::addMonoGain(d1.data() + off, src.data() + off, r.data() + off, g.data() + off, n);
            for (int i = 0; i < n; ++i)
            {
                const auto j = static_cast<std::size_t>(i + off);
                d2[j] = d2[j] + ((src[j] + r[j]) * 0.5f) * g[j];
            }
            CHECK(d1 == d2);

            d1 = base, d2 = base;
            dsp::copyGain(d1.data() + off, src.data() + off, g.data() + off, n);
            for (int i = 0; i < n; ++i)
            {
                const auto j = static_cast<std::size_t>(i + off);
                d2[j] = src[j] * g[j];
            }
            CHECK(d1 == d2);

            float peak = 0.0f;
            double sum = 0.0;
            for (int i = 0; i < n; ++i)
            {
                const float x = src[static_cast<std::size_t>(i + off)];
                peak = std::max(peak, std::fabs(x));
                sum += static_cast<double>(x) * static_cast<double>(x);
            }
            const auto ps = dsp::peakSum(src.data() + off, n);
            CHECK(ps.peak == peak);
            CHECK(dsp::peakAbs(src.data() + off, n) == peak);
            CHECK(static_cast<double>(ps.sumSquares) == Catch::Approx(sum).epsilon(1e-5).margin(1e-30));
        }
}
