// dsp/BlockOps: each output sample is the single rounded operation of the scalar definition (any n, unaligned
// pointers, the 4-wide body and the scalar tail); peakSum's peak is exact, its sum agrees to float rounding.
#include "dsp/BlockOps.h"
#include "dsp/Vec.h"
#include "dsp/kernels/reverb_kernels.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <array>
#include <limits>
#include <vector>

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

TEST_CASE("dsp.peakAbs: dsp::peakAbs and dsp::vec::peakAbs SSOT parity plus reverb sleep levels", "[dsp]")
{
    auto checkParity = [](const float* x, int n) {
        const float a = dsp::peakAbs(x, n);
        const float b = dsp::vec::peakAbs(x, n);
        const bool aNaN = std::isnan(a);
        const bool bNaN = std::isnan(b);
        CHECK(aNaN == bNaN);
        if (! aNaN && ! bNaN)
            CHECK(a == b);
    };

    // Normal, negative, zero (exact values, no tolerance).
    {
        const float normal[] = {0.1f, 0.2f, 0.3f, 0.4f};
        CHECK(dsp::peakAbs(normal, 4) == 0.4f);
        CHECK(dsp::vec::peakAbs(normal, 4) == 0.4f);
        checkParity(normal, 4);
    }
    {
        const float neg[] = {-0.8f, -0.1f, -0.5f, -0.3f, -0.7f};
        CHECK(dsp::peakAbs(neg, 5) == 0.8f);
        CHECK(dsp::vec::peakAbs(neg, 5) == 0.8f);
        checkParity(neg, 5);
    }
    {
        const float zeros[] = {0.0f, -0.0f, 0.0f, -0.0f};
        CHECK(dsp::peakAbs(zeros, 4) == 0.0f);
        CHECK(dsp::vec::peakAbs(zeros, 4) == 0.0f);
        checkParity(zeros, 4);
    }
    {
        const float mixed[] = {-1.5f, 0.25f, -0.75f, 1.25f, -1.5f, 0.0f, 1.5f, -1.5f};
        CHECK(dsp::peakAbs(mixed, 8) == 1.5f);
        checkParity(mixed, 8);
    }

    // Non-multiple-of-4 lengths incl. 0/1 and tail-only sizes.
    {
        std::vector<float> v(static_cast<std::size_t>(17), 0.0f);
        for (int i = 0; i < 17; ++i)
            v[static_cast<std::size_t>(i)] = static_cast<float>(i + 1) * 0.0625f;
        v[3] = -0.9375f;
        for (int n : {0, 1, 2, 3, 5, 6, 7, 9, 13, 17})
        {
            INFO("n " << n);
            checkParity(v.data(), n);
        }
        CHECK(dsp::peakAbs(v.data(), 0) == 0.0f);
        CHECK(dsp::vec::peakAbs(v.data(), 0) == 0.0f);
        CHECK(dsp::peakAbs(v.data(), 1) == 0.0625f);
        CHECK(dsp::vec::peakAbs(v.data(), 1) == 0.0625f);
    }

    // Subnormals: parity only (FTZ behaviour is platform-defined, SSOT is bit-parity).
    {
        const float tiny = std::numeric_limits<float>::denorm_min();
        const float subs[] = {1.0e-40f, -1.0e-40f, tiny, -tiny, 0.0f, 5.0e-39f, -9.0e-39f, 1.0e-38f};
        checkParity(subs, 8);
        const float onlySub[] = {tiny, -tiny, 1.0e-40f};
        checkParity(onlySub, 3);
    }

    // NaN inputs (P1-03): any NaN sample makes peakAbs return +Inf so downstream
    // SoftLimiter/InputStage guards never bypass invalid audio; scalar/vec SSOT must match.
    {
        const float q = std::numeric_limits<float>::quiet_NaN();
        const float withNaN[] = {0.25f, q, -0.5f, q, 0.125f};
        {
            const float a = dsp::peakAbs(withNaN, 5);
            const float b = dsp::vec::peakAbs(withNaN, 5);
            INFO("withNaN scalar=" << a << " vec=" << b);
            CHECK(std::isinf(a));
            CHECK(a > 0.0f);
            CHECK(std::isinf(b));
            CHECK(b > 0.0f);
        }
        const float allNaN[] = {q, q, q, q, q};
        {
            const float a = dsp::peakAbs(allNaN, 5);
            const float b = dsp::vec::peakAbs(allNaN, 5);
            INFO("allNaN scalar=" << a << " vec=" << b);
            CHECK(std::isinf(a));
            CHECK(a > 0.0f);
            CHECK(std::isinf(b));
            CHECK(b > 0.0f);
        }
        const float tailNaN[] = {0.1f, 0.2f, 0.3f, 0.4f, q};
        {
            const float a = dsp::peakAbs(tailNaN, 5);
            const float b = dsp::vec::peakAbs(tailNaN, 5);
            INFO("tailNaN scalar=" << a << " vec=" << b);
            CHECK(std::isinf(a));
            CHECK(a > 0.0f);
            CHECK(std::isinf(b));
            CHECK(b > 0.0f);
        }
    }

    // Canonical reverb sleep/wake levels (PR-E1D-3 SSOT: dsp::reverb is the single source of truth).
    CHECK(dsp::reverb::kSleepLevel == 1.0e-6f);
    CHECK(dsp::reverb::kWakeLevel == 1.0e-7f);
    CHECK(dsp::reverb::kWakeLevel < dsp::reverb::kSleepLevel);

    // stereoPeakAbs: max of the two mono peaks.
    {
        const float l[] = {0.3f, -0.1f, 0.2f, -0.05f};
        const float r[] = {-0.2f, 0.7f, -0.1f, 0.05f};
        CHECK(dsp::reverb::stereoPeakAbs(l, r, 4) == 0.7f);
        CHECK(dsp::reverb::stereoPeakAbs(l, r, 4) == dsp::vec::peakAbs(r, 4));
        const float zl[] = {0.0f, -0.0f, 0.0f, 0.0f};
        const float zr[] = {0.0f, 0.0f, -0.0f, 0.0f};
        CHECK(dsp::reverb::stereoPeakAbs(zl, zr, 4) == 0.0f);
        const float q = std::numeric_limits<float>::quiet_NaN();
        const float nl[] = {q, q};
        const float sr[] = {0.125f, -0.25f};
        const float nanStereo = dsp::reverb::stereoPeakAbs(nl, sr, 2);
        CHECK(std::isinf(nanStereo));
        CHECK(nanStereo > 0.0f);
    }
}
