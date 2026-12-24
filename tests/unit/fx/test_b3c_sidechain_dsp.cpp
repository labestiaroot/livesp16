// PR-B3C Pass 2 Forensic DSP Suite: external sidechain audio key routing for Compressor & Ducker.
// Verifies Compressor Peak/RMS external key detection, silent-key zero GR, nullptr bit-exact parity,
// single-channel partial fallback, main-signal input metering, and scalar isolation.
// Verifies Ducker rising-edge threshold (>= kScTriggerOn), hysteresis re-arm (< kScTriggerOff),
// reset()/prepare() re-arming, nullptr legacy triggerMask parity, partial channel fallback, and midiTrackMask
// coexistence.
#include "unit/fx/FxTestUtil.h"

#include "fx/effects/Compressor.h"
#include "fx/effects/Ducker.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

using fx::effects::Compressor;
using fx::effects::Ducker;

namespace
{
constexpr int N = base::kBlockFrames;

float thrNorm(int db) noexcept
{
    return static_cast<float>(db + 52) / 52.0f;
}

float ratioNorm(double r) noexcept
{
    return static_cast<float>((std::lround(r * 10.0) - 10) / 290.0);
}

void fillBlock(std::array<float, N>& buf, float val) noexcept
{
    buf.fill(val);
}

void fillSineBlock(std::array<float, N>& buf, float amp, int blockIndex, double fs = 44100.0,
                   double hz = 440.0) noexcept
{
    constexpr double kTwoPi = 6.28318530717958647692;
    for (int i = 0; i < N; ++i)
    {
        const double n = static_cast<double>(blockIndex * N + i);
        buf[static_cast<std::size_t>(i)] = amp * static_cast<float>(std::sin(kTwoPi * hz * n / fs));
    }
}

float peakAbsOf(const std::array<float, N>& buf) noexcept
{
    float p = 0.0f;
    for (const float x : buf)
        p = std::max(p, std::fabs(x));
    return p;
}

void configureCompressor(Compressor& comp, int detectMode, int lookAhead = 0)
{
    comp.prepare(44100.0, N);
    comp.setOption(Compressor::kOptLookAhead, lookAhead);
    comp.setOption(Compressor::kOptDetect, detectMode);
    comp.setOption(Compressor::kOptKnee, 0);
    comp.setParam(0, thrNorm(-30));  // threshold -30 dB
    comp.setParam(1, ratioNorm(10)); // ratio 10:1
    comp.setParam(2, 0.0f);          // fastest attack
    comp.setParam(3, 0.1f);          // short release
    comp.setParam(4, 0.0f);          // 0 dB makeup
    comp.setParam(5, 1.0f);          // 100% wet
}

void configureDucker(Ducker& ducker, float depth = 1.0f)
{
    ducker.prepare(44100.0, N);
    ducker.setOption(Ducker::kOptSync, 0);
    ducker.setOption(Ducker::kOptSource, 0);
    ducker.setOption(Ducker::kOptFollowMidi, 0);
    ducker.setParam(0, 0.002f); // ~2 ms attack
    ducker.setParam(1, 0.5f);   // linear attack curve
    ducker.setParam(2, 0.005f); // ~40 ms release (8 * fs * 0.005 = 1764 samples)
    ducker.setParam(3, 0.5f);   // linear release curve
    ducker.setParam(5, depth);
}
} // namespace

