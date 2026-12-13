// Vector ↔ scalar parity of LoFi and Distortion (bit-exact on normal inputs): the same effect run with its base::simd
// kernels and with its scalar reference kernels (useScalarKernels) gives the same bits for
// every block, over settings that exercise every stage (preamp ramp and clip, crusher, S&H, every filter type and
// position, glides, gated jumps and type crossfades; drive, auto-gain, all three one-poles). scripts/armel-check.sh runs
// them on the unit's ABI (NEON).
#include "unit/fx/ColorTestUtil.h"

#include "dsp/Numerics.h"
#include "dsp/kernels/halfband_2x.h"
#include "dsp/kernels/lofi_biquad.h"
#include "fx/effects/Distortion.h"
#include "fx/effects/LoFi.h"
#include "fx/effects/Saturator.h"

#include <catch_amalgamated.hpp>

#include <cstring>

using namespace ::fx;
using namespace colortest;

TEST_CASE("simd_vs_scalar_lofi: vector kernels equal the scalar references bit for bit", "[fx_color][lofi][simd]")
{
    const auto inL = noise(48 * N, 21), inR = noise(48 * N, 22, 0.5f);
    struct Set
    {
        float k[base::kKnobs];
        int type, pos;
    };
    const Set sets[] = {{{0.3f, 0.7f, 0.5f, 0.45f, 0.4f, 1.0f}, 0, 0}, {{0.5f, 0.1f, 3.0f / 17, 0.6f, 0.2f, 1.0f}, 1, 1},
                        {{1.0f, 0.5f, 15.0f / 17, 0.3f, 0.9f, 1.0f}, 2, 0}, {{0.0f, 1.0f, 1.0f, 0.566f, 0.05f, 1.0f}, 3, 1},
                        {{0.2f, 0.9f, 16.0f / 17, 0.8f, 1.0f, 1.0f}, 1, 0}};
    for (const auto& s : sets)
        for (std::uint32_t q : {kQuirkProfileReference, kQuirkProfileSixteen})
        {
            LoFi a, b;
            b.useScalarKernels(true);
            for (auto* e : {&a, &b})
            {
                e->prepare(44100.0, N);
                for (int k = 0; k < base::kKnobs; ++k)
                    e->setParam(k, s.k[k]);
                e->setOption(LoFi::kOptFilterType, s.type);
                e->setOption(LoFi::kOptPosition, s.pos);
                e->setQuirkProfile(q);
                e->reset();
            }
            CHECK(sameBits(runDirect(a, inL, inR, 44100.0), runDirect(b, inL, inR, 44100.0)));
            for (auto* e : {&a, &b}) // a gated cutoff jump, a glide, a type crossfade and a position change
            {
                e->setParam(3, 0.1f);
                e->setParam(4, 0.6f);
                e->setParam(0, 0.8f);
                e->setOption(LoFi::kOptFilterType, (s.type + 1) % 4);
                e->setOption(LoFi::kOptPosition, 1 - s.pos);
            }
            CHECK(sameBits(runDirect(a, inL, inR, 44100.0), runDirect(b, inL, inR, 44100.0)));
        }
}

TEST_CASE("simd_vs_scalar_lofi: the L/R-lane biquad equals the scalar biquad for every type", "[fx_color][lofi][simd]")
{
    using dsp::lofi::Biquad;
    using dsp::lofi::FilterKind;
    const auto x = noise(4 * N, 23), y = noise(4 * N, 24);
    for (auto kind : {FilterKind::HighPass, FilterKind::LowPass, FilterKind::BandPass})
        for (int n : {0, 1, 3, 44, 64})
        {
            Biquad a, b;
            a.init(kind, 44100);
            b.init(kind, 44100);
            a.setCoefs(1234.5f, 2.5);
            b.setCoefs(1234.5f, 2.5);
            auto l1 = x, r1 = y, l2 = x, r2 = y;
            a.processVector(l1.data(), r1.data(), 2 * N);
            b.processScalar(l2.data(), r2.data(), 2 * N);
            a.setCoefs(300.0f, 0.7); // a type switch's re-prime of the last four inputs
            b.setCoefs(300.0f, 0.7);
            a.setPrime(true);
            b.setPrime(true);
            a.processVector(l1.data() + 2 * N, r1.data() + 2 * N, n);
            b.processScalar(l2.data() + 2 * N, r2.data() + 2 * N, n);
            a.processVector(l1.data() + 2 * N + n, r1.data() + 2 * N + n, N);
            b.processScalar(l2.data() + 2 * N + n, r2.data() + 2 * N + n, N);
            CHECK(sameBits(l1, l2));
            CHECK(sameBits(r1, r2));
        }
}

