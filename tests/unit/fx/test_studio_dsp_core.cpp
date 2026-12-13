// Forensic DSP unit tests for the 6 SP16:LIVE Studio DSP devices: Utility, StudioEq, StudioComp, AutoFilter,
// Saturator, and MasterLimiter across 44.1 / 48 / 96 kHz under APP_RT_CHECKS (zero RT heap allocations).
#include "unit/fx/FxTestUtil.h"

#include "base/rt/RealtimeContract.h"
#include "fx/effects/AutoFilter.h"
#include "fx/effects/MasterLimiter.h"
#include "fx/effects/Saturator.h"
#include "fx/effects/StudioComp.h"
#include "fx/effects/StudioEq.h"
#include "fx/effects/Utility.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>
#include <vector>

using namespace fx;
using namespace fx::effects;

namespace
{
constexpr int N = base::kBlockFrames;
constexpr double kPi = 3.14159265358979323846;
constexpr double kRates[] = {44100.0, 48000.0, 96000.0};

std::vector<float> makeSine(int frames, double freqHz, double fs, float amp = 1.0f, double phase = 0.0)
{
    std::vector<float> out(static_cast<std::size_t>(frames));
    const double w = 2.0 * kPi * freqHz / fs;
    for (int i = 0; i < frames; ++i)
        out[static_cast<std::size_t>(i)] = amp * static_cast<float>(std::sin(w * static_cast<double>(i) + phase));
    return out;
}

double rms(const std::vector<float>& v, int start = 0)
{
    double sum = 0.0;
    const int n = static_cast<int>(v.size()) - start;
    if (n <= 0)
        return 0.0;
    for (int i = start; i < static_cast<int>(v.size()); ++i)
    {
        const double x = static_cast<double>(v[static_cast<std::size_t>(i)]);
        sum += x * x;
    }
    return std::sqrt(sum / static_cast<double>(n));
}

float peakAbs(const std::vector<float>& v, int start = 0)
{
    float m = 0.0f;
    for (int i = start; i < static_cast<int>(v.size()); ++i)
        m = std::max(m, std::abs(v[static_cast<std::size_t>(i)]));
    return m;
}

double mean(const std::vector<float>& v, int start = 0)
{
    double sum = 0.0;
    const int n = static_cast<int>(v.size()) - start;
    if (n <= 0)
        return 0.0;
    for (int i = start; i < static_cast<int>(v.size()); ++i)
        sum += static_cast<double>(v[static_cast<std::size_t>(i)]);
    return sum / static_cast<double>(n);
}

double goertzelMag(const std::vector<float>& v, double freqHz, double fs, int start = 0)
{
    const int n = static_cast<int>(v.size()) - start;
    if (n <= 0)
        return 0.0;
    const double w = 2.0 * kPi * freqHz / fs;
    const double cw = std::cos(w);
    const double coeff = 2.0 * cw;
    double q0 = 0.0, q1 = 0.0, q2 = 0.0;
    for (int i = start; i < static_cast<int>(v.size()); ++i)
    {
        q0 = coeff * q1 - q2 + static_cast<double>(v[static_cast<std::size_t>(i)]);
        q2 = q1;
        q1 = q0;
    }
    const double real = q1 - q2 * cw;
    const double imag = q2 * std::sin(w);
    return 2.0 * std::sqrt(real * real + imag * imag) / static_cast<double>(n);
}

struct StereoOut
{
    std::vector<float> l;
    std::vector<float> r;
};

StereoOut runStereo(EffectBase& e, const std::vector<float>& inL, const std::vector<float>& inR, double fs,
                    double bpm = 120.0, const std::vector<float>* scL = nullptr,
                    const std::vector<float>* scR = nullptr)
{
    REQUIRE(inL.size() == inR.size());
    REQUIRE(inL.size() % N == 0);
    const int blocks = static_cast<int>(inL.size()) / N;
    StereoOut out{inL, inR};
    ProcessContext ctx = fxtest::context(fs, bpm);
    ctx.transportRunning = true;
    alignas(16) float bl[N], br[N], sl[N], sr[N];
    base::rt::ScopedRealtimeThread rt;
    for (int b = 0; b < blocks; ++b)
    {
        const std::size_t off = static_cast<std::size_t>(b * N);
        std::memcpy(bl, inL.data() + off, sizeof(bl));
        std::memcpy(br, inR.data() + off, sizeof(br));
        if (scL != nullptr && scR != nullptr)
        {
            std::memcpy(sl, scL->data() + off, sizeof(sl));
            std::memcpy(sr, scR->data() + off, sizeof(sr));
            ctx.sidechainL = sl;
            ctx.sidechainR = sr;
        }
        else
        {
            ctx.sidechainL = nullptr;
            ctx.sidechainR = nullptr;
        }
        e.process(bl, br, ctx);
        std::memcpy(out.l.data() + off, bl, sizeof(bl));
        std::memcpy(out.r.data() + off, br, sizeof(br));
    }
    return out;
}

bool allFinite(const StereoOut& out)
{
    for (std::size_t i = 0; i < out.l.size(); ++i)
        if (! std::isfinite(out.l[i]) || ! std::isfinite(out.r[i]))
            return false;
    return true;
}

double hzToLog01(double hz, double fMin, double fMax)
{
    return std::log(hz / fMin) / std::log(fMax / fMin);
}
} // namespace

