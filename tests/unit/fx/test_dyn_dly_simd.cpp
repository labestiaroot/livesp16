// Vector ↔ scalar parity of the dynamics and time effects (bit-exact on normal inputs): the base::simd kernels of
// dsp/kernels/{compressor,delay,reverb}_kernels.h and processVector() (what process() runs) of Compressor, Ducker,
// InsertDelay, SendDelay and Reverb against their scalar references, bit for bit, over many blocks with parameter,
// SYNC, tempo and reset events in both quirk profiles. NEON on the unit (scripts/armel-check.sh), SSE2 on x86-64, plain
// lanes on the scalar backend.
#include "base/Limits.h"
#include "base/os/Fpu.h"
#include "dsp/Numerics.h"
#include "dsp/kernels/compressor_kernels.h"
#include "dsp/kernels/delay_kernels.h"
#include "dsp/kernels/reverb_kernels.h"
#include "fx/FxShell.h"
#include "fx/effects/Compressor.h"
#include "fx/effects/Ducker.h"
#include "fx/effects/InsertDelay.h"
#include "fx/effects/Reverb.h"
#include "fx/effects/SendDelay.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
constexpr int N = base::kBlockFrames;

struct Noise // xorshift32, uniform in (−a, a)
{
    std::uint32_t s = 0x5EED1600u;
    std::uint32_t bits()
    {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        return s;
    }
    float next(float a) { return a * (static_cast<float>(bits() >> 8) * (2.0f / 16777216.0f) - 1.0f); }
    float unit() { return static_cast<float>(bits() >> 8) / 16777216.0f; }
};

bool same(const float* a, const float* b, int n)
{
    return std::memcmp(a, b, sizeof(float) * static_cast<std::size_t>(n)) == 0;
}

// Drives two instances of E with the same inputs and events, one through processScalar, one through processVector.
template <typename E, typename Step>
void compare(std::uint32_t quirks, bool hasSync, int blocks, Step&& step)
{
    // As on the engine's audio thread (FX-055, NFR-021): FPSCR.FZ makes scalar VFP flush denormals like NEON, so the
    // long feedback tails stay bit-equal (bit-exact on normal inputs).
    const base::os::ScopedDenormalsOff ftz;
    auto a = std::make_unique<E>(), b = std::make_unique<E>();
    for (E* e : {a.get(), b.get()})
    {
        e->prepare(44100.0, N);
        e->setQuirkProfile(quirks);
    }
    Noise rng;
    float bpm = 120.0f;
    alignas(16) float al[N], ar[N], bl[N], br[N];
    for (int blk = 0; blk < blocks; ++blk)
    {
        if (blk % 23 == 0) // new parameters (and sometimes SYNC, tempo, a reset)
        {
            float k[6];
            for (float& v : k)
                v = rng.unit();
            k[0] *= 0.08f; // short times, so echoes and gate jumps happen inside the run
            const int sync = hasSync ? static_cast<int>(rng.bits() & 1u) : -1;
            const bool reset = (rng.bits() & 3u) == 0u || blk == 0;
            bpm = 60.0f + 180.0f * rng.unit();
            for (E* e : {a.get(), b.get()})
            {
                for (int i = 0; i < 6; ++i)
                    e->setParam(i, k[i]);
                if (sync >= 0)
                    e->setOption(0, sync);
                if (reset)
                    e->reset();
            }
        }
        const float amp = blk % 50 < 25 ? 0.8f : 1e-3f;
        for (int i = 0; i < N; ++i)
        {
            al[i] = bl[i] = rng.next(amp);
            ar[i] = br[i] = rng.next(amp);
        }
        step(*a, *b, al, ar, bl, br, bpm);
        INFO("block " << blk << " quirks " << quirks);
        REQUIRE(same(al, bl, N));
        REQUIRE(same(ar, br, N));
    }
}
} // namespace