TEST_CASE("simd_vs_scalar_distortion: vector kernels equal the scalar references bit for bit",
          "[fx_color][distortion][simd]")
{
    const auto inL = noise(64 * N, 25, 0.6f), inR = noise(64 * N, 26, 0.05f);
    const float sets[][6] = {{0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
                             {1.0f, 0.5f, 0.3f, 0.8f, 0.5f, 1.0f},
                             {0.5f, 0.2f, 0.6f, 0.4f, 0.1f, 0.4f},
                             {0.75f, 0.9f, 0.1f, 0.95f, 1.0f, 1.0f}};
    for (int os = 0; os <= 1; ++os)
        for (const auto& s : sets)
            for (std::uint32_t q : {kQuirkProfileReference, kQuirkProfileSixteen})
            {
                INFO("os " << os);
                Distortion a, b;
                b.useScalarKernels(true);
                for (auto* e : {&a, &b})
                {
                    e->prepare(48000.0, N);
                    for (int k = 0; k < base::kKnobs; ++k)
                        e->setParam(k, s[k]);
                    e->setOption(Distortion::kOptOversampling, os);
                    e->setQuirkProfile(q);
                    e->reset();
                }
                CHECK(a.latencySamples() == (os != 0 ? dsp::halfband::kLatency : 0));
                CHECK(b.latencySamples() == (os != 0 ? dsp::halfband::kLatency : 0));
                CHECK(sameBits(runDirect(a, inL, inR, 48000.0), runDirect(b, inL, inR, 48000.0)));
            }
}

TEST_CASE("simd_vs_scalar_saturator: vector and scalar paths stay bit-equal in 1X and 2X via shared halfband",
          "[fx_color][saturator][simd]")
{
    const auto inL = noise(32 * N, 27, 0.6f), inR = noise(32 * N, 28, 0.4f);
    for (int os = 0; os <= 1; ++os)
        for (int curve = 0; curve <= 4; ++curve)
        {
            INFO("os " << os << " curve " << curve);
            effects::Saturator v, s;
            for (auto* e : {&v, &s})
            {
                e->prepare(48000.0, N);
                e->setOption(effects::Saturator::kOptCurve, curve);
                e->setOption(effects::Saturator::kOptOversampling, os);
                e->setParam(0, 0.45f);
                e->setParam(1, 0.70f);
                e->setParam(2, 0.75f);
                e->setParam(3, 0.70f);
                e->setParam(4, 0.30f);
                e->reset();
            }
            CHECK(v.latencySamples() == (os != 0 ? dsp::halfband::kLatency : 0));
            CHECK(s.latencySamples() == (os != 0 ? 7 : 0));
            std::vector<float> vL = inL, vR = inR, sL = inL, sR = inR;
            const auto ctx = context(48000.0);
            const int blocks = static_cast<int>(inL.size()) / N;
            for (int b = 0; b < blocks; ++b)
            {
                v.processVector(vL.data() + static_cast<std::size_t>(b * N),
                                vR.data() + static_cast<std::size_t>(b * N), ctx);
                s.processScalar(sL.data() + static_cast<std::size_t>(b * N),
                                sR.data() + static_cast<std::size_t>(b * N), ctx);
            }
            CHECK(std::memcmp(vL.data(), sL.data(), vL.size() * sizeof(float)) == 0);
            CHECK(std::memcmp(vR.data(), sR.data(), vR.size() * sizeof(float)) == 0);
        }
}