TEST_CASE("fx.studio.utility: gain, M/S width, bass mono, balance, phase invert, DC filter across sample rates",
          "[fx][studio][utility]")
{
    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        Utility u;
        u.prepare(fs, N);
        CHECK(u.latencySamples() == 0);

        const int frames = 8 * N;
        const auto s1k = makeSine(frames, 1000.0, fs, 0.4f);

        // Gain dB scaling: 0 dB, -6 dB, +6 dB
        struct GainCase
        {
            float p0;
            double expectedLin;
        };
        for (const auto& gc : {GainCase{5.0f / 7.0f, 1.0}, GainCase{54.0f / 84.0f, std::pow(10.0, -6.0 / 20.0)},
                               GainCase{66.0f / 84.0f, std::pow(10.0, 6.0 / 20.0)}})
        {
            u.setParam(0, gc.p0);
            u.reset();
            const auto out = runStereo(u, s1k, s1k, fs);
            CHECK(allFinite(out));
            CHECK(rms(out.l, N) == Catch::Approx(rms(s1k, N) * gc.expectedLin).margin(1e-4));
            CHECK(u.telemetry(Utility::kTelInputPeak) == Catch::Approx(0.4).margin(0.01));
            CHECK(u.telemetry(Utility::kTelOutputPeak) == Catch::Approx(0.4 * gc.expectedLin).margin(0.02));
        }
        u.setParam(0, 5.0f / 7.0f);

        // M/S Width: 0% mono (L == R) and 200% widened stereo difference
        const auto s2k = makeSine(frames, 2000.0, fs, 0.3f, 0.7);
        u.setParam(1, 0.0f); // 0%
        u.reset();
        const auto mono = runStereo(u, s1k, s2k, fs);
        for (int i = 0; i < frames; ++i)
            CHECK(std::abs(mono.l[static_cast<std::size_t>(i)] - mono.r[static_cast<std::size_t>(i)]) <= 1e-6f);

        std::vector<float> diff100(static_cast<std::size_t>(frames));
        std::vector<float> diff200(static_cast<std::size_t>(frames));
        u.setParam(1, 0.5f); // 100%
        u.reset();
        const auto w100 = runStereo(u, s1k, s2k, fs);
        u.setParam(1, 1.0f); // 200%
        u.reset();
        const auto w200 = runStereo(u, s1k, s2k, fs);
        for (int i = 0; i < frames; ++i)
        {
            const auto idx = static_cast<std::size_t>(i);
            diff100[idx] = 0.5f * (w100.l[idx] - w100.r[idx]);
            diff200[idx] = 0.5f * (w200.l[idx] - w200.r[idx]);
        }
        CHECK(rms(diff200, N) == Catch::Approx(2.0 * rms(diff100, N)).margin(1e-4));
        u.setParam(1, 0.5f);

        // Bass Mono (type2 = 1): attenuates 60 Hz Side energy, preserves 2 kHz Side energy
        const int settleFrames = static_cast<int>(std::ceil(0.35 * fs / N)) * N;
        const int settleStart = settleFrames - 8 * N;
        const auto loL = makeSine(settleFrames, 60.0, fs, 0.5f);
        auto loR = loL;
        for (float& x : loR)
            x = -x;
        const auto hiL = makeSine(settleFrames, 2000.0, fs, 0.5f);
        auto hiR = hiL;
        for (float& x : hiR)
            x = -x;

        u.setParam(2, 0.75f); // 200 Hz
        u.setOption(Utility::kOptBassMono, 1);
        u.reset();
        const auto bmLo = runStereo(u, loL, loR, fs);
        u.reset();
        const auto bmHi = runStereo(u, hiL, hiR, fs);
        std::vector<float> sideLo(static_cast<std::size_t>(settleFrames));
        std::vector<float> sideHi(static_cast<std::size_t>(settleFrames));
        for (int i = 0; i < settleFrames; ++i)
        {
            const auto idx = static_cast<std::size_t>(i);
            sideLo[idx] = 0.5f * (bmLo.l[idx] - bmLo.r[idx]);
            sideHi[idx] = 0.5f * (bmHi.l[idx] - bmHi.r[idx]);
        }
        CHECK(rms(sideLo, settleStart) < 0.12 * rms(loL, settleStart));
        CHECK(rms(sideHi, settleStart) > 0.90 * rms(hiL, settleStart));
        u.setOption(Utility::kOptBassMono, 0);

        // Balance L/R panning
        u.setParam(3, 0.0f); // 100% L
        u.reset();
        const auto panL = runStereo(u, s1k, s1k, fs);
        CHECK(rms(panL.l, N) == Catch::Approx(rms(s1k, N)).margin(1e-4));
        CHECK(peakAbs(panL.r, N) <= 1e-6f);

        u.setParam(3, 1.0f); // 100% R
        u.reset();
        const auto panR = runStereo(u, s1k, s1k, fs);
        CHECK(peakAbs(panR.l, N) <= 1e-6f);
        CHECK(rms(panR.r, N) == Catch::Approx(rms(s1k, N)).margin(1e-4));
        u.setParam(3, 0.5f);

        // Phase invert (type1 = 0..3)
        for (int mode = 0; mode < 4; ++mode)
        {
            u.setOption(Utility::kOptPhase, mode);
            u.reset();
            const auto ph = runStereo(u, s1k, s2k, fs);
            const float expL = (mode == 1 || mode == 3) ? -1.0f : 1.0f;
            const float expR = (mode == 2 || mode == 3) ? -1.0f : 1.0f;
            for (int i = 0; i < frames; ++i)
            {
                const auto idx = static_cast<std::size_t>(i);
                CHECK(ph.l[idx] == Catch::Approx(expL * s1k[idx]).margin(1e-6));
                CHECK(ph.r[idx] == Catch::Approx(expR * s2k[idx]).margin(1e-6));
            }
        }
        u.setOption(Utility::kOptPhase, 0);

        // DC filter (dcFilter >= 0.5) removes DC offset while preserving AC
        const int dcFrames = static_cast<int>(std::ceil(0.55 * fs / N)) * N;
        const int dcTail = dcFrames - 8 * N;
        auto dcIn = makeSine(dcFrames, 1000.0, fs, 0.2f);
        for (float& x : dcIn)
            x += 0.5f;

        u.setParam(4, 0.0f);
        u.reset();
        const auto dcOff = runStereo(u, dcIn, dcIn, fs);
        CHECK(mean(dcOff.l, dcTail) == Catch::Approx(0.5).margin(0.01));

        u.setParam(4, 0.75f);
        u.reset();
        const auto dcOn = runStereo(u, dcIn, dcIn, fs);
        CHECK(std::abs(mean(dcOn.l, dcTail)) < 0.02);
        CHECK(goertzelMag(dcOn.l, 1000.0, fs, dcTail) == Catch::Approx(0.2).margin(0.01));
    }
}

TEST_CASE("fx.studio.eq: stereo shelves/peak+Q, Mid/Side separation, 12/24 dB low-cut, and smooth sweeps",
          "[fx][studio][studioEq]")
{
    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        StudioEq eq;
        eq.prepare(fs, N);
        CHECK(eq.latencySamples() == 0);

        const int frames = static_cast<int>(std::ceil(0.25 * fs / N)) * N;
        const int tail = frames - 8 * N;
        const auto s30 = makeSine(frames, 30.0, fs, 0.2f);
        const auto s40 = makeSine(frames, 40.0, fs, 0.2f);
        const auto s80 = makeSine(frames, 80.0, fs, 0.2f);
        const auto s1k = makeSine(frames, 1000.0, fs, 0.2f);
        const auto s1500 = makeSine(frames, 1500.0, fs, 0.2f);
        const auto s8k = makeSine(frames, 8000.0, fs, 0.2f);

        // Low shelf @ 100 Hz boost/cut (40 Hz is well inside the shelf plateau)
        eq.setParam(1, static_cast<float>(hzToLog01(100.0, 30.0, 500.0)));
        eq.setParam(0, 1.0f); // +18 dB
        eq.reset();
        const auto loBoost = runStereo(eq, s40, s40, fs);
        const auto loBoostHi = runStereo(eq, s8k, s8k, fs);
        CHECK(rms(loBoost.l, tail) > 5.5 * rms(s40, tail));
        CHECK(rms(loBoostHi.l, tail) == Catch::Approx(rms(s8k, tail)).margin(0.03));

        eq.setParam(0, 0.0f); // -18 dB
        eq.reset();
        const auto loCut = runStereo(eq, s40, s40, fs);
        CHECK(rms(loCut.l, tail) < 0.2 * rms(s40, tail));
        eq.setParam(0, 0.5f);

        // Mid peak @ 1 kHz boost/cut + Q bandwidth
        eq.setParam(2, static_cast<float>(hzToLog01(1000.0, 150.0, 8000.0)));
        eq.setParam(3, 1.0f); // +18 dB
        eq.setParam(4, 0.5f);
        eq.reset();
        const auto midBoost = runStereo(eq, s1k, s1k, fs);
        CHECK(rms(midBoost.l, tail) > 5.0 * rms(s1k, tail));

        eq.setParam(3, 0.0f); // -18 dB
        eq.reset();
        const auto midCut = runStereo(eq, s1k, s1k, fs);
        CHECK(rms(midCut.l, tail) < 0.2 * rms(s1k, tail));

        eq.setParam(3, 0.85f);
        eq.setParam(4, 0.05f); // wide Q
        eq.reset();
        const auto wideOffCenter = runStereo(eq, s1500, s1500, fs);
        eq.setParam(4, 0.95f); // narrow Q
        eq.reset();
        const auto narrowOffCenter = runStereo(eq, s1500, s1500, fs);
        CHECK(rms(wideOffCenter.l, tail) > rms(narrowOffCenter.l, tail));
        eq.setParam(3, 0.5f);
        eq.setParam(4, 0.343f);

        // High shelf boost/cut (tested at 8 kHz)
        eq.setParam(5, 1.0f); // +18 dB
        eq.reset();
        const auto hiBoost = runStereo(eq, s8k, s8k, fs);
        const auto hiBoostLo = runStereo(eq, s80, s80, fs);
        CHECK(rms(hiBoost.l, tail) > 4.5 * rms(s8k, tail));
        CHECK(rms(hiBoostLo.l, tail) == Catch::Approx(rms(s80, tail)).margin(0.03));

        eq.setParam(5, 0.0f); // -18 dB
        eq.reset();
        const auto hiCut = runStereo(eq, s8k, s8k, fs);
        CHECK(rms(hiCut.l, tail) < 0.25 * rms(s8k, tail));
        eq.setParam(5, 0.5f);

        // Mid/Side mode (type1 = 1): low_* filters Mid (ch 0), mid_ & high_ filter Side (ch 1)
        eq.setOption(StudioEq::kOptChannelMode, 1);
        eq.setParam(0, 0.85f); // lowGain boost (Mid)
        eq.setParam(3, 0.15f); // midGain cut (Side)
        eq.reset();

        auto negS80 = s80;
        auto negS1k = s1k;
        for (std::size_t i = 0; i < negS80.size(); ++i)
        {
            negS80[i] = -negS80[i];
            negS1k[i] = -negS1k[i];
        }
        const auto msMid80 = runStereo(eq, s80, s80, fs);        // pure Mid @ 80 Hz -> boosted
        eq.reset();
        const auto msSide80 = runStereo(eq, s80, negS80, fs);    // pure Side @ 80 Hz -> lowGain doesn't touch Side
        eq.reset();
        const auto msMid1k = runStereo(eq, s1k, s1k, fs);        // pure Mid @ 1 kHz -> midGain doesn't touch Mid
        eq.reset();
        const auto msSide1k = runStereo(eq, s1k, negS1k, fs);    // pure Side @ 1 kHz -> cut

        CHECK(rms(msMid80.l, tail) > 2.5 * rms(s80, tail));
        CHECK(rms(msSide80.l, tail) == Catch::Approx(rms(s80, tail)).margin(0.03));
        CHECK(rms(msMid1k.l, tail) == Catch::Approx(rms(s1k, tail)).margin(0.03));
        CHECK(rms(msSide1k.l, tail) < 0.4 * rms(s1k, tail));

        // Low-Cut (type2 = 0, 1, 2 -> OFF, 12 dB/oct, 24 dB/oct) in Stereo mode
        eq.setOption(StudioEq::kOptChannelMode, 0);
        eq.setParam(0, 0.5f);
        eq.setParam(3, 0.5f);
        eq.setOption(StudioEq::kOptLowCut, 0);
        eq.reset();
        const auto lc0_30 = runStereo(eq, s30, s30, fs);
        eq.setOption(StudioEq::kOptLowCut, 1);
        eq.reset();
        const auto lc12_30 = runStereo(eq, s30, s30, fs);
        eq.reset();
        const auto lc12_1k = runStereo(eq, s1k, s1k, fs);
        eq.setOption(StudioEq::kOptLowCut, 2);
        eq.reset();
        const auto lc24_30 = runStereo(eq, s30, s30, fs);
        eq.reset();
        const auto lc24_1k = runStereo(eq, s1k, s1k, fs);

        CHECK(rms(lc12_30.l, tail) < 0.25 * rms(lc0_30.l, tail));
        CHECK(rms(lc24_30.l, tail) < 0.25 * rms(lc12_30.l, tail));
        CHECK(rms(lc12_1k.l, tail) > 0.95 * rms(s1k, tail));
        CHECK(rms(lc24_1k.l, tail) > 0.95 * rms(s1k, tail));

        // Smooth parameter sweeps stay finite and bounded
        eq.reset();
        alignas(16) float bl[N], br[N];
        const auto ctx = fxtest::context(fs);
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 64; ++b)
        {
            const float t = static_cast<float>(b) / 63.0f;
            eq.setParam(0, t);
            eq.setParam(1, 1.0f - t);
            eq.setParam(2, t);
            eq.setParam(3, 1.0f - t);
            eq.setParam(4, t);
            eq.setParam(5, t);
            for (int i = 0; i < N; ++i)
            {
                bl[i] = 0.5f * std::sin(0.1f * static_cast<float>(b * N + i));
                br[i] = 0.5f * std::cos(0.15f * static_cast<float>(b * N + i));
            }
            eq.process(bl, br, ctx);
            for (int i = 0; i < N; ++i)
            {
                REQUIRE(std::isfinite(bl[i]));
                REQUIRE(std::isfinite(br[i]));
                REQUIRE(std::abs(bl[i]) < 16.0f);
                REQUIRE(std::abs(br[i]) < 16.0f);
            }
        }
    }
}