TEST_CASE("fx.dyn: simd_vs_scalar_compressor — kernels and processVector equal the scalar reference bit for bit",
          "[fx][compressor][simd]")
{
    namespace ck = dsp::compressor;
    Noise rng;
    for (int n = 0; n <= 67; ++n)
        for (int rep = 0; rep < 8; ++rep)
        {
            std::vector<float> l(static_cast<std::size_t>(n + 1)), r(l.size()), g(l.size()), c(l.size()), f(l.size());
            const float amp = rep == 0 ? 1e-9f : (rep == 1 ? 1.0f : 0.5f);
            for (int i = 0; i <= n; ++i)
            {
                l[static_cast<std::size_t>(i)] = rng.next(amp);
                r[static_cast<std::size_t>(i)] = rng.next(amp);
                g[static_cast<std::size_t>(i)] = rng.next(1.0f);
                f[static_cast<std::size_t>(i)] = rng.next(1.0f);
                c[static_cast<std::size_t>(i)] = 1.0f - f[static_cast<std::size_t>(i)];
            }
            if (rep == 3 && n > 4) // ties: the first maximum wins
                l[2] = l[static_cast<std::size_t>(n - 1)] = 2.0f;
            int pa = 0, pb = 0;
            const float a = ck::scalar::peakDetect(l.data(), r.data(), n, pa);
            const float b = ck::vec::peakDetect(l.data(), r.data(), n, pb);
            INFO("n " << n << " rep " << rep);
            CHECK(dsp::bitsOf(a) == dsp::bitsOf(b));
            CHECK(pa == pb);
            std::vector<float> o1(l.size()), o2(l.size()), o3(l.size()), o4(l.size());
            ck::scalar::applyGain(g.data(), l.data(), r.data(), o1.data(), o2.data(), n);
            ck::vec::applyGain(g.data(), l.data(), r.data(), o3.data(), o4.data(), n);
            CHECK(same(o1.data(), o3.data(), n));
            CHECK(same(o2.data(), o4.data(), n));
            auto x1 = l, x2 = l;
            ck::scalar::crossfade(x1.data(), x1.data(), r.data(), c.data(), f.data(), n);
            ck::vec::crossfade(x2.data(), x2.data(), r.data(), c.data(), f.data(), n);
            CHECK(same(x1.data(), x2.data(), n));
        }
    // whole effect: peak/RMS × knee × look-ahead toggles, parameter changes every few blocks
    for (int config = 0; config < 8; ++config)
    {
        INFO("config " << config);
        auto s = std::make_unique<fx::effects::Compressor>();
        auto v = std::make_unique<fx::effects::Compressor>();
        s->prepare(44100.0, N);
        v->prepare(44100.0, N);
        const int detect = config & 1, knee = (config >> 1) & 1, la = (config >> 2) & 1;
        for (auto* e : {s.get(), v.get()})
        {
            e->setParam(0, 0.4f);
            e->setParam(1, 0.3f);
            e->setParam(2, 0.01f);
            e->setParam(3, 0.02f);
            e->setParam(4, 0.1f);
            e->setParam(5, 0.8f);
            e->setOption(fx::effects::Compressor::kOptDetect, detect);
            e->setOption(fx::effects::Compressor::kOptKnee, knee);
            e->setOption(fx::effects::Compressor::kOptLookAhead, la);
            e->reset();
        }
        Noise in;
        for (int b = 0; b < 300; ++b)
        {
            alignas(16) float l1[N], r1[N], l2[N], r2[N];
            const float amp = (b / 30) % 2 == 0 ? 0.9f : 0.02f;
            for (int i = 0; i < N; ++i)
            {
                l1[i] = l2[i] = in.next(amp);
                r1[i] = r2[i] = in.next(amp);
            }
            if (b % 50 == 25)
                for (auto* e : {s.get(), v.get()})
                {
                    e->setParam(0, static_cast<float>(b % 7) / 7.0f);
                    e->setOption(fx::effects::Compressor::kOptLookAhead, (b / 50) % 2);
                }
            s->processScalar(l1, r1);
            v->processVector(l2, r2);
            REQUIRE(same(l1, l2, N));
            REQUIRE(same(r1, r2, N));
        }
    }
}

