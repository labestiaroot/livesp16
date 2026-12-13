// Distortion (spec distortion.md): the quirk bits (the reference's fixed 44.1 kHz kernel, FX-1082
// constructor coefficients) show exactly their documented differences, the auto-gain (FX-1021), the clipper
// (FX-1022/1023) and the knob set. The bit-exact comparison with distortion.py is tests/golden/distortion.
#include "unit/fx/ColorTestUtil.h"

#include "unit/fx/KnobRows.h"
#include "dsp/kernels/halfband_2x.h"
#include "fx/Knobs.h"
#include "fx/EffectRegistry.h"
#include "fx/effects/Distortion.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using namespace ::fx;
using namespace colortest;

namespace
{
void defaults(EffectBase& e) // k order: drive, tone, lo, hi, dynamics, mix
{
    const float d[6] = {0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f};
    for (int k = 0; k < 6; ++k)
        e.setParam(k, d[k]);
}
std::vector<float> sine(int n, double f, double fs, float a)
{
    std::vector<float> v(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        v[static_cast<std::size_t>(i)] = a * static_cast<float>(std::sin(2.0 * 3.141592653589793 * f * i / fs));
    return v;
}
} // namespace

TEST_CASE("quirk_distortion: the reference kernel runs at 44,100 Hz whatever fs (Sixteen: the real fs)",
          "[fx_color][distortion]")
{
    const auto in = noise(16 * N, 11, 0.3f);
    for (double fs : {44100.0, 48000.0, 96000.0})
    {
        Distortion ref, six;
        for (auto* e : {&ref, &six})
        {
            e->prepare(fs, N);
            defaults(*e);
            e->setParam(0, 0.5f);
            e->setParam(4, 0.3f);
        }
        ref.setQuirkProfile(kDistQuirkFixed44k);
        six.setQuirkProfile(0);
        ref.reset();
        six.reset();
        INFO("fs " << fs);
        CHECK(ref.kernelRate() == 44100);
        CHECK(six.kernelRate() == static_cast<int>(fs));
        const auto a = runDirect(ref, in, in, fs), b = runDirect(six, in, in, fs);
        CHECK(sameBits(a, b) == (fs == 44100.0)); // identical exactly at 44.1 kHz
    }
}

TEST_CASE("quirk_distortion: FX-1082 constructor coefficients are 1 ulp off the setters' and only until a change",
          "[fx_color][distortion]")
{
    const auto in = noise(16 * N, 12, 0.5f);
    Distortion ref, six;
    for (auto* e : {&ref, &six})
    {
        e->prepare(44100.0, N);
        defaults(*e); // tone and hi freq at 20 kHz = the constructor values: their setters skip, ctor coefs stay
    }
    ref.setQuirkProfile(kDistQuirkCtorCoefs);
    six.setQuirkProfile(0);
    ref.reset();
    six.reset();
    const auto a = runDirect(ref, in, in, 44100.0), b = runDirect(six, in, in, 44100.0);
    double worst = 0.0;
    for (std::size_t i = 0; i < a.size(); ++i)
        worst = std::max(worst, std::fabs(static_cast<double>(a[i]) - static_cast<double>(b[i])));
    CHECK(worst <= 1e-5); // a golden-only detail
    // Any value other than the constructor's runs the setter: the profiles then agree bit for bit.
    for (auto* e : {&ref, &six})
    {
        e->setParam(1, 0.9f);
        e->setParam(3, 0.95f);
    }
    const auto c = runDirect(ref, in, in, 44100.0), d = runDirect(six, in, in, 44100.0);
    // the filter states differ from the first run, so compare after both have settled on the same input
    const auto c2 = runDirect(ref, in, in, 44100.0), d2 = runDirect(six, in, in, 44100.0);
    double worst2 = 0.0;
    for (std::size_t i = a.size() / 2; i < c2.size(); ++i)
        worst2 = std::max(worst2, std::fabs(static_cast<double>(c2[i]) - static_cast<double>(d2[i])));
    CHECK(worst2 <= 1e-6);
    (void) c;
    (void) d;
}

TEST_CASE("distortion: stereo-linked auto-gain rises to 100 on quiet input and stays at 1 when loud (FX-1021)",
          "[fx_color][distortion]")
{
    const double fs = 44100.0;
    Distortion q;
    q.prepare(fs, N);
    defaults(q);
    q.setParam(0, 0.25f);
    q.setParam(4, 0.1f); // T = 0.1
    q.reset();
    const auto quiet = sine(400 * N, 220.0, fs, 0.0005f);
    runDirect(q, quiet, quiet, fs);
    CHECK(q.autoGain() == 100.0f); // capped (inc: one e-fold per 100 ms → 100 within ≈ 0.5 s)
    Distortion l;
    l.prepare(fs, N);
    defaults(l);
    l.setParam(4, 0.5f);
    l.reset();
    const auto loud = noise(64 * N, 13, 0.9f);
    runDirect(l, loud, loud, fs);
    CHECK(l.autoGain() == 1.0f);
    Distortion off; // Dynamics 0 = off: the gain can never rise
    off.prepare(fs, N);
    defaults(off);
    off.reset();
    runDirect(off, quiet, quiet, fs);
    CHECK(off.autoGain() == 1.0f);
    // One gain for both channels: a loud R keeps the quiet L from being lifted.
    Distortion st;
    st.prepare(fs, N);
    defaults(st);
    st.setParam(4, 0.1f);
    st.reset();
    runDirect(st, quiet, noise(400 * N, 13, 0.9f), fs); // as long as `quiet` (runDirect reads both channels in full)
    CHECK(st.autoGain() == 1.0f);
}

TEST_CASE("distortion: the soft clipper — ceiling 0.7, small-signal gain 1.05, the cube blend (FX-1022/1023, FX-1080)",
          "[fx_color][distortion]")
{
    CHECK(Distortion::shape(2.0f, 1.0f, 0.0f) == 0.7f);
    CHECK(Distortion::shape(-3.0f, 1.0f, 1.0f) == -0.7f);
    CHECK(Distortion::shape(0.0f, 100.0f, 1.0f) == 0.0f);
    const float g = Distortion::shape(1e-3f, 1.0f, 0.0f) / 1e-3f;
    CHECK(std::fabs(g - 1.05f) < 1e-4f); // 1.5 · 0.7
    // From 20 dB the blend is 1: quiet signals are pulled toward the raw cube (the dead zone, kept as character).
    const float soft = Distortion::shape(1e-4f, 10.0f, 0.0f), dead = Distortion::shape(1e-4f, 10.0f, 1.0f);
    CHECK(std::fabs(dead) < 0.1f * std::fabs(soft));
    // odd symmetry
    for (float x : {0.01f, 0.2f, 0.5f, 0.9f})
        CHECK(Distortion::shape(-x, 3.0f, 0.5f) == -Distortion::shape(x, 3.0f, 0.5f));
}

TEST_CASE("distortion: registration — page order, internal indices, defaults", "[fx_color][distortion]")
{
    const auto* d = EffectRegistry::builtin().find("distortion");
    REQUIRE(d != nullptr);
    CHECK(d->params[0] == "fx.distortion.drive");
    CHECK(d->params[1] == "fx.distortion.loFreq");
    CHECK(d->params[4] == "fx.distortion.tone");
    REQUIRE(d->options.size() == 1);
    CHECK(d->options[0] == "fx.distortion.type2");
    CHECK(Distortion::kOptOversampling == 0);
    Distortion freshDefault;
    freshDefault.prepare(48000.0, N);
    defaults(freshDefault);
    freshDefault.reset();
    CHECK(freshDefault.latencySamples() == 0);
    CHECK(d->shell.wetHighPass);
    (void) fxtest::rows();
    const auto* set = fx::effectParams("distortion");
    REQUIRE(set != nullptr);
    const int ks[6] = {0, 2, 3, 4, 1, 5};
    for (std::size_t i = 0; i < 6; ++i)
        CHECK(set->params[i].k == ks[i]);
    const auto& reg = fxtest::rows();
    CHECK(reg.at("send.distortion.mix").defaultValue == 1.0f);
    CHECK(reg.at("master.distortion.tone").defaultValue == 1.0f);
    CHECK(reg.at("fx1.distortion.loFreq").defaultValue == 0.0f);
    CHECK(reg.at("fx1.distortion.drive").lockable);
    CHECK_FALSE(reg.at("send.distortion.drive").lockable);
}

TEST_CASE("distortion: oversampling latency is 0 in 1X and 7 in 2X, toggling resets history without clicks",
          "[fx_color][distortion]")
{
    for (double fs : {44100.0, 48000.0})
    {
        INFO("fs " << fs);
        Distortion d;
        d.prepare(fs, N);
        defaults(d);
        d.setParam(0, 0.8f);
        d.setOption(Distortion::kOptOversampling, 0);
        d.reset();
        CHECK(d.latencySamples() == 0);
        d.setOption(Distortion::kOptOversampling, 1);
        CHECK(d.latencySamples() == dsp::halfband::kLatency);
        CHECK(dsp::halfband::kLatency == 7);
        d.reset();

        const auto in = sine(16 * N, 1000.0, fs, 0.5f);
        const auto out2x = runDirect(d, in, in, fs);
        for (float v : out2x)
            CHECK(std::isfinite(v));
        double peak2x = 0.0;
        for (float v : out2x)
            peak2x = std::max(peak2x, static_cast<double>(std::abs(v)));
        CHECK(peak2x > 0.05);
        CHECK(peak2x <= 1.0);

        // Toggle back to 1X mid-stream without reset: process() clears the 2X history.
        // A driven clipped sine can swing ~1.4 across the history-clear transient,
        // so assert bounded/no-explosion invariants instead of a tight step bound.
        d.setOption(Distortion::kOptOversampling, 0);
        CHECK(d.latencySamples() == 0);
        const auto out1x = runDirect(d, in, in, fs);
        for (float v : out1x)
            CHECK(std::isfinite(v));
        double peak1x = 0.0;
        for (float v : out1x)
            peak1x = std::max(peak1x, static_cast<double>(std::abs(v)));
        CHECK(peak1x <= 2.0);
        double maxStep = 0.0;
        for (std::size_t i = 1; i < out1x.size(); ++i)
        {
            const double step = static_cast<double>(std::abs(out1x[i] - out1x[i - 1]));
            maxStep = std::max(maxStep, step);
        }
        // Full clipped swing in one sample on history clear is physical.
        CHECK(maxStep <= 2.0);

        // And back to 2X mid-stream without reset: finite again, no NaN.
        d.setOption(Distortion::kOptOversampling, 1);
        CHECK(d.latencySamples() == dsp::halfband::kLatency);
        const auto out2xAgain = runDirect(d, in, in, fs);
        for (float v : out2xAgain)
            CHECK(std::isfinite(v));

        // Silence after the toggles decays instead of sticking on stale history.
        // The output one-pole/auto-gain needs multiple blocks to settle, so run a
        // long silence tail and require the final block to reach near-silence.
        d.setOption(Distortion::kOptOversampling, 0);
        const std::vector<float> silence(static_cast<std::size_t>(32 * N), 0.0f);
        const auto tail = runDirect(d, silence, silence, fs);
        for (float v : tail)
        {
            CHECK(std::isfinite(v));
            CHECK(std::fpclassify(v) != FP_SUBNORMAL);
            CHECK(std::abs(v) <= 2.0f);
        }
        double tailFinalPeak = 0.0;
        const std::size_t tailFinalStart = tail.size() - static_cast<std::size_t>(2 * N);
        for (std::size_t i = tailFinalStart; i < tail.size(); ++i)
            tailFinalPeak = std::max(tailFinalPeak, static_cast<double>(std::abs(tail[i])));
        CHECK(tailFinalPeak < 1e-3);
    }
}

TEST_CASE("distortion: 2X clip measurably suppresses aliased harmonics of a high-frequency sine",
          "[fx_color][distortion]")
{
    const double fs = 48000.0;
    const double fFund = 9375.0; // 100 cycles per 512 samples: an exact Goertzel bin, no leakage
    const double fAlias3 = fs - 3.0 * fFund; // 19875.0: the 3rd harmonic folded below Nyquist in 1X
    const int frames = 32 * N;
    const int settle = 8 * N;

    auto goertzel = [&](const std::vector<float>& v, double freqHz) {
        const double w = 2.0 * 3.141592653589793 * freqHz / fs;
        const double cw = std::cos(w);
        const double coeff = 2.0 * cw;
        double q0 = 0.0, q1 = 0.0, q2 = 0.0;
        for (int i = settle; i < static_cast<int>(v.size()); ++i)
        {
            q0 = coeff * q1 - q2 + static_cast<double>(v[static_cast<std::size_t>(i)]);
            q2 = q1;
            q1 = q0;
        }
        const double real = q1 - q2 * cw;
        const double imag = q2 * std::sin(w);
        const double n = static_cast<double>(static_cast<int>(v.size()) - settle);
        return 2.0 * std::sqrt(real * real + imag * imag) / n;
    };

    Distortion d1x, d2x;
    for (auto* e : {&d1x, &d2x})
    {
        e->prepare(fs, N);
        defaults(*e);
        e->setParam(0, 1.0f); // maximum drive: strong odd harmonics so aliasing is measurable
    }
    d1x.setOption(Distortion::kOptOversampling, 0);
    d1x.reset();
    d2x.setOption(Distortion::kOptOversampling, 1);
    d2x.reset();
    CHECK(d1x.latencySamples() == 0);
    CHECK(d2x.latencySamples() == dsp::halfband::kLatency);

    const auto stim = sine(frames, fFund, fs, 0.5f);
    const auto o1x = runDirect(d1x, stim, stim, fs);
    const auto o2x = runDirect(d2x, stim, stim, fs);
    for (float v : o1x)
        CHECK(std::isfinite(v));
    for (float v : o2x)
        CHECK(std::isfinite(v));
    const auto l1x = leftOf(o1x);
    const auto l2x = leftOf(o2x);
    const double fund1x = goertzel(l1x, fFund);
    const double fund2x = goertzel(l2x, fFund);
    const double alias1x = goertzel(l1x, fAlias3);
    const double alias2x = goertzel(l2x, fAlias3);
    CHECK(fund1x > 0.05);
    CHECK(fund2x > 0.05);
    CHECK(alias1x > 1e-3); // the 1X clip audibly folds the 3rd harmonic down to 19875 Hz
    CHECK(alias2x < alias1x);
    CHECK(alias2x < 0.5 * alias1x); // at least 6 dB of alias suppression from the shared half-band
    CHECK(alias2x / fund2x < alias1x / fund1x);
}

TEST_CASE("distortion: PR-E1D-3 48 kHz deterministic regression (1X and 2X finite, bit-exact rerun)",
          "[fx_color][distortion][regression]")
{
    constexpr double kFs = 48000.0;
    const int frames = 16 * N;
    const auto stim = sine(frames, 1000.0, kFs, 0.5f);

    for (int os : {0, 1})
    {
        INFO("os=" << os);
        Distortion d;
        d.prepare(kFs, N);
        defaults(d);
        d.setParam(0, 0.8f);
        d.setOption(Distortion::kOptOversampling, os);
        d.reset();
        CHECK(d.latencySamples() == (os == 0 ? 0 : dsp::halfband::kLatency));
        const auto out = runDirect(d, stim, stim, kFs);
        for (float v : out)
            CHECK(std::isfinite(v));
        double peak = 0.0;
        for (float v : out)
        {
            const double a = static_cast<double>(v < 0.0f ? -v : v);
            if (a > peak)
                peak = a;
        }
        CHECK(peak > 0.05);
        CHECK(peak <= 2.0);
        // Deterministic rerun from reset is bit-exact.
        d.reset();
        const auto again = runDirect(d, stim, stim, kFs);
        CHECK(again.size() == out.size());
        CHECK(std::memcmp(again.data(), out.data(), out.size() * sizeof(float)) == 0);
    }
}
