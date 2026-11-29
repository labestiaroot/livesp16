// The mixer's block kernels (engine/mix/StripKernels, one F32x4 source for NEON / SSE2 / scalar) against a plain
// per-frame reference written here: strip outputs and buses are bit-identical (same operations, same order, no FMA);
// meter peaks are exact, sums of squares agree to float rounding (four partial sums against a sequential sum).
#include "unit/engine/MixerTestUtil.h"

#include "engine/mix/StripKernels.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <memory>

namespace k = engine::mix::kernels;
using mixertest::kN;

namespace
{
struct Buffers
{
    alignas(16) float l[kN], r[kN], mainL[kN], mainR[kN], sendL[kN], sendR[kN], gains[k::kLanes * kN], mute[kN];
};

void fill(Buffers& b, mixertest::Noise& n)
{
    for (int i = 0; i < kN; ++i)
    {
        b.l[i] = n.next(0.9f);
        b.r[i] = n.next(0.9f);
        b.mainL[i] = n.next(0.5f);
        b.mainR[i] = n.next(0.5f);
        b.sendL[i] = n.next(0.5f);
        b.sendR[i] = n.next(0.5f);
        b.mute[i] = 0.5f + 0.5f * n.next();
    }
    for (float& g : b.gains)
        g = 1.0f + n.next();
}

bool same(const float* a, const float* b, int n = kN) { return std::memcmp(a, b, sizeof(float) * static_cast<std::size_t>(n)) == 0; }

k::StereoMeter refMeter(const float* l, const float* r, int n)
{
    k::StereoMeter m;
    for (int i = 0; i < n; ++i)
    {
        m.peakL = std::max(m.peakL, std::fabs(l[i]));
        m.peakR = std::max(m.peakR, std::fabs(r[i]));
        m.sumL += l[i] * l[i];
        m.sumR += r[i] * r[i];
    }
    return m;
}

// pan → mute → send tap (copy × send) → fader → main, one rounding per multiply, in the kernel's order
k::StereoMeter refStrip(const k::StripArgs& a, int n)
{
    for (int i = 0; i < n; ++i)
    {
        const auto g = [&](int lane) { return a.rampGains ? a.gains[lane * n + i] : a.gains[lane]; };
        float xl = a.l[i] * g(k::PanL), xr = a.r[i] * g(k::PanR);
        if (a.mute)
        {
            xl = xl * a.mute[i];
            xr = xr * a.mute[i];
        }
        if (a.sendL)
        {
            a.sendL[i] = a.sendL[i] + xl * g(k::Send);
            a.sendR[i] = a.sendR[i] + xr * g(k::Send);
        }
        xl = xl * g(k::Fader);
        xr = xr * g(k::Fader);
        a.l[i] = xl;
        a.r[i] = xr;
        a.mainL[i] = a.mainL[i] + xl;
        a.mainR[i] = a.mainR[i] + xr;
    }
    return refMeter(a.l, a.r, n);
}

void refRampFill(const k::Ramp4& s, float* out, float* accOut, int n)
{
    for (int lane = 0; lane < k::kLanes; ++lane)
    {
        float acc = s.cur[lane];
        for (int i = 0; i < n; ++i)
        {
            out[lane * n + i] = i >= s.end[lane] ? s.target[lane] : acc;
            if (i >= s.start[lane] && i < s.end[lane])
                acc = acc + s.step[lane];
        }
        accOut[lane] = acc;
    }
}

void checkMeter(const k::StereoMeter& a, const k::StereoMeter& b)
{
    CHECK(a.peakL == b.peakL);
    CHECK(a.peakR == b.peakR);
    CHECK(a.sumL == Catch::Approx(b.sumL).epsilon(1e-5));
    CHECK(a.sumR == Catch::Approx(b.sumR).epsilon(1e-5));
}
} // namespace