TEST_CASE("fx.dyn: simd_vs_scalar_ducker — processVector equals the scalar reference bit for bit", "[fx][ducker][simd]")
{
    for (int config = 0; config < 6; ++config)
    {
        INFO("config " << config);
        auto s = std::make_unique<fx::effects::Ducker>();
        auto v = std::make_unique<fx::effects::Ducker>();
        for (auto* e : {s.get(), v.get()})
        {
            e->prepare(44100.0, N);
            e->setParam(0, 0.001f * static_cast<float>(config * 7 + 1));
            e->setParam(1, static_cast<float>(config) / 5.0f);
            e->setParam(2, 0.002f * static_cast<float>(config + 1));
            e->setParam(3, 1.0f - static_cast<float>(config) / 5.0f);
            e->setParam(5, config == 2 ? 0.5f : 1.0f);
            e->setOption(fx::effects::Ducker::kOptSync, config == 5 ? 1 : 0);
            e->reset();
        }
        Noise in;
        for (int b = 0; b < 400; ++b)
        {
            alignas(16) float l1[N], r1[N], l2[N], r2[N];
            for (int i = 0; i < N; ++i)
            {
                l1[i] = l2[i] = in.next(0.9f);
                r1[i] = r2[i] = in.next(0.9f);
            }
            const bool hit = b % 9 == 1 || b % 23 == 4;
            const int off = (b * 13) % 64;
            s->processScalar(l1, r1, 120.0f, hit, off);
            v->processVector(l2, r2, 120.0f, hit, off);
            REQUIRE(same(l1, l2, N));
            REQUIRE(same(r1, r2, N));
        }
    }
}

TEST_CASE("fx.dly: simd_vs_scalar_delay — processVector equals processScalar bit for bit", "[fx][delay][simd]")
{
    for (auto q : {fx::kQuirkProfileSixteen, fx::kQuirkProfileReference})
        compare<fx::InsertDelay>(q, true, 1500,
                                         [](auto& a, auto& b, float* al, float* ar, float* bl, float* br, float bpm)
                                         {
                                             a.processScalar(al, ar, bpm);
                                             b.processVector(bl, br, bpm);
                                         });
}

TEST_CASE("fx.dly: simd_vs_scalar_delayBus — processVector equals processScalar bit for bit", "[fx][delayBus][simd]")
{
    for (auto q : {fx::kQuirkProfileSixteen, fx::kQuirkProfileReference})
        compare<fx::SendDelay>(q, true, 1500,
                                       [](auto& a, auto& b, float* al, float* ar, float* bl, float* br, float bpm)
                                       {
                                           a.processScalar(al, ar, bpm);
                                           b.processVector(bl, br, bpm);
                                       });
}

TEST_CASE("fx.dly: simd_vs_scalar_reverb — processVector equals processScalar bit for bit", "[fx][reverb][simd]")
{
    for (auto q : {fx::kQuirkProfileSixteen, fx::kQuirkProfileReference})
        compare<fx::Reverb>(q, false, 1500,
                                    [](auto& a, auto& b, float* al, float* ar, float* bl, float* br, float)
                                    {
                                        a.processScalar(al, ar);
                                        b.processVector(bl, br);
                                    });
}