TEST_CASE("fx.studio.comp: Peak/RMS/Opto compression, external sidechain, SC Listen, and exact 2 ms look-ahead",
          "[fx][studio][studioComp]")
{
    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        StudioComp c;
        c.prepare(fs, N);
        CHECK(c.latencySamples() == 0);

        const int frames = static_cast<int>(std::ceil(0.20 * fs / N)) * N;
        const int tail = frames - 6 * N;
        const auto hot = makeSine(frames, 1000.0, fs, 0.8f);
        const auto quiet = makeSine(frames, 1000.0, fs, 0.05f);

        // Peak (0), RMS (1), Opto (2) compress hot signal and report GR telemetry > 0
        c.setParam(0, 0.5f);            // -24 dB
        c.setParam(1, 9.0f / 19.0f);    // 10:1
        c.setParam(2, 0.0f);            // 0.1 ms attack
        c.setParam(3, 0.25f);           // ~31 ms release
        c.setParam(4, 0.0f);            // 0 dB makeup
        c.setParam(5, 1.0f);
        for (int mode : {0, 1, 2})
        {
            INFO("mode=" << mode);
            c.setOption(StudioComp::kOptMode, mode);
            c.setOption(StudioComp::kOptScFilter, 0);
            c.setOption(StudioComp::kOptLookAhead, 0);
            c.reset();
            const auto out = runStereo(c, hot, hot, fs);
            CHECK(allFinite(out));
            CHECK(rms(out.l, tail) < 0.5 * rms(hot, tail));
            CHECK(c.telemetry(StudioComp::kTelGainReduction) > 0.1f);
            CHECK(c.telemetry(StudioComp::kTelMinGain) < 0.5f);
            CHECK(c.telemetry(StudioComp::kTelOutput) > 0.0f);
        }

        // SC HPF 180 Hz attenuates 40 Hz sidechain key so compression is lighter than OFF
        const auto key40 = makeSine(frames, 40.0, fs, 0.8f);
        c.setOption(StudioComp::kOptMode, 0);
        c.setOption(StudioComp::kOptScFilter, 0);
        c.reset();
        const auto scOff = runStereo(c, quiet, quiet, fs, 120.0, &key40, &key40);
        c.setOption(StudioComp::kOptScFilter, 2); // HPF 180
        c.reset();
        const auto scHpf = runStereo(c, quiet, quiet, fs, 120.0, &key40, &key40);
        CHECK(rms(scHpf.l, tail) > 1.5 * rms(scOff.l, tail));

        // External sidechain ducking: quiet main signal + hot sidechain key
        const std::vector<float> zeroSc(static_cast<std::size_t>(frames), 0.0f);
        const auto hotKey = makeSine(frames, 120.0, fs, 0.8f);
        c.setOption(StudioComp::kOptScFilter, 0);
        c.setParam(1, 1.0f); // 20:1
        c.reset();
        const auto noDuck = runStereo(c, quiet, quiet, fs, 120.0, &zeroSc, &zeroSc);
        CHECK(rms(noDuck.l, tail) == Catch::Approx(rms(quiet, tail)).margin(1e-5));
        CHECK(c.telemetry(StudioComp::kTelGainReduction) == 0.0f);

        c.reset();
        const auto ducked = runStereo(c, quiet, quiet, fs, 120.0, &hotKey, &hotKey);
        CHECK(rms(ducked.l, tail) < 0.4 * rms(quiet, tail));
        CHECK(c.telemetry(StudioComp::kTelGainReduction) > 0.1f);

        // SC LISTEN (type2 = 3) outputs the sidechain key signal bit-accurately
        const auto listenKey = makeSine(frames, 250.0, fs, 0.6f);
        c.setOption(StudioComp::kOptScFilter, 3);
        c.setOption(StudioComp::kOptLookAhead, 0);
        c.reset();
        const auto listened = runStereo(c, quiet, quiet, fs, 120.0, &listenKey, &listenKey);
        for (int i = tail; i < frames; ++i)
        {
            const auto idx = static_cast<std::size_t>(i);
            CHECK(listened.l[idx] == Catch::Approx(listenKey[idx]).margin(1e-6));
            CHECK(listened.r[idx] == Catch::Approx(listenKey[idx]).margin(1e-6));
        }

        // Look-ahead (2 ms): exact impulse delay == lround(0.002 * fs) == latencySamples()
        c.setOption(StudioComp::kOptScFilter, 0);
        c.setOption(StudioComp::kOptLookAhead, 1);
        const int expectedLat = static_cast<int>(std::lround(0.002 * fs));
        CHECK(c.latencySamples() == expectedLat);
        c.setParam(0, 1.0f); // 0 dB threshold (below 0.1 impulse)
        c.reset();
        const int impFrames = 6 * N;
        std::vector<float> imp(static_cast<std::size_t>(impFrames), 0.0f);
        imp[0] = 0.1f;
        const auto impOut = runStereo(c, imp, imp, fs);
        int firstNonZero = -1;
        for (int i = 0; i < impFrames; ++i)
        {
            if (impOut.l[static_cast<std::size_t>(i)] != 0.0f)
            {
                firstNonZero = i;
                break;
            }
        }
        CHECK(firstNonZero == expectedLat);
        for (int i = 0; i < expectedLat; ++i)
            CHECK(impOut.l[static_cast<std::size_t>(i)] == 0.0f);
    }
}

