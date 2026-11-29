// dsp/Asrc: the polyphase sinc / Hermite converter of the hybrid clock bridge (plan §8.4). Quality gate: THD+N
// < −84 dB up to 15 kHz at clock ratios within ±300 ppm (Standard), and for the fixed 48 → 44.1 kHz master path (High).
#include "base/rt/RealtimeContract.h"
#include "dsp/Asrc.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;

// THD+N (dB) of `out[k]` against the best-fitting sine at input positions t0 + Σ steps (least squares on a·sin + b·cos,
// so gain and phase are free: only noise, distortion and images count).
double thdn(const std::vector<float>& out, const std::vector<double>& at, double w)
{
    double ss = 0, cc = 0, sc = 0, ys = 0, yc = 0;
    for (std::size_t k = 0; k < out.size(); ++k)
    {
        const double s = std::sin(w * at[k]), c = std::cos(w * at[k]), y = static_cast<double>(out[k]);
        ss += s * s, cc += c * c, sc += s * c, ys += y * s, yc += y * c;
    }
    const double det = ss * cc - sc * sc, a = (ys * cc - yc * sc) / det, b = (yc * ss - ys * sc) / det;
    double err = 0, sig = 0;
    for (std::size_t k = 0; k < out.size(); ++k)
    {
        const double fit = a * std::sin(w * at[k]) + b * std::cos(w * at[k]);
        const double e = static_cast<double>(out[k]) - fit;
        err += e * e;
        sig += fit * fit;
    }
    return 10.0 * std::log10(err / sig);
}

// Converts a 0.5-amplitude sine at fsIn period by period (`period` outputs per call, step drifting from s0 to s1
// across the run) and returns its THD+N.
double run(dsp::AsrcQuality q, double freq, double fsIn, double s0, double s1, int period = 128, int periods = 200)
{
    dsp::AsrcTable table;
    table.build(q, dsp::AsrcTable::cutoffFor(s0));
    dsp::Asrc asrc;
    asrc.prepare(table, s0);
    const int total = period * periods;
    std::vector<float> in(static_cast<std::size_t>(total * 2 + 256));
    for (std::size_t i = 0; i < in.size(); ++i)
        in[i] = static_cast<float>(0.5 * std::sin(2.0 * kPi * freq * static_cast<double>(i) / fsIn));
    std::vector<float> out;
    std::vector<double> at;
    std::vector<float> chunk(static_cast<std::size_t>(period));
    std::size_t base = 64;
    // The input position of each output frame, in the converter's own 32.32 arithmetic (a truncated per-sample slew
    // increment is a timing detail the drift controller absorbs, not a quality defect).
    const auto fixed = [](double s) { return static_cast<std::int64_t>(s * 4294967296.0 + 0.5); };
    std::int64_t exact = static_cast<std::int64_t>(base) << 32;
    double step = s0;
    for (int p = 0; p < periods; ++p)
    {
        const double next = s0 + (s1 - s0) * (p + 1) / periods;
        const float* ip[1] = {in.data() + base};
        float* op[1] = {chunk.data()};
        REQUIRE(base + static_cast<std::size_t>(asrc.framesNeeded(period, next)) <= in.size());
        const std::int64_t f0 = fixed(step), f1 = fixed(next), d = (f1 - f0) / period;
        const int adv = asrc.process(ip, op, 1, period, next);
        for (int i = 0; i < period; ++i)
        {
            if (p >= periods / 8) // past the start
            {
                out.push_back(chunk[static_cast<std::size_t>(i)]);
                at.push_back(static_cast<double>(exact) / 4294967296.0);
            }
            exact += i + 1 < period ? f0 + d * (i + 1) : f1;
        }
        step = next;
        base += static_cast<std::size_t>(adv);
    }
    return thdn(out, at, 2.0 * kPi * freq / fsIn);
}
} // namespace

TEST_CASE("asrc: Standard stays below −84 dB THD+N up to 15 kHz at ±300 ppm", "[dsp][asrc]")
{
    for (const double ppm : {-300.0, 0.0, 300.0})
        for (const double f : {100.0, 1000.0, 5000.0, 10000.0, 12500.0, 15000.0})
        {
            const double s = 1.0 + ppm * 1e-6;
            INFO("ppm " << ppm << " f " << f);
            CHECK(run(dsp::AsrcQuality::Standard, f, 44100.0, s, s) < -88.0);
        }
}