TEST_CASE("fx.dly: simd_vs_scalar kernels — stepped filter, all-pass, FDN", "[fx][delay][reverb][simd]")
{
    namespace d = dsp::delay;
    namespace rv = dsp::reverb;
    Noise rng;
    for (auto kind : {d::SteppedIir1::Kind::LowPass, d::SteppedIir1::Kind::HighPass})
    {
        d::SteppedIir1 a, b;
        a.prepare(kind, 44100.0, 1000, kind == d::SteppedIir1::Kind::LowPass ? 2000.0 : 1.0,
                  kind == d::SteppedIir1::Kind::LowPass ? 20000.0 : 1000.0);
        b = a;
        for (int blk = 0; blk < 400; ++blk)
        {
            if (blk % 37 == 0)
            {
                const auto step = static_cast<std::uint32_t>(1 + (rng.bits() % 1000u));
                a.setStep(step);
                b.setStep(step);
            }
            const int n = 1 + static_cast<int>(rng.bits() % 64u);
            alignas(16) float l1[N], r1[N], l2[N], r2[N];
            for (int i = 0; i < n; ++i)
            {
                l1[i] = l2[i] = rng.next(1.0f);
                r1[i] = r2[i] = rng.next(1.0f);
            }
            a.process<false>(l1, r1, n);
            b.process<true>(l2, r2, n);
            REQUIRE(same(l1, l2, n));
            REQUIRE(same(r1, r2, n));
        }
    }
    // The reverb kernels: the diffusion all-pass and the 8-line FDN (fixed lines: block copies; gliding lines: the
    // interpolated read), at full and partial block sizes.
    {
        auto pa = std::make_unique<rv::AllPass>(), pb = std::make_unique<rv::AllPass>();
        auto fa = std::make_unique<rv::Fdn8>(), fb = std::make_unique<rv::Fdn8>();
        const float maxDelay[rv::Fdn8::kLines] = {2200, 1400, 2950, 2000, 2450, 1600, 2650, 1800};
        const float gains[rv::Fdn8::kLines] = {0.0f, 0.5f, 0.5f, 0.5f, 0.0f, 0.5f, 0.5f, 0.5f};
        for (auto* p : {pa.get(), pb.get()})
            p->prepare(301, 0.7f);
        for (auto* f : {fa.get(), fb.get()})
        {
            f->prepare(maxDelay);
            f->setInputGains(gains);
            for (int i = 0; i < rv::Fdn8::kLines; ++i)
                f->setFilter(i, 0.3f, 0.34f);
        }
        float d0[rv::Fdn8::kLines], d1[rv::Fdn8::kLines];
        for (int i = 0; i < rv::Fdn8::kLines; ++i)
            d0[i] = d1[i] = static_cast<float>(static_cast<int>(0.5f * maxDelay[i]));
        for (int blk = 0; blk < 1200; ++blk)
        {
            const int n = blk % 5 == 0 ? 1 + static_cast<int>(rng.bits() % 64u) : N;
            for (int i = 0; i < rv::Fdn8::kLines; ++i)
            {
                d0[i] = d1[i];
                if (i % 2 == 1 || blk % 97 < 20) // odd lines always move (modulated), even ones glide now and then
                    d1[i] = d0[i] + (rng.unit() - 0.5f) * 0.02f * static_cast<float>(n);
                if (d1[i] < 100.0f || d1[i] > maxDelay[i] - 2.0f)
                    d1[i] = 0.5f * maxDelay[i];
            }
            if (blk % 41 == 0)
                for (int i = 0; i < rv::Fdn8::kLines; ++i)
                {
                    const float a = 0.8f * rng.unit(), b = 0.35f * (1.0f - a);
                    fa->setFilter(i, a, b);
                    fb->setFilter(i, a, b);
                }
            alignas(16) float xr[N], l1[N], l2[N], ol1[N], or1[N], ol2[N], or2[N];
            const float amp = blk % 300 < 150 ? 0.5f : 0.0f;
            for (int i = 0; i < n; ++i)
            {
                l1[i] = l2[i] = rng.next(amp);
                xr[i] = rng.next(amp);
            }
            pa->process<false>(l1, n);
            pb->process<true>(l2, n);
            REQUIRE(same(l1, l2, n));
            fa->process<false>(l1, xr, ol1, or1, d0, d1, n);
            fb->process<true>(l2, xr, ol2, or2, d0, d1, n);
            INFO("block " << blk << " n " << n);
            REQUIRE(same(ol1, ol2, n));
            REQUIRE(same(or1, or2, n));
        }
    }
}