TEST_CASE("fx.studio.autofilter: 5 topologies, external sidechain env, free/BPM LFO + retrigger, telemetry",
          "[fx][studio][autoFilter]")
{
    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        AutoFilter af;
        af.prepare(fs, N);
        CHECK(af.latencySamples() == 0);

        const int frames = static_cast<int>(std::ceil(0.25 * fs / N)) * N;
        const int tail = frames - 8 * N;
        const auto s100 = makeSine(frames, 100.0, fs, 0.25f);
        const auto s632 = makeSine(frames, 632.0, fs, 0.25f);
        const auto s5k = makeSine(frames, 5000.0, fs, 0.25f);

        af.setParam(0, 0.5f);  // ~632 Hz
        af.setParam(1, 0.35f); // resonance
        af.setParam(2, 0.0f);  // 0 dB drive
        af.setParam(3, 0.5f);  // 0% env
        af.setOption(AutoFilter::kOptLfo, 0);

        // 0: SVF LP12
        af.setOption(AutoFilter::kOptTopology, 0);
        af.reset();
        const auto lpLo = runStereo(af, s100, s100, fs);
        af.reset();
        const auto lpHi = runStereo(af, s5k, s5k, fs);
        CHECK(rms(lpLo.l, tail) > 5.0 * rms(lpHi.l, tail));

        // 1: SVF HP12
        af.setOption(AutoFilter::kOptTopology, 1);
        af.reset();
        const auto hpLo = runStereo(af, s100, s100, fs);
        af.reset();
        const auto hpHi = runStereo(af, s5k, s5k, fs);
        CHECK(rms(hpHi.l, tail) > 5.0 * rms(hpLo.l, tail));

        // 2: SVF BP12
        af.setOption(AutoFilter::kOptTopology, 2);
        af.setParam(1, 0.5f);
        af.reset();
        const auto bpLo = runStereo(af, s100, s100, fs);
        af.reset();
        const auto bpMid = runStereo(af, s632, s632, fs);
        af.reset();
        const auto bpHi = runStereo(af, s5k, s5k, fs);
        CHECK(rms(bpMid.l, tail) > 2.0 * rms(bpLo.l, tail));
        CHECK(rms(bpMid.l, tail) > 2.0 * rms(bpHi.l, tail));

        // 3: SVF NOTCH
        af.setOption(AutoFilter::kOptTopology, 3);
        af.reset();
        const auto ntLo = runStereo(af, s100, s100, fs);
        af.reset();
        const auto ntMid = runStereo(af, s632, s632, fs);
        af.reset();
        const auto ntHi = runStereo(af, s5k, s5k, fs);
        CHECK(rms(ntLo.l, tail) > 3.0 * rms(ntMid.l, tail));
        CHECK(rms(ntHi.l, tail) > 3.0 * rms(ntMid.l, tail));

        // 4: LADDER 24 (steeper 5 kHz roll-off than LP12)
        af.setOption(AutoFilter::kOptTopology, 4);
        af.setParam(1, 0.25f);
        af.reset();
        const auto ladLo = runStereo(af, s100, s100, fs);
        af.reset();
        const auto ladHi = runStereo(af, s5k, s5k, fs);
        CHECK(rms(ladLo.l, tail) > 20.0 * rms(ladHi.l, tail));
        CHECK(rms(ladHi.l, tail) < rms(lpHi.l, tail));

        // External sidechain envelope modulation
        af.setOption(AutoFilter::kOptTopology, 0);
        af.setParam(0, 0.2f); // ~80 Hz
        af.setParam(1, 0.0f);
        af.setParam(3, 1.0f); // +100% envAmt
        const auto main1k = makeSine(frames, 1000.0, fs, 0.1f);
        const std::vector<float> zeroSc(static_cast<std::size_t>(frames), 0.0f);
        const auto hotSc = makeSine(frames, 100.0, fs, 0.9f);

        af.reset();
        const auto closed = runStereo(af, main1k, main1k, fs, 120.0, &zeroSc, &zeroSc);
        const float cutClosed = af.telemetry(AutoFilter::kTelCutoffNorm);
        CHECK(cutClosed == Catch::Approx(0.2f).margin(0.02f));

        af.reset();
        const auto opened = runStereo(af, main1k, main1k, fs, 120.0, &hotSc, &hotSc);
        const float cutOpened = af.telemetry(AutoFilter::kTelCutoffNorm);
        CHECK(cutOpened > 0.6f);
        CHECK(cutOpened <= 1.0f);
        CHECK(rms(opened.l, tail) > 5.0 * rms(closed.l, tail));

        // LFO free and BPM-synced modulation + retrigger() repeatability across LFO modes 1..4
        af.setParam(0, 0.5f);
        af.setParam(3, 0.5f);
        af.setParam(4, 1.0f); // 10 Hz free (wraps multiple times in 0.30 s) or fast sync
        const int lfoBlocks = static_cast<int>(std::ceil(0.30 * fs / N));
        const auto tone = makeSine(lfoBlocks * N, 500.0, fs, 0.3f);
        for (int lfoMode : {1, 2, 3, 4})
        {
            INFO("lfoMode=" << lfoMode);
            af.setOption(AutoFilter::kOptLfo, lfoMode);
            af.setOption(AutoFilter::kOptSync, 0);
            af.reset();
            float minT = 1.0f, maxT = 0.0f;
            alignas(16) float bl[N], br[N];
            const auto ctx = fxtest::context(fs, 120.0);
            for (int b = 0; b < lfoBlocks; ++b)
            {
                std::memcpy(bl, tone.data() + b * N, sizeof(bl));
                std::memcpy(br, tone.data() + b * N, sizeof(br));
                af.process(bl, br, ctx);
                const float tel = af.telemetry(AutoFilter::kTelCutoffNorm);
                REQUIRE(tel >= 0.0f);
                REQUIRE(tel <= 1.0f);
                minT = std::min(minT, tel);
                maxT = std::max(maxT, tel);
            }
            CHECK((maxT - minT) > 0.05f);

            // Retrigger repeatability (bit-exact across LFO modes including S&H)
            af.reset();
            af.retrigger();
            const auto runA = runStereo(af, tone, tone, fs, 120.0);
            const float telA = af.telemetry(AutoFilter::kTelCutoffNorm);
            af.reset();
            af.retrigger();
            const auto runB = runStereo(af, tone, tone, fs, 120.0);
            const float telB = af.telemetry(AutoFilter::kTelCutoffNorm);
            CHECK(telA == telB);
            CHECK(std::memcmp(runA.l.data(), runB.l.data(), runA.l.size() * sizeof(float)) == 0);
        }

        // BPM sync sensitivity (60 BPM vs 180 BPM)
        af.setOption(AutoFilter::kOptLfo, 2); // SINE 60%
        af.setOption(AutoFilter::kOptSync, 1);
        af.setParam(4, 0.5f);
        af.reset();
        const auto slowSync = runStereo(af, tone, tone, fs, 60.0);
        const float telSlow = af.telemetry(AutoFilter::kTelCutoffNorm);
        af.reset();
        const auto fastSync = runStereo(af, tone, tone, fs, 180.0);
        const float telFast = af.telemetry(AutoFilter::kTelCutoffNorm);
        CHECK(telSlow != Catch::Approx(telFast).margin(1e-4));
        CHECK(rms(slowSync.l) != Catch::Approx(rms(fastSync.l)).margin(1e-4));
    }
}