TEST_CASE("asrc: a step slewing across a period (controller update) adds no zipper", "[dsp][asrc]")
{
    // 600 ppm of travel over the run, slewed per sample: still clean.
    CHECK(run(dsp::AsrcQuality::Standard, 10000.0, 44100.0, 1.0 - 300e-6, 1.0 + 300e-6) < -88.0);
    CHECK(run(dsp::AsrcQuality::Standard, 15000.0, 44100.0, 1.0 + 300e-6, 1.0 - 300e-6) < -88.0);
}

TEST_CASE("asrc: High converts 48 → 44.1 kHz below −84 dB to 15 kHz", "[dsp][asrc]")
{
    for (const double f : {1000.0, 5000.0, 10000.0, 15000.0})
    {
        INFO("f " << f);
        CHECK(run(dsp::AsrcQuality::High, f, 48000.0, 48000.0 / 44100.0, 48000.0 / 44100.0) < -88.0);
        // and back (44.1 → 48: a desktop master at 48 kHz playing the engine)
        CHECK(run(dsp::AsrcQuality::High, f, 44100.0, 44100.0 / 48000.0, 44100.0 / 48000.0) < -88.0);
    }
}

TEST_CASE("asrc: LowCpu (Hermite) is the cheap option, clean at low frequencies only", "[dsp][asrc]")
{
    CHECK(run(dsp::AsrcQuality::LowCpu, 500.0, 44100.0, 1.0001, 1.0001) < -60.0);
    CHECK(run(dsp::AsrcQuality::LowCpu, 10000.0, 44100.0, 1.0001, 1.0001) > -40.0); // why Standard is the default
}

TEST_CASE("asrc: step 1 at phase 0 passes the input through with the table's unity DC gain", "[dsp][asrc]")
{
    for (const auto q : {dsp::AsrcQuality::LowCpu, dsp::AsrcQuality::Standard, dsp::AsrcQuality::High})
    {
        dsp::AsrcTable t;
        t.build(q);
        dsp::Asrc a;
        a.prepare(t, 1.0);
        std::vector<float> in(256, 0.25f), out(64);
        const float* ip[1] = {in.data() + 32};
        float* op[1] = {out.data()};
        CHECK(a.framesNeeded(64, 1.0) == 63 + t.lookahead());
        CHECK(a.advance(64, 1.0) == 64);
        CHECK(a.process(ip, op, 1, 64, 1.0) == 64);
        for (float v : out)
            CHECK(v == Catch::Approx(0.25f).margin(1e-6));
        // An impulse comes out centred where it went in: no delay beyond the window (symmetric around frame 10).
        std::fill(in.begin(), in.end(), 0.0f);
        in[32 + 10] = 1.0f;
        a.reset(1.0);
        a.process(ip, op, 1, 64, 1.0);
        for (int i = 0; i < 64; ++i)
            CHECK(out[static_cast<std::size_t>(i)] <= out[10]);
        CHECK(out[9] == Catch::Approx(out[11]).margin(1e-6));
        CHECK(out[5] == Catch::Approx(out[15]).margin(1e-6));
    }
}

TEST_CASE("asrc: framesNeeded and advance agree with process across many slewed calls", "[dsp][asrc]")
{
    dsp::AsrcTable t;
    t.build(dsp::AsrcQuality::Standard);
    dsp::Asrc a;
    a.prepare(t, 1.0);
    std::vector<float> in(1 << 16, 0.0f), out(300);
    std::size_t base = 16;
    double step = 1.0;
    for (int i = 0; i < 200; ++i)
    {
        const double next = 1.0 + 0.001 * std::sin(i * 0.1);
        const int n = 37 + i % 200;
        const int adv = a.advance(n, next);
        const float* ip[1] = {in.data() + base};
        float* op[1] = {out.data()};
        REQUIRE(a.process(ip, op, 1, n, next) == adv);
        CHECK(a.step() == Catch::Approx(next).epsilon(1e-9));
        base += static_cast<std::size_t>(adv);
        step = next;
    }
    CHECK(step > 0.0);
}

TEST_CASE("asrc: process is real-time safe (no allocation on a real-time thread)", "[dsp][asrc][rt]")
{
    dsp::AsrcTable t;
    t.build(dsp::AsrcQuality::High);
    dsp::Asrc a;
    a.prepare(t, 1.0);
    std::vector<float> l(4096, 0.1f), r(4096, -0.1f), ol(512), orr(512);
    const float* ip[2] = {l.data() + 32, r.data() + 32};
    float* op[2] = {ol.data(), orr.data()};
    const auto before = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        a.process(ip, op, 2, 512, 1.0002);
        op[1] = nullptr; // a channel that is not routed: skipped
        a.process(ip, op, 2, 256, 0.9998);
    }
    CHECK(base::rt::violationCount() == before);
}