TEST_CASE("b3c.compressor: external sidechain drives GR in both Peak and RMS modes", "[fx][compressor][b3c]")
{
    const int detectMode = GENERATE(0, 1); // 0 = Peak, 1 = RMS
    CAPTURE(detectMode);

    Compressor comp;
    configureCompressor(comp, detectMode);

    // 1. Quiet main audio + loud external sidechain -> strong gain reduction while input meters track main only.
    alignas(16) std::array<float, N> l{}, r{}, scL{}, scR{};
    for (int b = 0; b < 8; ++b)
    {
        fillSineBlock(l, 0.02f, b);
        fillSineBlock(r, 0.015f, b);
        fillSineBlock(scL, 0.8f, b);
        fillSineBlock(scR, 0.7f, b);
        fx::ProcessContext ctx = fxtest::context();
        ctx.sidechainL = scL.data();
        ctx.sidechainR = scR.data();
        comp.process(l.data(), r.data(), ctx);
    }

    CHECK(comp.telemetry(Compressor::kTelMinGain) < 0.35f);
    CHECK(comp.telemetry(Compressor::kTelGainReduction) > 0.35f);
    CHECK(peakAbsOf(l) < 0.01f);
    CHECK(peakAbsOf(r) < 0.01f);
    // Input meters measure original main signal (<= 0.025), never the loud sidechain (0.7..0.8).
    CHECK(comp.telemetry(Compressor::kTelInputL) <= 0.021f);
    CHECK(comp.telemetry(Compressor::kTelInputL) > 0.01f);
    CHECK(comp.telemetry(Compressor::kTelInputR) <= 0.016f);
    CHECK(comp.telemetry(Compressor::kTelInputR) > 0.008f);

    // 2. Loud main audio + silent external sidechain -> zero GR, output unattenuated, input meters track loud main.
    Compressor compSilentSc;
    configureCompressor(compSilentSc, detectMode);
    alignas(16) std::array<float, N> mainInL{}, mainInR{}, zeroSc{};
    zeroSc.fill(0.0f);
    for (int b = 0; b < 8; ++b)
    {
        fillSineBlock(mainInL, 0.8f, b);
        fillSineBlock(mainInR, 0.6f, b);
        l = mainInL;
        r = mainInR;
        fx::ProcessContext ctx = fxtest::context();
        ctx.sidechainL = zeroSc.data();
        ctx.sidechainR = zeroSc.data();
        compSilentSc.process(l.data(), r.data(), ctx);
    }

    CHECK(compSilentSc.telemetry(Compressor::kTelMinGain) == Catch::Approx(1.0f).margin(1e-6f));
    CHECK(compSilentSc.telemetry(Compressor::kTelGainReduction) == Catch::Approx(0.0f).margin(1e-6f));
    CHECK(std::memcmp(l.data(), mainInL.data(), sizeof(float) * N) == 0);
    CHECK(std::memcmp(r.data(), mainInR.data(), sizeof(float) * N) == 0);
    CHECK(compSilentSc.telemetry(Compressor::kTelInputL) > 0.75f);
    CHECK(compSilentSc.telemetry(Compressor::kTelInputR) > 0.55f);
}