TEST_CASE("fx.studio.saturator: 5 curves, harmonics, 1X/2X, vector/scalar bit-exact parity, and DC blocker",
          "[fx][studio][saturator]")
{
    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        Saturator sat;
        sat.prepare(fs, N);
        CHECK(sat.latencySamples() == 0);

        const int win = 8 * N;
        const int frames = static_cast<int>(std::ceil(0.25 * fs / N)) * N;
        const int tail = frames - win;
        // Exact integer cycles (8 cycles in 512 samples) so Goertzel harmonic bins have zero spectral leakage.
        const double fFund = 8.0 * fs / static_cast<double>(win);
        const auto sFund = makeSine(frames, fFund, fs, 0.5f);

        // All 5 curves generate finite harmonic distortion
        sat.setParam(0, 0.5f); // +18 dB drive
        sat.setParam(1, 0.5f); // 0 dB tone
        sat.setParam(2, 0.8f); // 0 dB outTrim
        sat.setParam(3, 0.5f); // 0% bias
        sat.setParam(4, 0.0f); // 20 Hz lowCut
        for (int curve = 0; curve <= 4; ++curve)
        {
            INFO("curve=" << curve);
            sat.setOption(Saturator::kOptCurve, curve);
            sat.setOption(Saturator::kOptOversampling, 0);
            sat.reset();
            const auto out = runStereo(sat, sFund, sFund, fs);
            CHECK(allFinite(out));
            const double h1 = goertzelMag(out.l, fFund, fs, tail);
            const double h2 = goertzelMag(out.l, 2.0 * fFund, fs, tail);
            const double h3 = goertzelMag(out.l, 3.0 * fFund, fs, tail);
            CHECK(h1 > 0.1);
            CHECK((h2 + h3) > 0.02 * h1);
            if (curve == 0) // symmetric Soft Clip at bias=0 -> negligible 2nd harmonic
                CHECK(h2 < 1e-3 * h1);
            if (curve == 1 || curve == 2) // asymmetric Tape/Tube -> even harmonics
                CHECK(h2 > 0.01 * h1);
        }

        // Bias introduces even (2nd) harmonic on Soft Clip
        sat.setOption(Saturator::kOptCurve, 0);
        sat.setParam(3, 0.8f); // +60% bias
        sat.reset();
        const auto biased = runStereo(sat, sFund, sFund, fs);
        CHECK(goertzelMag(biased.l, 2.0 * fFund, fs, tail) > 0.02 * goertzelMag(biased.l, fFund, fs, tail));
        sat.setParam(3, 0.5f);

        // 1X vs 2X oversampling on 8 kHz driven sine + 2X FIR latency (BUG-15)
        const auto s8k = makeSine(frames, 8000.0, fs, 0.6f);
        sat.setOption(Saturator::kOptCurve, 4); // Digital
        sat.setOption(Saturator::kOptOversampling, 0);
        CHECK(sat.latencySamples() == 0);
        sat.reset();
        const auto os1x = runStereo(sat, s8k, s8k, fs);
        sat.setOption(Saturator::kOptOversampling, 1);
        CHECK(sat.latencySamples() == 7);
        sat.reset();
        const auto os2x = runStereo(sat, s8k, s8k, fs);
        CHECK(allFinite(os2x));
        CHECK(std::memcmp(os1x.l.data(), os2x.l.data(), os1x.l.size() * sizeof(float)) != 0);

        // Bit-exact parity between processVector() and processScalar() across all 5 curves x {1X, 2X}
        const int parityFrames = 8 * N;
        std::vector<float> sigL(static_cast<std::size_t>(parityFrames));
        std::vector<float> sigR(static_cast<std::size_t>(parityFrames));
        for (int i = 0; i < parityFrames; ++i)
        {
            const double t = static_cast<double>(i);
            sigL[static_cast<std::size_t>(i)] = static_cast<float>(0.65 * std::sin(0.07 * t) + 0.25 * std::cos(0.31 * t));
            sigR[static_cast<std::size_t>(i)] = static_cast<float>(0.55 * std::cos(0.11 * t) - 0.30 * std::sin(0.23 * t));
        }

        for (int os = 0; os <= 1; ++os)
        {
            for (int curve = 0; curve <= 4; ++curve)
            {
                INFO("parity os=" << os << " curve=" << curve);
                Saturator sVec, sSca;
                sVec.prepare(fs, N);
                sSca.prepare(fs, N);
                for (Saturator* s : {&sVec, &sSca})
                {
                    s->setOption(Saturator::kOptCurve, curve);
                    s->setOption(Saturator::kOptOversampling, os);
                    s->setParam(0, 0.45f);
                    s->setParam(1, 0.70f);
                    s->setParam(2, 0.75f);
                    s->setParam(3, 0.70f);
                    s->setParam(4, 0.30f);
                    s->reset();
                }

                std::vector<float> vL = sigL, vR = sigR, cL = sigL, cR = sigR;
                const auto ctx = fxtest::context(fs);
                base::rt::ScopedRealtimeThread rt;
                for (int b = 0; b < 8; ++b)
                {
                    const int off = b * N;
                    sVec.processVector(vL.data() + off, vR.data() + off, ctx);
                    sSca.processScalar(cL.data() + off, cR.data() + off, ctx);
                }
                CHECK(std::memcmp(vL.data(), cL.data(), vL.size() * sizeof(float)) == 0);
                CHECK(std::memcmp(vR.data(), cR.data(), vR.size() * sizeof(float)) == 0);
            }
        }

        // DC blocker removes residual DC from asymmetric clipping + strong bias (integer cycles in tail window)
        const int dcFrames = static_cast<int>(std::ceil(0.60 * fs / N)) * N;
        const int dcTail = dcFrames - win;
        const auto dcSig = makeSine(dcFrames, fFund, fs, 0.6f);
        sat.setOption(Saturator::kOptCurve, 2); // Tube
        sat.setOption(Saturator::kOptOversampling, 0);
        sat.setParam(0, 0.6f);
        sat.setParam(1, 0.5f);
        sat.setParam(2, 0.8f);
        sat.setParam(3, 0.9f); // strong positive bias
        sat.setParam(4, 0.0f);
        sat.reset();
        const auto dcOut = runStereo(sat, dcSig, dcSig, fs);
        CHECK(std::abs(mean(dcOut.l, dcTail)) < 0.01);
    }
}