TEST_CASE("mix.kernels: the strip kernel's 8 variants match the per-frame reference bit for bit", "[mixer][kernels]")
{
    mixertest::Noise noise;
    for (int variant = 0; variant < 8; ++variant)
    {
        const bool ramp = (variant & 1) != 0, mute = (variant & 2) != 0, send = (variant & 4) != 0;
        INFO("ramp " << ramp << " mute " << mute << " send " << send);
        auto a = std::make_unique<Buffers>(), b = std::make_unique<Buffers>();
        fill(*a, noise);
        *b = *a;
        auto args = [&](Buffers& x) {
            k::StripArgs s;
            s.l = x.l;
            s.r = x.r;
            s.mainL = x.mainL;
            s.mainR = x.mainR;
            s.sendL = send ? x.sendL : nullptr;
            s.sendR = send ? x.sendR : nullptr;
            s.mute = mute ? x.mute : nullptr;
            s.gains = x.gains;
            s.rampGains = ramp;
            return s;
        };
        const auto ma = refStrip(args(*a), kN);
        const auto mb = k::strip(args(*b), kN);
        CHECK(same(a->l, b->l));
        CHECK(same(a->r, b->r));
        CHECK(same(a->mainL, b->mainL));
        CHECK(same(a->mainR, b->mainR));
        CHECK(same(a->sendL, b->sendL));
        CHECK(same(a->sendR, b->sendR));
        checkMeter(ma, mb);
    }
}

TEST_CASE("mix.kernels: unity sum, ramp fill (both paths) and meters match the reference", "[mixer][kernels]")
{
    mixertest::Noise noise;
    auto a = std::make_unique<Buffers>(), b = std::make_unique<Buffers>();
    fill(*a, noise);
    *b = *a;
    for (int i = 0; i < kN; ++i)
    {
        a->mainL[i] += a->l[i];
        a->mainR[i] += a->r[i];
    }
    checkMeter(refMeter(a->l, a->r, kN), k::unity(b->l, b->r, b->mainL, b->mainR, kN));
    CHECK(same(a->mainL, b->mainL));
    CHECK(same(a->mainR, b->mainR));
    checkMeter(refMeter(a->l, a->r, kN), k::meter(a->l, a->r, kN));

    // Ramp lanes: idle, ramping through the block, starting mid-block, ending mid-block (the general path).
    k::Ramp4 s {};
    const std::array<std::array<int, 2>, 4> spans {{{0, 0}, {0, 65}, {20, 65}, {5, 37}}};
    for (int lane = 0; lane < k::kLanes; ++lane)
    {
        s.cur[lane] = 1.0f - 0.1f * static_cast<float>(lane);
        s.target[lane] = 0.3f;
        s.step[lane] = (s.target[lane] - s.cur[lane]) * engine::mix::GainRamp::kInv;
        s.start[lane] = spans[static_cast<std::size_t>(lane)][0];
        s.end[lane] = spans[static_cast<std::size_t>(lane)][1];
    }
    s.step[0] = 0.0f;
    s.target[0] = s.cur[0];
    alignas(16) float outA[k::kLanes * kN], outB[k::kLanes * kN], accA[4], accB[4];
    refRampFill(s, outA, accA, kN);
    k::rampFill(s, outB, accB, kN);
    CHECK(same(outA, outB, k::kLanes * kN));
    CHECK(same(accA, accB, 4));
    // the fast path (every lane idle or ramping through the whole block) gives the reference's values
    k::Ramp4 w = s;
    w.start[1] = w.start[2] = w.start[3] = 0;
    w.end[1] = w.end[2] = w.end[3] = kN + 1;
    refRampFill(w, outA, accA, kN);
    k::rampFill(w, outB, accB, kN);
    CHECK(same(outA, outB, k::kLanes * kN));
    CHECK(same(accA, accB, 4));
    // lane 3 ends at frame 37: from there it is exactly the target; lane 2 holds until frame 20, then steps
    refRampFill(s, outA, accA, kN);
    CHECK(outA[3 * kN + 36] != 0.3f);
    CHECK(outA[3 * kN + 37] == 0.3f);
    CHECK(outA[2 * kN + 20] == s.cur[2]);
    CHECK(outA[2 * kN + 21] == s.cur[2] + s.step[2]);
}