TEST_CASE("b3c.compressor: nullptr sidechain parity, partial fallback and scalar isolation", "[fx][compressor][b3c]")
{
    const int detectMode = GENERATE(0, 1); // 0 = Peak, 1 = RMS
    CAPTURE(detectMode);

    // 1. Both sidechain pointers nullptr -> bit-exact parity with processVector(left, right).
    Compressor a, b;
    configureCompressor(a, detectMode);
    configureCompressor(b, detectMode);
    alignas(16) std::array<float, N> la{}, ra{}, lb{}, rb{};
    for (int blk = 0; blk < 6; ++blk)
    {
        fillSineBlock(la, 0.75f, blk);
        fillSineBlock(ra, 0.55f, blk);
        lb = la;
        rb = ra;
        const fx::ProcessContext ctx = fxtest::context(); // sidechainL == nullptr, sidechainR == nullptr
        REQUIRE(ctx.sidechainL == nullptr);
        REQUIRE(ctx.sidechainR == nullptr);
        a.process(la.data(), ra.data(), ctx);
        b.processVector(lb.data(), rb.data());
        CHECK(std::memcmp(la.data(), lb.data(), sizeof(float) * N) == 0);
        CHECK(std::memcmp(ra.data(), rb.data(), sizeof(float) * N) == 0);
    }
    CHECK(a.telemetry(Compressor::kTelMinGain) < 0.35f);

    // 2. Partial fallback (L != nullptr, R == nullptr): quiet main + loud scL drives GR; silent scL + loud main R
    // falls back to right channel.
    Compressor partialL;
    configureCompressor(partialL, detectMode);
    alignas(16) std::array<float, N> scLoud{}, scZero{};
    fillBlock(scZero, 0.0f);
    for (int blk = 0; blk < 8; ++blk)
    {
        fillSineBlock(la, 0.02f, blk);
        fillSineBlock(ra, 0.02f, blk);
        fillSineBlock(scLoud, 0.8f, blk);
        fx::ProcessContext ctx = fxtest::context();
        ctx.sidechainL = scLoud.data();
        ctx.sidechainR = nullptr;
        partialL.process(la.data(), ra.data(), ctx);
    }
    CHECK(partialL.telemetry(Compressor::kTelMinGain) < 0.35f);
    CHECK(partialL.telemetry(Compressor::kTelInputL) <= 0.021f);

    Compressor partialLFallbackR;
    configureCompressor(partialLFallbackR, detectMode);
    for (int blk = 0; blk < 8; ++blk)
    {
        fillSineBlock(la, 0.01f, blk);
        fillSineBlock(ra, 0.8f, blk); // main R loud -> keyR falls back to ra
        fx::ProcessContext ctx = fxtest::context();
        ctx.sidechainL = scZero.data();
        ctx.sidechainR = nullptr;
        partialLFallbackR.process(la.data(), ra.data(), ctx);
    }
    CHECK(partialLFallbackR.telemetry(Compressor::kTelMinGain) < 0.35f);

    // 3. Partial fallback (L == nullptr, R != nullptr): quiet main + loud scR drives GR; silent scR + loud main L
    // falls back to left channel.
    Compressor partialR;
    configureCompressor(partialR, detectMode);
    for (int blk = 0; blk < 8; ++blk)
    {
        fillSineBlock(la, 0.02f, blk);
        fillSineBlock(ra, 0.02f, blk);
        fillSineBlock(scLoud, 0.8f, blk);
        fx::ProcessContext ctx = fxtest::context();
        ctx.sidechainL = nullptr;
        ctx.sidechainR = scLoud.data();
        partialR.process(la.data(), ra.data(), ctx);
    }
    CHECK(partialR.telemetry(Compressor::kTelMinGain) < 0.35f);
    CHECK(partialR.telemetry(Compressor::kTelInputR) <= 0.021f);

    Compressor partialRFallbackL;
    configureCompressor(partialRFallbackL, detectMode);
    for (int blk = 0; blk < 8; ++blk)
    {
        fillSineBlock(la, 0.8f, blk); // main L loud -> keyL falls back to la
        fillSineBlock(ra, 0.01f, blk);
        fx::ProcessContext ctx = fxtest::context();
        ctx.sidechainL = nullptr;
        ctx.sidechainR = scZero.data();
        partialRFallbackL.process(la.data(), ra.data(), ctx);
    }
    CHECK(partialRFallbackL.telemetry(Compressor::kTelMinGain) < 0.35f);

    // 4. processScalar self-detects main audio (same result as nullptr ctx in Peak mode, independent of external key).
    Compressor scalarC, vecC;
    configureCompressor(scalarC, detectMode);
    configureCompressor(vecC, detectMode);
    fillSineBlock(la, 0.6f, 0);
    fillSineBlock(ra, 0.6f, 0);
    lb = la;
    rb = ra;
    scalarC.processScalar(la.data(), ra.data());
    vecC.processVector(lb.data(), rb.data());
    CHECK(std::memcmp(la.data(), lb.data(), sizeof(float) * N) == 0);
    CHECK(std::memcmp(ra.data(), rb.data(), sizeof(float) * N) == 0);
}

TEST_CASE("b3c.compressor: negative polarity SC and look-ahead main delay with external SC", "[fx][compressor][b3c]")
{
    Compressor comp;
    configureCompressor(comp, 0, 1); // Peak + look-ahead on
    alignas(16) std::array<float, N> l{}, r{}, scNeg{}, scZero{};
    fillBlock(scNeg, -0.8f);
    fillBlock(scZero, 0.0f);

    // Block 0: impulse on main with quiet tail; negative-polarity SC triggers GR while input meter reflects main.
    l.fill(0.02f);
    r.fill(0.02f);
    fx::ProcessContext ctx = fxtest::context();
    ctx.sidechainL = scNeg.data();
    ctx.sidechainR = scZero.data();
    comp.process(l.data(), r.data(), ctx);
    CHECK(comp.telemetry(Compressor::kTelInputL) == Catch::Approx(0.02f).margin(1e-6f));
    CHECK(comp.telemetry(Compressor::kTelMinGain) < 0.5f);
    CHECK(comp.latencySamples() > 0);

    // Silence SC for release recovery blocks: gain moves back toward unity.
    ctx.sidechainL = scZero.data();
    const float grLow = comp.telemetry(Compressor::kTelMinGain);
    for (int blk = 0; blk < 40; ++blk)
    {
        l.fill(0.02f);
        r.fill(0.02f);
        comp.process(l.data(), r.data(), ctx);
    }
    CHECK(comp.telemetry(Compressor::kTelMinGain) > grLow);
}