TEST_CASE("fx.studio.saturator: PR-E1D-3 48 kHz deterministic regression (1X vs 2X finite plus 7-sample delay)",
          "[fx][studio][saturator][regression]")
{
    constexpr double kFs = 48000.0;
    const int frames = static_cast<int>(std::ceil(0.25 * kFs / static_cast<double>(N))) * N;
    const auto sig = makeSine(frames, 440.0, kFs, 0.5f);
    const int tail = frames - 8 * N;

    Saturator s1x, s2x;
    s1x.prepare(kFs, N);
    s2x.prepare(kFs, N);
    for (Saturator* s : {&s1x, &s2x})
    {
        s->setOption(Saturator::kOptCurve, 2); // Tube: audible but well-behaved harmonics
        s->setParam(0, 0.45f);
        s->setParam(1, 0.70f);
        s->setParam(2, 0.75f);
        s->setParam(3, 0.50f);
        s->setParam(4, 0.30f);
    }
    s1x.setOption(Saturator::kOptOversampling, 0);
    s2x.setOption(Saturator::kOptOversampling, 1);
    CHECK(s1x.latencySamples() == 0);
    CHECK(s2x.latencySamples() == 7);
    CHECK(Saturator::kLatency == 7);
    s1x.reset();
    s2x.reset();
    const auto o1x = runStereo(s1x, sig, sig, kFs);
    const auto o2x = runStereo(s2x, sig, sig, kFs);
    CHECK(allFinite(o1x));
    CHECK(allFinite(o2x));
    CHECK(peakAbs(o1x.l, tail) > 0.1f);
    CHECK(peakAbs(o2x.l, tail) > 0.1f);
    CHECK(std::memcmp(o1x.l.data(), o2x.l.data(), o1x.l.size() * sizeof(float)) != 0);
    // Deterministic reruns from reset are bit-exact.
    s1x.reset();
    s2x.reset();
    const auto r1x = runStereo(s1x, sig, sig, kFs);
    const auto r2x = runStereo(s2x, sig, sig, kFs);
    CHECK(std::memcmp(o1x.l.data(), r1x.l.data(), o1x.l.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(o2x.l.data(), r2x.l.data(), o2x.l.size() * sizeof(float)) == 0);

    // 7-sample group-delay alignment: compensating the 2X latency minimises the 1X/2X mismatch on a
    // gentle low-frequency sine (oversampling artefacts are negligible there, delay dominates).
    const auto gentle = makeSine(frames, 100.0, kFs, 0.4f);
    Saturator g1x, g2x;
    g1x.prepare(kFs, N);
    g2x.prepare(kFs, N);
    for (Saturator* s : {&g1x, &g2x})
    {
        s->setOption(Saturator::kOptCurve, 0); // Soft Clip, near-linear at low drive
        s->setParam(0, 0.15f);
        s->setParam(1, 0.5f);
        s->setParam(2, 0.8f);
        s->setParam(3, 0.5f);
        s->setParam(4, 0.0f);
    }
    g1x.setOption(Saturator::kOptOversampling, 0);
    g2x.setOption(Saturator::kOptOversampling, 1);
    g1x.reset();
    g2x.reset();
    const auto go1x = runStereo(g1x, gentle, gentle, kFs);
    const auto go2x = runStereo(g2x, gentle, gentle, kFs);
    const int start = 4 * N;
    auto rmsAtLag = [&](int lag) {
        double sum = 0.0;
        int n = 0;
        for (int i = start; i + lag < static_cast<int>(go1x.l.size()) && i < static_cast<int>(go2x.l.size()); ++i)
        {
            if (lag < 0 && i + lag < start)
                continue;
            const double d =
                static_cast<double>(go1x.l[static_cast<std::size_t>(i)]) -
                static_cast<double>(go2x.l[static_cast<std::size_t>(i + lag)]);
            sum += d * d;
            ++n;
        }
        return n > 0 ? std::sqrt(sum / static_cast<double>(n)) : 1.0e30;
    };
    const double atZero = rmsAtLag(0);
    const double atSeven = rmsAtLag(7);
    const double atSix = rmsAtLag(6);
    const double atEight = rmsAtLag(8);
    CHECK(atSeven < atZero);
    CHECK(atSeven <= atSix);
    CHECK(atSeven <= atEight);
}

TEST_CASE("fx.studio.limiter: brickwall ceiling, exact 2 ms impulse delay, stereo link, modes/softClip, telemetry",
          "[fx][studio][masterLimiter]")
{
    for (double fs : kRates)
    {
        INFO("fs=" << fs);
        MasterLimiter lim;
        lim.prepare(fs, N);
        const int expectedDelay = static_cast<int>(std::lround(0.002 * fs));
        CHECK(lim.latencySamples() == expectedDelay);

        // Exact 2 ms impulse delay (0.0f prior to delaySamples_, non-zero at delaySamples_)
        lim.setParam(0, 0.0f); // 0 dB gain
        lim.setParam(1, 1.0f); // 0 dB ceiling
        lim.reset();
        const int impFrames = 8 * N;
        std::vector<float> imp(static_cast<std::size_t>(impFrames), 0.0f);
        imp[0] = 0.25f;
        const auto impOut = runStereo(lim, imp, imp, fs);
        int firstNonZero = -1;
        for (int i = 0; i < impFrames; ++i)
        {
            if (impOut.l[static_cast<std::size_t>(i)] != 0.0f)
            {
                firstNonZero = i;
                break;
            }
        }
        CHECK(firstNonZero == expectedDelay);
        for (int i = 0; i < expectedDelay; ++i)
            CHECK(impOut.l[static_cast<std::size_t>(i)] == 0.0f);

        // Hot signal clamped to ceiling (-6 dB) with +12 dB drive (350 ms > 300 ms RMS time constant)
        const int frames = static_cast<int>(std::ceil(0.35 * fs / N)) * N;
        const double ceilLin = std::pow(10.0, -6.0 / 20.0);
        const auto hot = makeSine(frames, 1000.0, fs, 0.8f);
        lim.setParam(0, 0.5f); // +12 dB
        lim.setParam(1, 0.5f); // -6 dB ceiling
        lim.setParam(2, 0.3f);
        lim.setParam(3, 0.0f);
        lim.setParam(4, 1.0f);
        lim.setOption(MasterLimiter::kOptMode, 0);
        lim.reset();
        const auto limited = runStereo(lim, hot, hot, fs);
        CHECK(allFinite(limited));
        CHECK(peakAbs(limited.l, expectedDelay) <= static_cast<float>(ceilLin) + 1e-5f);
        CHECK(peakAbs(limited.r, expectedDelay) <= static_cast<float>(ceilLin) + 1e-5f);
        CHECK(lim.telemetry(MasterLimiter::kTelGainReduction) > 0.1f);
        CHECK(lim.telemetry(MasterLimiter::kTelRmsLevel) > 0.2f);

        // Stereo link: 0% independent vs 100% linked
        const auto quietR = makeSine(frames, 1000.0, fs, 0.1f);
        lim.setParam(0, 0.0f); // 0 dB gain
        lim.setParam(1, 0.5f); // -6 dB ceiling (~0.501)
        lim.setParam(4, 0.0f); // 0% link
        lim.reset();
        const auto unlinked = runStereo(lim, hot, quietR, fs);
        CHECK(peakAbs(unlinked.l, expectedDelay) <= static_cast<float>(ceilLin) + 1e-5f);
        CHECK(rms(unlinked.r, 4 * N) > 0.95 * rms(quietR, 4 * N));

        lim.setParam(4, 1.0f); // 100% link
        lim.reset();
        const auto linked = runStereo(lim, hot, quietR, fs);
        CHECK(peakAbs(linked.l, expectedDelay) <= static_cast<float>(ceilLin) + 1e-5f);
        CHECK(rms(linked.r, 4 * N) < 0.70 * rms(quietR, 4 * N));

        // SoftClip pre-stage & TRANSPARENT / PUNCH / CLIP+LIMIT modes
        lim.setParam(0, 0.5f); // +12 dB
        lim.setParam(1, 0.5f); // -6 dB
        lim.setParam(3, 0.0f); // 0% softClip
        lim.setOption(MasterLimiter::kOptMode, 0); // TRANSPARENT
        lim.reset();
        const auto mTrans = runStereo(lim, hot, hot, fs);

        lim.setOption(MasterLimiter::kOptMode, 1); // PUNCH
        lim.reset();
        const auto mPunch = runStereo(lim, hot, hot, fs);
        CHECK(allFinite(mPunch));
        CHECK(peakAbs(mPunch.l, expectedDelay) <= static_cast<float>(ceilLin) + 1e-5f);

        lim.setOption(MasterLimiter::kOptMode, 2); // CLIP+LIMIT (enforces >= 35% softClip)
        lim.reset();
        const auto mClipLimit = runStereo(lim, hot, hot, fs);
        CHECK(allFinite(mClipLimit));
        CHECK(peakAbs(mClipLimit.l, expectedDelay) <= static_cast<float>(ceilLin) + 1e-5f);
        CHECK(std::memcmp(mTrans.l.data(), mClipLimit.l.data(), mTrans.l.size() * sizeof(float)) != 0);

        lim.setOption(MasterLimiter::kOptMode, 0);
        lim.setParam(3, 1.0f); // explicit 100% softClip
        lim.reset();
        const auto mSoft = runStereo(lim, hot, hot, fs);
        CHECK(allFinite(mSoft));
        CHECK(peakAbs(mSoft.l, expectedDelay) <= static_cast<float>(ceilLin) + 1e-5f);
        CHECK(std::memcmp(mTrans.l.data(), mSoft.l.data(), mTrans.l.size() * sizeof(float)) != 0);
    }
}

TEST_CASE("fx.studio.hardening: Saturator WAVEFOLD NaN/Inf recovery & edge sampleRate prepare guards",
          "[fx][studio][fuzz]")
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    // BUG-01: Raw Saturator in WAVEFOLD (kOptCurve = 3) with NaN / +/-Inf / huge values in 1X & 2X,
    // followed by clean finite sine audio -> finite output, vector/scalar parity, and clean recovery.
    for (int os : {0, 1})
    {
        INFO("Saturator WAVEFOLD os=" << os);
        Saturator sVec, sSca;
        sVec.prepare(48000.0, N);
        sSca.prepare(48000.0, N);

        for (Saturator* s : {&sVec, &sSca})
        {
            s->setOption(Saturator::kOptCurve, 3); // WAVEFOLD
            s->setOption(Saturator::kOptOversampling, os);
            s->setParam(0, 0.7f); // drive
            s->setParam(1, 0.5f); // tone
            s->setParam(2, 0.8f); // outTrim
            s->setParam(3, 0.5f); // bias
            s->setParam(4, 0.2f); // lowCut
            s->reset();
        }
        CHECK(sVec.latencySamples() == (os != 0 ? 7 : 0));

        alignas(16) float vL[N], vR[N], cL[N], cR[N];
        for (int i = 0; i < N; ++i)
        {
            const float bad = (i % 3 == 0) ? qnan : ((i % 3 == 1) ? pinf : ninf);
            vL[i] = cL[i] = bad;
            vR[i] = cR[i] = -bad;
        }

        const auto ctx = fxtest::context(48000.0);
        bool badBlockFinite = true;
        bool recoveryFinite = true;
        float recoveryPeak = 0.0f;
        bool vectorScalarMatch = true;
        bool lowCutOverflowFinite = true;
        bool lowCutOverflowParity = true;
        bool lowCutRecoveryFinite = true;
        bool lowCutRecoveryParity = true;
        float lowCutRecoveryPeak = 0.0f;
        const auto clean = makeSine(8 * N, 1000.0, 48000.0, 0.5f);
        {
            base::rt::ScopedRealtimeThread rt;
            sVec.processVector(vL, vR, ctx);
            sSca.processScalar(cL, cR, ctx);
            for (int i = 0; i < N; ++i)
            {
                if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) || ! std::isfinite(cR[i]))
                    badBlockFinite = false;
            }

            for (int b = 0; b < 8; ++b)
            {
                std::memcpy(vL, clean.data() + b * N, sizeof(vL));
                std::memcpy(vR, clean.data() + b * N, sizeof(vR));
                std::memcpy(cL, clean.data() + b * N, sizeof(cL));
                std::memcpy(cR, clean.data() + b * N, sizeof(cR));
                sVec.processVector(vL, vR, ctx);
                sSca.processScalar(cL, cR, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) ||
                        ! std::isfinite(cR[i]))
                        recoveryFinite = false;
                    if (b >= 2)
                        recoveryPeak = std::max({recoveryPeak, std::abs(vL[i]), std::abs(vR[i])});
                    if (vL[i] != cL[i] || vR[i] != cR[i])
                        vectorScalarMatch = false;
                }
            }

            // Huge finite extremes (+/-1e20f) must also remain finite and bit-exact without UB
            for (int i = 0; i < N; ++i)
            {
                const float huge = (i & 1) ? 1.0e20f : -1.0e20f;
                vL[i] = cL[i] = huge;
                vR[i] = cR[i] = -huge;
            }
            sVec.processVector(vL, vR, ctx);
            sSca.processScalar(cL, cR, ctx);
            for (int i = 0; i < N; ++i)
            {
                if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || vL[i] != cL[i] || vR[i] != cR[i])
                    badBlockFinite = false;
            }

            // Extreme finite inputs (+/-1e38f) with max drive (+36 dB): x * drive overflows to +/-Inf
            // inside processShaperBlock in both 1X and 2X; output must remain finite, bit-exact, and recover cleanly.
            sVec.setParam(0, 1.0f);
            sSca.setParam(0, 1.0f);
            for (int i = 0; i < N; ++i)
            {
                const float extreme = (i < N / 2) ? 1.0e38f : -1.0e38f;
                vL[i] = cL[i] = extreme;
                vR[i] = cR[i] = -extreme;
            }
            sVec.processVector(vL, vR, ctx);
            sSca.processScalar(cL, cR, ctx);
            for (int i = 0; i < N; ++i)
            {
                if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) ||
                    ! std::isfinite(cR[i]) || vL[i] != cL[i] || vR[i] != cR[i])
                    badBlockFinite = false;
            }

            sVec.setParam(0, 0.7f);
            sSca.setParam(0, 0.7f);
            // Immediate clean blocks without reset(): remain finite and bit-exact while SVF transient decays
            for (int b = 0; b < 4; ++b)
            {
                std::memcpy(vL, clean.data() + b * N, sizeof(vL));
                std::memcpy(vR, clean.data() + b * N, sizeof(vR));
                std::memcpy(cL, clean.data() + b * N, sizeof(cL));
                std::memcpy(cR, clean.data() + b * N, sizeof(cR));
                sVec.processVector(vL, vR, ctx);
                sSca.processScalar(cL, cR, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) ||
                        ! std::isfinite(cR[i]))
                        recoveryFinite = false;
                    if (vL[i] != cL[i] || vR[i] != cR[i])
                        vectorScalarMatch = false;
                }
            }

            // After reset(), clean sine output recovers full amplitude with vector/scalar parity
            sVec.reset();
            sSca.reset();
            float postOverflowPeak = 0.0f;
            for (int b = 0; b < 8; ++b)
            {
                std::memcpy(vL, clean.data() + b * N, sizeof(vL));
                std::memcpy(vR, clean.data() + b * N, sizeof(vR));
                std::memcpy(cL, clean.data() + b * N, sizeof(cL));
                std::memcpy(cR, clean.data() + b * N, sizeof(cR));
                sVec.processVector(vL, vR, ctx);
                sSca.processScalar(cL, cR, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) ||
                        ! std::isfinite(cR[i]))
                        recoveryFinite = false;
                    if (b >= 2)
                        postOverflowPeak = std::max({postOverflowPeak, std::abs(vL[i]), std::abs(vR[i])});
                    if (vL[i] != cL[i] || vR[i] != cR[i])
                        vectorScalarMatch = false;
                }
            }
            recoveryPeak = std::min(recoveryPeak, postOverflowPeak);

            // M2b-probe: p_[0]=1.0f (max drive), p_[3]=0.8f (non-zero bias so dcBuf[i] != 0),
            // p_[4]=1.0f (250 Hz lowCut), p_[5]=1.0f. Feed 2 consecutive blocks of constant +3.0e38f
            // so lowCutHpf_ overflows internally after Saturator::run()'s input scrub, sending NaN
            // into processShaperBlock in both 1X and 2X across process() and processScalar().
            for (Saturator* s : {&sVec, &sSca})
            {
                s->setParam(0, 1.0f);
                s->setParam(3, 0.8f);
                s->setParam(4, 1.0f);
                s->setParam(5, 1.0f);
                s->reset();
            }
            for (int b = 0; b < 2; ++b)
            {
                std::fill(std::begin(vL), std::end(vL), 3.0e38f);
                std::fill(std::begin(vR), std::end(vR), 3.0e38f);
                std::fill(std::begin(cL), std::end(cL), 3.0e38f);
                std::fill(std::begin(cR), std::end(cR), 3.0e38f);
                sVec.process(vL, vR, ctx);
                sSca.processScalar(cL, cR, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) ||
                        ! std::isfinite(cR[i]))
                        lowCutOverflowFinite = false;
                    if (! (std::fabs(vL[i] - cL[i]) < 1e-6f) || ! (std::fabs(vR[i] - cR[i]) < 1e-6f))
                        lowCutOverflowParity = false;
                }
            }
            // Immediate clean blocks without reset(): remain finite with vector/scalar parity
            for (int b = 0; b < 4; ++b)
            {
                std::memcpy(vL, clean.data() + b * N, sizeof(vL));
                std::memcpy(vR, clean.data() + b * N, sizeof(vR));
                std::memcpy(cL, clean.data() + b * N, sizeof(cL));
                std::memcpy(cR, clean.data() + b * N, sizeof(cR));
                sVec.process(vL, vR, ctx);
                sSca.processScalar(cL, cR, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) ||
                        ! std::isfinite(cR[i]))
                        lowCutRecoveryFinite = false;
                    if (! (std::fabs(vL[i] - cL[i]) < 1e-6f) || ! (std::fabs(vR[i] - cR[i]) < 1e-6f))
                        lowCutRecoveryParity = false;
                }
            }
            // After reset(), clean sine output recovers finite audio with vector/scalar parity
            sVec.reset();
            sSca.reset();
            for (int b = 0; b < 8; ++b)
            {
                std::memcpy(vL, clean.data() + b * N, sizeof(vL));
                std::memcpy(vR, clean.data() + b * N, sizeof(vR));
                std::memcpy(cL, clean.data() + b * N, sizeof(cL));
                std::memcpy(cR, clean.data() + b * N, sizeof(cR));
                sVec.process(vL, vR, ctx);
                sSca.processScalar(cL, cR, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(vL[i]) || ! std::isfinite(vR[i]) || ! std::isfinite(cL[i]) ||
                        ! std::isfinite(cR[i]))
                        lowCutRecoveryFinite = false;
                    if (b >= 2)
                        lowCutRecoveryPeak = std::max({lowCutRecoveryPeak, std::abs(vL[i]), std::abs(vR[i])});
                    if (! (std::fabs(vL[i] - cL[i]) < 1e-6f) || ! (std::fabs(vR[i] - cR[i]) < 1e-6f))
                        lowCutRecoveryParity = false;
                }
            }
        }
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        CHECK(badBlockFinite);
        CHECK(recoveryFinite);
        CHECK(vectorScalarMatch);
        CHECK(recoveryPeak > 0.05f);
        CHECK(lowCutOverflowFinite);
        CHECK(lowCutOverflowParity);
        CHECK(lowCutRecoveryFinite);
        CHECK(lowCutRecoveryParity);
        CHECK(lowCutRecoveryPeak > 0.05f);
    }

    // BUG-14: prepare(edge sampleRates) on all 5 C3 effects -> subsequent process() outputs finite audio
    const double edgeRates[] = {0.0, -48000.0, static_cast<double>(qnan), static_cast<double>(pinf),
                                static_cast<double>(ninf), 1.0e9};
    const auto runEdgeGuard = [](EffectBase& e, const char* name, double badFs)
    {
        INFO("effect=" << name << " badFs=" << badFs);
        const bool isStudioComp = std::string_view(name) == "StudioComp";
        e.prepare(badFs, N);
        for (int k = 0; k < 6; ++k)
            e.setParam(k, 0.5f); // p_[0] = 0.5f => -24 dB threshold on StudioComp
        if (isStudioComp)
            e.setOption(StudioComp::kOptLookAhead, 1);
        e.reset();
        if (isStudioComp)
            CHECK(e.latencySamples() == static_cast<int>(std::lround(0.002 * 44100.0)));

        const auto sine = makeSine(4 * N, 1000.0, 44100.0, isStudioComp ? 0.9f : 0.5f);
        const auto ctx = fxtest::context(44100.0);
        alignas(16) float l[N], r[N];
        bool ok = true;
        float peak = 0.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 4; ++b)
            {
                std::memcpy(l, sine.data() + b * N, sizeof(l));
                std::memcpy(r, sine.data() + b * N, sizeof(r));
                e.process(l, r, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(l[i]) || ! std::isfinite(r[i]))
                        ok = false;
                    peak = std::max({peak, std::abs(l[i]), std::abs(r[i])});
                }
            }
        }
        CHECK(ok);
        CHECK(peak > 1e-4f);
        if (isStudioComp)
            CHECK(e.telemetry(StudioComp::kTelGainReduction) > 0.05f);
        for (int t = 0; t <= 4; ++t)
            CHECK(std::isfinite(e.telemetry(t)));
    };

    for (double badFs : edgeRates)
    {
        AutoFilter af;
        StudioEq eq;
        StudioComp comp;
        Saturator sat;
        MasterLimiter lim;
        runEdgeGuard(af, "AutoFilter", badFs);
        runEdgeGuard(eq, "StudioEq", badFs);
        runEdgeGuard(comp, "StudioComp", badFs);
        runEdgeGuard(sat, "Saturator", badFs);
        runEdgeGuard(lim, "MasterLimiter", badFs);
    }
}