TEST_CASE("b3c.ducker: rising-edge threshold, hysteresis re-arm and reset/prepare re-arm", "[fx][ducker][b3c]")
{
    Ducker d;
    configureDucker(d, 1.0f);

    alignas(16) std::array<float, N> l{}, r{}, scL{}, scR{};
    fx::ProcessContext ctx = fxtest::context();
    ctx.triggerMask = 0u;

    // 1. Just below kScTriggerOn (0.0629f < 0.063f) does NOT trigger; output stays bit-exact.
    l.fill(0.5f);
    r.fill(0.5f);
    scL.fill(0.0629f);
    scR.fill(0.0f);
    ctx.sidechainL = scL.data();
    ctx.sidechainR = scR.data();
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() == 0);
    CHECK(d.gain() == Catch::Approx(1.0f).margin(1e-6f));
    CHECK(l[0] == 0.5f);

    // 2. At exact kScTriggerOn (0.063f) with triggerMask == 0 triggers ducking.
    l.fill(0.5f);
    r.fill(0.5f);
    scL.fill(Ducker::kScTriggerOn);
    scR.fill(0.0f);
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() != 0);
    CHECK(d.gain() < 1.0f);
    CHECK(l[N - 1] < 0.5f);
    CHECK(d.telemetry(Ducker::kTelEnvelope) > 0.0f);

    // 3. Keeping SC high (0.5f) across enough blocks for the envelope to finish does NOT re-trigger in a loop.
    scL.fill(0.5f);
    int idleBlocks = 0;
    for (int blk = 0; blk < 64; ++blk)
    {
        l.fill(0.5f);
        r.fill(0.5f);
        d.process(l.data(), r.data(), ctx);
        if (d.state() == 0)
            ++idleBlocks;
    }
    REQUIRE(idleBlocks >= 4);
    CHECK(d.state() == 0);
    CHECK(d.gain() == Catch::Approx(1.0f).margin(1e-5f));

    // 4. Inside hysteresis band (0.04f) and at exact kScTriggerOff (0.0316f, NOT <) does NOT re-arm.
    l.fill(0.5f);
    r.fill(0.5f);
    scL.fill(0.04f);
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() == 0);

    scL.fill(Ducker::kScTriggerOff);
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() == 0);

    scL.fill(0.5f);
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() == 0); // still disarmed!

    // 5. Dropping strictly below kScTriggerOff (0.0315f < 0.0316f) re-arms; next >= kScTriggerOn pulse fires again.
    scL.fill(0.0315f);
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() == 0);

    l.fill(0.5f);
    r.fill(0.5f);
    scL.fill(Ducker::kScTriggerOn);
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() != 0);
    CHECK(d.gain() < 1.0f);

    // 6. reset() re-arms scArmed_ even while SC stays continuously high (and preserves running envelope).
    scL.fill(0.5f);
    for (int blk = 0; blk < 64; ++blk)
    {
        l.fill(0.5f);
        r.fill(0.5f);
        d.process(l.data(), r.data(), ctx);
    }
    REQUIRE(d.state() == 0);
    d.reset();
    l.fill(0.5f);
    r.fill(0.5f);
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() != 0);
    CHECK(d.gain() < 1.0f);

    // 7. prepare() re-arms scArmed_ and resets state to idle so a fresh high pulse fires immediately.
    configureDucker(d, 1.0f);
    CHECK(d.state() == 0);
    l.fill(0.5f);
    r.fill(0.5f);
    scL.fill(0.0f);
    scR.fill(-0.25f); // negative-polarity pulse on right channel only
    d.process(l.data(), r.data(), ctx);
    CHECK(d.state() != 0);
    CHECK(d.gain() < 1.0f);
}

TEST_CASE("b3c.ducker: partial channels, nullptr legacy triggerMask parity and MIDI coexistence", "[fx][ducker][b3c]")
{
    alignas(16) std::array<float, N> l{}, r{}, sc{};

    // 1. nullptr sidechain matches legacy triggerMask behavior bit-for-bit, including midiTrackMask suppression.
    Ducker dCtx, dVec;
    configureDucker(dCtx, 0.8f);
    configureDucker(dVec, 0.8f);
    fx::ProcessContext ctx = fxtest::context();
    ctx.triggerMask = 1u;
    ctx.triggerOffset[0] = 12;

    l.fill(0.5f);
    r.fill(0.5f);
    std::array<float, N> lv = l, rv = r;
    dCtx.process(l.data(), r.data(), ctx);
    dVec.processVector(lv.data(), rv.data(), static_cast<float>(ctx.bpm), true, 12);
    CHECK(std::memcmp(l.data(), lv.data(), sizeof(float) * N) == 0);
    CHECK(std::memcmp(r.data(), rv.data(), sizeof(float) * N) == 0);
    CHECK(dCtx.state() != 0);

    // MIDI source suppressed when sidechain is nullptr and followMidi_ == false.
    Ducker dMidi;
    configureDucker(dMidi, 0.8f);
    ctx.midiTrackMask = 1u;
    l.fill(0.5f);
    r.fill(0.5f);
    dMidi.process(l.data(), r.data(), ctx);
    CHECK(dMidi.state() == 0);
    CHECK(l[0] == 0.5f);

    // External audio sidechain still triggers even when midiTrackMask suppresses the triggerMask bit.
    sc.fill(0.2f);
    ctx.sidechainL = sc.data();
    ctx.sidechainR = nullptr;
    l.fill(0.5f);
    r.fill(0.5f);
    dMidi.process(l.data(), r.data(), ctx);
    CHECK(dMidi.state() != 0);
    CHECK(dMidi.gain() < 1.0f);

    // Switching back to nullptr sidechain re-arms scArmed_; next high external pulse fires immediately.
    ctx.triggerMask = 0u;
    ctx.midiTrackMask = 0u;
    ctx.sidechainL = nullptr;
    ctx.sidechainR = nullptr;
    for (int blk = 0; blk < 64; ++blk)
    {
        l.fill(0.5f);
        r.fill(0.5f);
        dMidi.process(l.data(), r.data(), ctx);
    }
    REQUIRE(dMidi.state() == 0);
    ctx.sidechainL = nullptr;
    ctx.sidechainR = sc.data(); // right-only fallback
    l.fill(0.5f);
    r.fill(0.5f);
    dMidi.process(l.data(), r.data(), ctx);
    CHECK(dMidi.state() != 0);
    CHECK(dMidi.gain() < 1.0f);

    // 2. PR-B7A P0-2 contract: when external SC is connected (sidechainL || sidechainR), Ducker triggers
    // EXCLUSIVELY from audioTrigger and ignores legacy SOURCE / ctx.triggerMask.
    for (int blk = 0; blk < 64; ++blk)
    {
        l.fill(0.5f);
        r.fill(0.5f);
        dMidi.process(l.data(), r.data(), ctx);
    }
    REQUIRE(dMidi.state() == 0);
    // 2a. SC held high (disarmed): simultaneous triggerMask hit MUST be ignored.
    ctx.triggerMask = 1u;
    ctx.triggerOffset[0] = 0;
    l.fill(0.5f);
    r.fill(0.5f);
    dMidi.process(l.data(), r.data(), ctx);
    CHECK(dMidi.state() == 0);
    CHECK(dMidi.gain() == 1.0f);
    CHECK(l[0] == 0.5f);

    // 2b. SC silent (0.0f, armed): simultaneous triggerMask hit MUST still be ignored.
    sc.fill(0.0f);
    ctx.sidechainL = sc.data();
    ctx.sidechainR = sc.data();
    dMidi.process(l.data(), r.data(), ctx); // drop below kScTriggerOff to re-arm
    l.fill(0.5f);
    r.fill(0.5f);
    dMidi.process(l.data(), r.data(), ctx);
    CHECK(dMidi.state() == 0);
    CHECK(dMidi.gain() == 1.0f);
    CHECK(l[0] == 0.5f);

    // 2c. External SC disconnected (nullptr, nullptr): legacy sequencer triggerMask triggers Ducker again.
    ctx.sidechainL = nullptr;
    ctx.sidechainR = nullptr;
    l.fill(0.5f);
    r.fill(0.5f);
    dMidi.process(l.data(), r.data(), ctx);
    CHECK(dMidi.state() != 0);
    CHECK(dMidi.gain() < 1.0f);
}