TEST_CASE("fx.studio.pr-e1c-2: AutoFilter smooth LFO plus envelope normCutoff and StudioComp soft-knee monotonic GR",
          "[fx][studio][autoFilter][studioComp]")
{
    const double fs = 48000.0;

    // AutoFilter: smooth LFO + envelope keeps finite normCutoff in [0, 1] and moves it.
    {
        AutoFilter af;
        af.prepare(fs, N);
        af.setParam(0, 0.50f);
        af.setParam(1, 0.25f);
        af.setParam(2, 0.0f);
        af.setParam(3, 0.50f);
        af.setParam(4, 1.0f);
        af.setOption(AutoFilter::kOptTopology, 0);
        af.setOption(AutoFilter::kOptLfo, 2);
        af.setOption(AutoFilter::kOptSync, 0);
        af.reset();
        const int lfoBlocks = static_cast<int>(std::ceil(0.30 * fs / static_cast<double>(N)));
        const auto tone = makeSine(lfoBlocks * N, 500.0, fs, 0.30f);
        const auto hotSc = makeSine(lfoBlocks * N, 100.0, fs, 0.90f);
        float minTel = 1.0f;
        float maxTel = 0.0f;
        bool finiteTel = true;
        bool inRange = true;
        bool audioFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            alignas(16) float bl[N], br[N], sl[N], sr[N];
            auto ctx = fxtest::context(fs, 120.0);
            ctx.transportRunning = true;
            for (int b = 0; b < lfoBlocks; ++b)
            {
                const std::size_t off = static_cast<std::size_t>(b * N);
                std::memcpy(bl, tone.data() + off, sizeof(bl));
                std::memcpy(br, tone.data() + off, sizeof(br));
                std::memcpy(sl, hotSc.data() + off, sizeof(sl));
                std::memcpy(sr, hotSc.data() + off, sizeof(sr));
                ctx.sidechainL = sl;
                ctx.sidechainR = sr;
                af.process(bl, br, ctx);
                for (int i = 0; i < N; ++i)
                {
                    if (! std::isfinite(bl[i]) || ! std::isfinite(br[i]))
                        audioFinite = false;
                }
                const float tel = af.telemetry(AutoFilter::kTelCutoffNorm);
                if (! std::isfinite(tel))
                    finiteTel = false;
                if (tel < 0.0f || tel > 1.0f)
                    inRange = false;
                minTel = std::min(minTel, tel);
                maxTel = std::max(maxTel, tel);
            }
        }
#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        CHECK(audioFinite);
        CHECK(finiteTel);
        CHECK(inRange);
        CHECK((maxTel - minTel) > 0.05f);
    }

    // StudioComp: soft-knee Peak/RMS/Opto gain reduction is monotonic in level and finite.
    {
        const int frames = static_cast<int>(std::ceil(0.20 * fs / N)) * N;
        const int tail = frames - 6 * N;
        const float levels[] = {0.20f, 0.50f, 0.80f};
        for (int mode : {0, 1, 2})
        {
            INFO("mode=" << mode);
            StudioComp c;
            c.prepare(fs, N);
            c.setParam(0, 0.50f);
            c.setParam(1, 9.0f / 19.0f);
            c.setParam(2, 0.0f);
            c.setParam(3, 0.25f);
            c.setParam(4, 0.0f);
            c.setParam(5, 1.0f);
            c.setOption(StudioComp::kOptMode, mode);
            c.setOption(StudioComp::kOptScFilter, 0);
            c.setOption(StudioComp::kOptLookAhead, 0);
            float prevGr = -1.0f;
            bool monotonic = true;
            bool finiteAll = true;
            for (float level : levels)
            {
                c.reset();
                const auto sig = makeSine(frames, 1000.0, fs, level);
                const auto out = runStereo(c, sig, sig, fs);
                if (! allFinite(out))
                    finiteAll = false;
                const float gr = c.telemetry(StudioComp::kTelGainReduction);
                const float minGain = c.telemetry(StudioComp::kTelMinGain);
                if (! std::isfinite(gr) || ! std::isfinite(minGain))
                    finiteAll = false;
                if (gr + 1e-6f < prevGr)
                    monotonic = false;
                prevGr = gr;
                CHECK(rms(out.l, tail) < rms(sig, tail));
            }
            CHECK(finiteAll);
            CHECK(monotonic);
            CHECK(prevGr > 0.10f);
        }
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}
