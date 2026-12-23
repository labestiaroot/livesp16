// PR-B4C Pass 1A forensic tests for the DSP/Engine telemetry pipeline:
//   - All 11 instrumented EffectBase::fillTelemetry() implementations (48 kHz & 44.1 kHz, silence, active signal,
//     external sidechain, impulses/NaN/Inf safety, reset).
//   - FxShell::fillTelemetry() and FxProcessor::fillTelemetry() gating and forwarding.
//   - SpectrumTap::pushStereoPrePost() / popPrePostBlock() (null guard, stereo->mono average, FIFO order, overflow
//     drop policy, ring wrap-around, epoch invalidation).
//   - FxSlotBank focused-slot gating, stereo correlation (+1 / -1 / silence / non-finite), Send chain metering, and
//     publish() reset on switch/clear.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SpectrumTap.h"
#include "fx/EffectBase.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"
#include "fx/FxShell.h"
#include "fx/effects/AutoFilter.h"
#include "fx/effects/Chorus.h"
#include "fx/effects/Compressor.h"
#include "fx/effects/Ducker.h"
#include "fx/effects/Effects.h"
#include "fx/effects/Flanger.h"
#include "fx/effects/InsertDelay.h"
#include "fx/effects/MasterLimiter.h"
#include "fx/effects/MultiDelay.h"
#include "fx/effects/Phaser.h"
#include "fx/effects/SendDelay.h"
#include "fx/effects/StudioComp.h"
#include "unit/engine/FxBankTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <string_view>
#include <type_traits>

namespace
{
constexpr int kN = base::kBlockFrames;

static_assert(std::is_trivially_copyable_v<fx::EffectTelemetry>);

fx::ProcessContext makeCtx(double fs, double bpm = 120.0, bool running = true) noexcept
{
    fx::ProcessContext ctx{fs, bpm, running, 0u, {}, 0u};
    ctx.triggerOffset.fill(-1);
    return ctx;
}

void fillSine(std::array<float, kN>& l, std::array<float, kN>& r, double fs, double freqHz, float amp, int& phase,
              float rSign = 1.0f) noexcept
{
    const double w = 2.0 * std::numbers::pi * freqHz / fs;
    for (int i = 0; i < kN; ++i, ++phase)
    {
        const float s = amp * static_cast<float>(std::sin(w * static_cast<double>(phase)));
        const auto idx = static_cast<std::size_t>(i);
        l[idx] = s;
        r[idx] = rSign * s;
    }
}

void checkAllFiniteAndBounded(const fx::EffectTelemetry& tel)
{
    CHECK(std::isfinite(tel.grDb));
    CHECK(tel.grDb >= -96.0f);
    CHECK(tel.grDb <= 0.0f);
    CHECK(std::isfinite(tel.scDb));
    CHECK(tel.scDb >= -96.0f);
    CHECK(tel.scDb <= 12.0f);
    CHECK(std::isfinite(tel.lfoPhase01));
    CHECK(tel.lfoPhase01 >= 0.0f);
    CHECK(tel.lfoPhase01 < 1.0f);
    CHECK(std::isfinite(tel.envFollow01));
    CHECK(tel.envFollow01 >= 0.0f);
    CHECK(tel.envFollow01 <= 1.0f);
    for (float tap : tel.tapLevels)
    {
        CHECK(std::isfinite(tap));
        CHECK(tap >= 0.0f);
        CHECK(tap <= 1.0f);
    }
}

void runBlocks(fx::EffectBase& fxObj, int blocks, double fs, float amp, const float* scL = nullptr,
               const float* scR = nullptr, double freqHz = 440.0, int* phaseInOut = nullptr,
               std::uint32_t triggerMask = 0u)
{
    int localPhase = 0;
    int& phase = phaseInOut != nullptr ? *phaseInOut : localPhase;
    fx::ProcessContext ctx = makeCtx(fs);
    ctx.sidechainL = scL;
    ctx.sidechainR = scR;
    ctx.triggerMask = triggerMask;
    if (triggerMask != 0u)
        ctx.triggerOffset[0] = 0;
    for (int b = 0; b < blocks; ++b)
    {
        std::array<float, kN> l{};
        std::array<float, kN> r{};
        if (amp > 0.0f)
            fillSine(l, r, fs, freqHz, amp, phase);
        fxObj.process(l.data(), r.data(), ctx);
    }
}

void runImpulseAndNonFinite(fx::EffectBase& fxObj, double fs, bool passSidechain)
{
    fx::ProcessContext ctx = makeCtx(fs);
    std::array<float, kN> l{};
    std::array<float, kN> r{};
    std::array<float, kN> scL{};
    std::array<float, kN> scR{};
    l[0] = 100.0f;
    r[0] = -100.0f;
    scL[0] = std::numeric_limits<float>::quiet_NaN();
    scR[0] = std::numeric_limits<float>::infinity();
    scL[1] = 50.0f;
    scR[1] = -50.0f;
    if (passSidechain)
    {
        ctx.sidechainL = scL.data();
        ctx.sidechainR = scR.data();
    }
    fxObj.process(l.data(), r.data(), ctx);
    fx::EffectTelemetry tel{};
    fxObj.fillTelemetry(tel);
    checkAllFiniteAndBounded(tel);
}

int findType(const engine::fxbank::FxSlotBank& bank, fx::SlotKind kind, std::string_view id) noexcept
{
    const auto list = bank.types(kind);
    for (std::size_t i = 0; i < list.size(); ++i)
        if (list[i] != nullptr && list[i]->id == id)
            return static_cast<int>(i);
    return -1;
}
} // namespace

TEST_CASE("b4c.telemetry: dynamics effects (Compressor, StudioComp, MasterLimiter, Ducker) fillTelemetry",
          "[engine][fx][telemetry][b4c]")
{
    const std::array<double, 2> rates{48000.0, 44100.0};

    SECTION("Compressor: GR, internal vs external sidechain, scalar/vector, reset, non-finite")
    {
        for (double fs : rates)
        {
            fx::effects::Compressor comp;
            comp.prepare(fs, kN);
            comp.setParam(0, 0.2f);
            comp.setParam(1, 0.8f);
            comp.setParam(2, 0.05f);
            comp.setParam(3, 0.2f);
            comp.setParam(5, 1.0f);
            comp.reset();

            fx::EffectTelemetry tel{};
            comp.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb == Catch::Approx(0.0f));
            CHECK(tel.scDb == Catch::Approx(-96.0f));

            runBlocks(comp, 16, fs, 0.8f);
            tel = {};
            comp.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb < -0.5f);
            CHECK(tel.scDb == Catch::Approx(-96.0f));

            std::array<float, kN> keyL{};
            std::array<float, kN> keyR{};
            int keyPhase = 0;
            fillSine(keyL, keyR, fs, 200.0, 0.8f, keyPhase);
            runBlocks(comp, 16, fs, 0.01f, keyL.data(), keyR.data());
            tel = {};
            comp.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb < -0.5f);
            CHECK(tel.scDb > -10.0f);

            std::array<float, kN> sl{};
            std::array<float, kN> sr{};
            sl.fill(0.2f);
            sr.fill(0.2f);
            comp.processScalar(sl.data(), sr.data());
            tel = {};
            comp.fillTelemetry(tel);
            CHECK(tel.scDb == Catch::Approx(-96.0f));

            comp.processVector(sl.data(), sr.data());
            tel = {};
            comp.fillTelemetry(tel);
            CHECK(tel.scDb == Catch::Approx(-96.0f));

            runBlocks(comp, 8, fs, 0.01f, keyL.data(), keyR.data());
            comp.reset();
            tel = {};
            comp.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.scDb == Catch::Approx(-96.0f));

            runImpulseAndNonFinite(comp, fs, true);
        }
    }

    SECTION("StudioComp: GR, external sidechain, LISTEN mode (scFilter == 3), reset, non-finite")
    {
        for (double fs : rates)
        {
            fx::effects::StudioComp sc;
            sc.prepare(fs, kN);
            sc.setParam(0, 0.2f);
            sc.setParam(1, 0.6f);
            sc.setParam(2, 0.1f);
            sc.setParam(3, 0.2f);
            sc.setParam(4, 0.0f);
            sc.setParam(5, 1.0f);
            sc.reset();

            runBlocks(sc, 16, fs, 0.8f);
            fx::EffectTelemetry tel{};
            sc.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb < -0.5f);
            CHECK(tel.scDb == Catch::Approx(-96.0f));

            std::array<float, kN> keyL{};
            std::array<float, kN> keyR{};
            int keyPhase = 0;
            fillSine(keyL, keyR, fs, 300.0, 0.8f, keyPhase);
            runBlocks(sc, 16, fs, 0.01f, keyL.data(), keyR.data());
            tel = {};
            sc.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb < -0.5f);
            CHECK(tel.scDb > -10.0f);

            sc.setOption(fx::effects::StudioComp::kOptScFilter, 3);
            runBlocks(sc, 2, fs, 0.01f, keyL.data(), keyR.data());
            tel = {};
            sc.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb == Catch::Approx(0.0f));
            CHECK(tel.scDb > -10.0f);

            runBlocks(sc, 2, fs, 0.4f);
            tel = {};
            sc.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.scDb == Catch::Approx(-96.0f));

            sc.setOption(fx::effects::StudioComp::kOptScFilter, 0);
            runImpulseAndNonFinite(sc, fs, true);
            sc.reset();
            tel = {};
            sc.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.scDb == Catch::Approx(-96.0f));
        }
    }

    SECTION("MasterLimiter: silence, limiting GR past lookahead, reset, high impulse")
    {
        for (double fs : rates)
        {
            fx::effects::MasterLimiter lim;
            lim.prepare(fs, kN);
            lim.setParam(0, 0.8f);
            lim.setParam(1, 0.5f);
            lim.setParam(2, 0.3f);
            lim.reset();

            runBlocks(lim, 8, fs, 0.0f);
            fx::EffectTelemetry tel{};
            lim.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb == Catch::Approx(0.0f));

            runBlocks(lim, 20, fs, 0.6f);
            tel = {};
            lim.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb < -1.0f);

            runImpulseAndNonFinite(lim, fs, false);
            lim.reset();
            runBlocks(lim, 4, fs, 0.0f);
            tel = {};
            lim.fillTelemetry(tel);
            checkAllFiniteAndBounded(tel);
            CHECK(tel.grDb == Catch::Approx(0.0f));
        }
    }

    SECTION("Ducker: triggerMask, external SC rising edge, scalar/vector clear, reset, non-finite")
    {
        fx::effects::Ducker dk;
        dk.prepare(48000.0, kN);
        dk.setParam(0, 0.01f);
        dk.setParam(2, 0.1f);
        dk.setParam(5, 1.0f);
        dk.setOption(fx::effects::Ducker::kOptSource, 0);
        dk.reset();

        fx::EffectTelemetry tel{};
        dk.fillTelemetry(tel);
        checkAllFiniteAndBounded(tel);
        CHECK(tel.grDb == Catch::Approx(0.0f));
        CHECK(tel.scDb == Catch::Approx(-96.0f));
        CHECK(tel.envFollow01 == Catch::Approx(0.0f));

        std::array<float, kN> keyL{};
        std::array<float, kN> keyR{};
        int keyPhase = 0;
        fillSine(keyL, keyR, 48000.0, 120.0, 0.5f, keyPhase);
        runBlocks(dk, 10, 48000.0, 0.5f, keyL.data(), keyR.data());
        tel = {};
        dk.fillTelemetry(tel);
        checkAllFiniteAndBounded(tel);
        CHECK(tel.scDb > -10.0f);
        CHECK(tel.grDb < -0.5f);
        CHECK(tel.envFollow01 > 0.05f);

        dk.reset();
        runBlocks(dk, 10, 48000.0, 0.5f, nullptr, nullptr, 440.0, nullptr, 1u);
        tel = {};
        dk.fillTelemetry(tel);
        checkAllFiniteAndBounded(tel);
        CHECK(tel.scDb == Catch::Approx(-96.0f));
        CHECK(tel.grDb < -0.5f);
        CHECK(tel.envFollow01 > 0.05f);

        std::array<float, kN> sl{};
        std::array<float, kN> sr{};
        sl.fill(0.5f);
        sr.fill(0.5f);
        dk.processScalar(sl.data(), sr.data(), 120.0f, true, 0);
        tel = {};
        dk.fillTelemetry(tel);
        CHECK(tel.scDb == Catch::Approx(-96.0f));

        dk.processVector(sl.data(), sr.data(), 120.0f, true, 0);
        tel = {};
        dk.fillTelemetry(tel);
        CHECK(tel.scDb == Catch::Approx(-96.0f));

        runBlocks(dk, 4, 48000.0, 0.5f, keyL.data(), keyR.data());
        dk.reset();
        tel = {};
        dk.fillTelemetry(tel);
        CHECK(tel.scDb == Catch::Approx(-96.0f));

        runImpulseAndNonFinite(dk, 48000.0, true);
    }
}

TEST_CASE("b4c.telemetry: modulation effects (AutoFilter, Chorus, Flanger, Phaser) fillTelemetry",
          "[engine][fx][telemetry][b4c]")
{
    SECTION("AutoFilter: lfoPhase01 advance, envFollow01, external vs internal SC, reset, non-finite")
    {
        fx::effects::AutoFilter af;
        af.prepare(48000.0, kN);
        af.setParam(0, 0.5f);
        af.setParam(1, 0.3f);
        af.setParam(2, 0.2f);
        af.setParam(3, 0.8f);
        af.setParam(4, 0.5f);
        af.setParam(5, 1.0f);
        af.setOption(fx::effects::AutoFilter::kOptLfo, 1);
        af.reset();

        std::array<float, kN> keyL{};
        std::array<float, kN> keyR{};
        int keyPhase = 0;
        fillSine(keyL, keyR, 48000.0, 220.0, 0.7f, keyPhase);
        int mainPhase = 0;
        runBlocks(af, 2, 48000.0, 0.5f, keyL.data(), keyR.data(), 440.0, &mainPhase);
        fx::EffectTelemetry t1{};
        af.fillTelemetry(t1);
        checkAllFiniteAndBounded(t1);

        runBlocks(af, 12, 48000.0, 0.5f, keyL.data(), keyR.data(), 440.0, &mainPhase);
        fx::EffectTelemetry t2{};
        af.fillTelemetry(t2);
        checkAllFiniteAndBounded(t2);
        CHECK(t2.lfoPhase01 != Catch::Approx(t1.lfoPhase01));
        CHECK(t2.envFollow01 > 0.05f);
        CHECK(t2.scDb > -10.0f);

        runBlocks(af, 4, 48000.0, 0.5f, nullptr, nullptr, 440.0, &mainPhase);
        fx::EffectTelemetry t3{};
        af.fillTelemetry(t3);
        checkAllFiniteAndBounded(t3);
        CHECK(t3.scDb == Catch::Approx(-96.0f));

        runImpulseAndNonFinite(af, 48000.0, true);
        af.reset();
        fx::EffectTelemetry tReset{};
        af.fillTelemetry(tReset);
        checkAllFiniteAndBounded(tReset);
        CHECK(tReset.envFollow01 == Catch::Approx(0.0f));
        CHECK(tReset.scDb == Catch::Approx(-96.0f));
    }

    auto verifyLfoEffect = [](fx::EffectBase& fxObj, double fs)
    {
        fxObj.prepare(fs, kN);
        fxObj.setParam(0, 0.5f);
        fxObj.setParam(1, 0.6f);
        fxObj.setParam(2, 0.25f);
        fxObj.setParam(5, 1.0f);
        fxObj.reset();

        fx::EffectTelemetry t0{};
        fxObj.fillTelemetry(t0);
        checkAllFiniteAndBounded(t0);

        int phase = 0;
        runBlocks(fxObj, 2, fs, 0.5f, nullptr, nullptr, 440.0, &phase);
        fx::EffectTelemetry t1{};
        fxObj.fillTelemetry(t1);
        checkAllFiniteAndBounded(t1);

        runBlocks(fxObj, 20, fs, 0.5f, nullptr, nullptr, 440.0, &phase);
        fx::EffectTelemetry t2{};
        fxObj.fillTelemetry(t2);
        checkAllFiniteAndBounded(t2);
        CHECK(t2.lfoPhase01 != Catch::Approx(t1.lfoPhase01));

        fxObj.retrigger();
        runBlocks(fxObj, 2, fs, 0.0f, nullptr, nullptr, 440.0, &phase);
        fx::EffectTelemetry tRetrig{};
        fxObj.fillTelemetry(tRetrig);
        checkAllFiniteAndBounded(tRetrig);

        runImpulseAndNonFinite(fxObj, fs, false);
    };

    SECTION("Chorus lfoPhase01 advances and stays finite in [0, 1)")
    {
        fx::Chorus chorus;
        verifyLfoEffect(chorus, 48000.0);
        verifyLfoEffect(chorus, 44100.0);
    }

    SECTION("Flanger lfoPhase01 advances and stays finite in [0, 1)")
    {
        fx::Flanger flanger;
        verifyLfoEffect(flanger, 48000.0);
        verifyLfoEffect(flanger, 44100.0);
    }

    SECTION("Phaser lfoPhase01 advances and stays finite in [0, 1)")
    {
        fx::Phaser phaser;
        verifyLfoEffect(phaser, 48000.0);
        verifyLfoEffect(phaser, 44100.0);
    }
}

TEST_CASE("b4c.telemetry: delay effects (InsertDelay, SendDelay, MultiDelay) tapLevels fillTelemetry",
          "[engine][fx][telemetry][b4c]")
{
    SECTION("InsertDelay: taps 0..1 active on echo, 2..7 zero, decay on silence, reset clears")
    {
        fx::InsertDelay delay;
        delay.prepare(48000.0, kN);
        delay.setParam(0, 0.0f);
        delay.setParam(1, 0.5f);
        delay.setParam(2, 1.0f);
        delay.setParam(5, 1.0f);
        delay.reset();

        runBlocks(delay, 30, 48000.0, 0.6f);
        fx::EffectTelemetry tel{};
        delay.fillTelemetry(tel);
        checkAllFiniteAndBounded(tel);
        CHECK(tel.tapLevels[0] > 0.05f);
        CHECK(tel.tapLevels[1] > 0.05f);
        for (std::size_t i = 2; i < tel.tapLevels.size(); ++i)
            CHECK(tel.tapLevels[i] == Catch::Approx(0.0f));

        const float peakBeforeSilence = tel.tapLevels[0];
        runBlocks(delay, 25, 48000.0, 0.0f);
        fx::EffectTelemetry decayed{};
        delay.fillTelemetry(decayed);
        checkAllFiniteAndBounded(decayed);
        CHECK(decayed.tapLevels[0] < peakBeforeSilence);

        runImpulseAndNonFinite(delay, 48000.0, false);
        delay.reset();
        fx::EffectTelemetry tReset{};
        delay.fillTelemetry(tReset);
        for (float lv : tReset.tapLevels)
            CHECK(lv == Catch::Approx(0.0f));
    }

    SECTION("SendDelay: taps 0..1 active on echo, 2..7 zero, decay on silence, reset clears")
    {
        fx::SendDelay delay;
        delay.prepare(48000.0, kN);
        delay.setParam(0, 0.0f);
        delay.setParam(1, 0.5f);
        delay.setParam(2, 1.0f);
        delay.setParam(3, 0.0f);
        delay.setParam(4, 0.5f);
        delay.setParam(5, 1.0f);
        delay.reset();

        runBlocks(delay, 30, 48000.0, 0.6f);
        fx::EffectTelemetry tel{};
        delay.fillTelemetry(tel);
        checkAllFiniteAndBounded(tel);
        CHECK(tel.tapLevels[0] > 0.05f);
        CHECK(tel.tapLevels[1] > 0.05f);
        for (std::size_t i = 2; i < tel.tapLevels.size(); ++i)
            CHECK(tel.tapLevels[i] == Catch::Approx(0.0f));

        const float peakBeforeSilence = tel.tapLevels[0];
        runBlocks(delay, 25, 48000.0, 0.0f);
        fx::EffectTelemetry decayed{};
        delay.fillTelemetry(decayed);
        checkAllFiniteAndBounded(decayed);
        CHECK(decayed.tapLevels[0] < peakBeforeSilence);

        runImpulseAndNonFinite(delay, 48000.0, false);
        delay.reset();
        fx::EffectTelemetry tReset{};
        delay.fillTelemetry(tReset);
        for (float lv : tReset.tapLevels)
            CHECK(lv == Catch::Approx(0.0f));
    }

    SECTION("MultiDelay: DigitalStereo (2 taps), DualTap (4 taps), Diffused (6 taps), crossfade, reset")
    {
        fx::effects::MultiDelay md;
        md.prepare(48000.0, kN);
        md.setParam(0, 0.0f);
        md.setParam(1, 0.6f);
        md.setParam(2, 0.7f);
        md.setParam(3, 0.3f);
        md.setParam(4, 0.5f);
        md.setParam(5, 1.0f);
        md.setOption(fx::effects::MultiDelay::kOptAlgo, fx::effects::MultiDelay::kDigitalStereo);
        md.reset();

        runBlocks(md, 60, 48000.0, 0.6f);
        fx::EffectTelemetry tDig{};
        md.fillTelemetry(tDig);
        checkAllFiniteAndBounded(tDig);
        CHECK(tDig.tapLevels[0] > 0.05f);
        CHECK(tDig.tapLevels[1] > 0.05f);
        for (std::size_t i = 2; i < tDig.tapLevels.size(); ++i)
            CHECK(tDig.tapLevels[i] == Catch::Approx(0.0f));

        md.setOption(fx::effects::MultiDelay::kOptAlgo, fx::effects::MultiDelay::kDualTap);
        runBlocks(md, 3, 48000.0, 0.6f);
        CHECK(md.crossfading());
        fx::EffectTelemetry tFade{};
        md.fillTelemetry(tFade);
        checkAllFiniteAndBounded(tFade);

        runBlocks(md, 60, 48000.0, 0.6f);
        fx::EffectTelemetry tDual{};
        md.fillTelemetry(tDual);
        checkAllFiniteAndBounded(tDual);
        for (std::size_t i = 0; i < 4; ++i)
            CHECK(tDual.tapLevels[i] > 0.02f);
        for (std::size_t i = 4; i < tDual.tapLevels.size(); ++i)
            CHECK(tDual.tapLevels[i] == Catch::Approx(0.0f));

        md.setOption(fx::effects::MultiDelay::kOptAlgo, fx::effects::MultiDelay::kDiffused);
        runBlocks(md, 70, 48000.0, 0.6f);
        fx::EffectTelemetry tDiff{};
        md.fillTelemetry(tDiff);
        checkAllFiniteAndBounded(tDiff);
        for (std::size_t i = 0; i < 6; ++i)
            CHECK(tDiff.tapLevels[i] > 0.02f);
        CHECK(tDiff.tapLevels[6] == Catch::Approx(0.0f));
        CHECK(tDiff.tapLevels[7] == Catch::Approx(0.0f));

        runImpulseAndNonFinite(md, 48000.0, false);
        md.reset();
        fx::EffectTelemetry tReset{};
        md.fillTelemetry(tReset);
        for (float lv : tReset.tapLevels)
            CHECK(lv == Catch::Approx(0.0f));
    }
}

TEST_CASE("b4c.telemetry: FxShell and FxProcessor gate and forward fillTelemetry", "[engine][fx][telemetry][b4c]")
{
    SECTION("FxShell ignores null/inactive effect and forwards when running")
    {
        alignas(16) float scratchL[kN]{};
        alignas(16) float scratchR[kN]{};
        fx::FxShell emptyShell;
        emptyShell.prepare(nullptr, fx::effects::kCompressorEffect.shell, 48000.0, fx::SlotKind::Insert, scratchL,
                           scratchR);
        fx::EffectTelemetry out{};
        out.grDb = -12.0f;
        emptyShell.fillTelemetry(out);
        CHECK(out.grDb == Catch::Approx(-12.0f));

        fx::effects::Compressor comp;
        comp.prepare(48000.0, kN);
        fx::FxShell shell;
        shell.prepare(comp, fx::effects::kCompressorEffect.shell, 48000.0, fx::SlotKind::Insert, scratchL, scratchR);
        shell.setParam(0, 0.15f);
        shell.setParam(1, 0.8f);
        shell.setParam(2, 0.05f);
        shell.setParam(3, 0.2f);
        shell.setParam(5, 1.0f);

        out = {};
        out.grDb = -7.0f;
        shell.fillTelemetry(out);
        CHECK(out.grDb == Catch::Approx(-7.0f));

        shell.activate(false);
        const auto ctx = makeCtx(48000.0);
        int phase = 0;
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 16; ++b)
        {
            std::array<float, kN> l{};
            std::array<float, kN> r{};
            fillSine(l, r, 48000.0, 440.0, 0.8f, phase);
            (void)shell.process(l.data(), r.data(), ctx, true);
        }
        out = {};
        shell.fillTelemetry(out);
        checkAllFiniteAndBounded(out);
        CHECK(out.grDb < -0.5f);
    }

    SECTION("FxProcessor gates off/disabled/bypassed slots and forwards active slot")
    {
        const auto types = fx::listFor(fx::EffectRegistry::builtin(), fx::SlotKind::Insert);
        int compType = -1;
        for (std::size_t i = 0; i < types.size(); ++i)
            if (types[i] != nullptr && types[i]->id == "compressor")
                compType = static_cast<int>(i);
        REQUIRE(compType >= 0);

        fx::FxProcessor proc;
        proc.build(fx::SlotKind::Insert, types);
        REQUIRE(proc.prepare(48000.0, kN));

        fx::EffectTelemetry out{};
        out.grDb = -9.0f;
        proc.fillTelemetry(out);
        CHECK(out.grDb == Catch::Approx(-9.0f));

        proc.setParam(compType, 0, 0.15f);
        proc.setParam(compType, 1, 0.8f);
        proc.setParam(compType, 2, 0.05f);
        proc.setParam(compType, 3, 0.2f);
        proc.setParam(compType, 5, 1.0f);
        proc.requestType(compType);

        const auto ctx = makeCtx(48000.0);
        int phase = 0;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 16; ++b)
            {
                std::array<float, kN> l{};
                std::array<float, kN> r{};
                fillSine(l, r, 48000.0, 440.0, 0.8f, phase);
                (void)proc.process(l.data(), r.data(), ctx);
            }
        }
        out = {};
        proc.fillTelemetry(out);
        checkAllFiniteAndBounded(out);
        CHECK(out.grDb < -0.5f);

        proc.setBypass(true);
        out = {};
        out.grDb = -5.0f;
        proc.fillTelemetry(out);
        CHECK(out.grDb == Catch::Approx(-5.0f));

        proc.setBypass(false);
        proc.setDisabled(true);
        out = {};
        out.grDb = -3.0f;
        proc.fillTelemetry(out);
        CHECK(out.grDb == Catch::Approx(-3.0f));
    }
}

TEST_CASE("b4c.telemetry: SpectrumTap pre/post ring order, overflow drop, wrap-around, and epoch reset",
          "[engine][fx][spectrumTap][b4c]")
{
    engine::fxbank::SpectrumTap tap;
    engine::fxbank::SpectrumTap::Block preOut{};
    engine::fxbank::SpectrumTap::Block postOut{};

    std::array<float, kN> dummy{};
    dummy.fill(0.5f);
    tap.pushStereoPrePost(nullptr, dummy.data(), dummy.data(), dummy.data());
    tap.pushStereoPrePost(dummy.data(), nullptr, dummy.data(), dummy.data());
    tap.pushStereoPrePost(dummy.data(), dummy.data(), nullptr, dummy.data());
    tap.pushStereoPrePost(dummy.data(), dummy.data(), dummy.data(), nullptr);
    CHECK(tap.sizeApprox() == 0u);
    CHECK_FALSE(tap.popPrePostBlock(preOut, postOut));

    std::array<float, kN> preL{};
    std::array<float, kN> preR{};
    std::array<float, kN> postL{};
    std::array<float, kN> postR{};
    preL.fill(0.2f);
    preR.fill(0.6f);
    postL.fill(-0.8f);
    postR.fill(0.0f);
    tap.pushStereoPrePost(preL.data(), preR.data(), postL.data(), postR.data());
    REQUIRE(tap.popPrePostBlock(preOut, postOut));
    CHECK(preOut[0] == Catch::Approx(0.4f));
    CHECK(preOut[kN - 1] == Catch::Approx(0.4f));
    CHECK(postOut[0] == Catch::Approx(-0.4f));
    CHECK(postOut[kN - 1] == Catch::Approx(-0.4f));

    for (std::size_t k = 0; k < engine::fxbank::SpectrumTap::kCapacity + 4; ++k)
    {
        const float v = static_cast<float>(k + 1) * 0.01f;
        preL.fill(v);
        preR.fill(v);
        postL.fill(-v);
        postR.fill(-v);
        tap.pushStereoPrePost(preL.data(), preR.data(), postL.data(), postR.data());
    }
    CHECK(tap.sizeApprox() == engine::fxbank::SpectrumTap::kCapacity);
    for (std::size_t k = 0; k < engine::fxbank::SpectrumTap::kCapacity; ++k)
    {
        const float expected = static_cast<float>(k + 1) * 0.01f;
        REQUIRE(tap.popPrePostBlock(preOut, postOut));
        CHECK(preOut[0] == Catch::Approx(expected));
        CHECK(postOut[0] == Catch::Approx(-expected));
    }
    CHECK_FALSE(tap.popPrePostBlock(preOut, postOut));

    for (std::size_t k = 0; k < 3 * engine::fxbank::SpectrumTap::kCapacity; ++k)
    {
        const float v = static_cast<float>(k) * 0.005f;
        preL.fill(v);
        preR.fill(v);
        postL.fill(v * 2.0f);
        postR.fill(v * 2.0f);
        tap.pushStereoPrePost(preL.data(), preR.data(), postL.data(), postR.data());
        REQUIRE(tap.popPrePostBlock(preOut, postOut));
        CHECK(preOut[10] == Catch::Approx(v));
        CHECK(postOut[10] == Catch::Approx(v * 2.0f));
    }

    const std::uint64_t e0 = tap.currentEpoch();
    preL.fill(0.11f);
    preR.fill(0.11f);
    postL.fill(0.22f);
    postR.fill(0.22f);
    tap.pushStereoPrePost(preL.data(), preR.data(), postL.data(), postR.data());
    tap.pushStereoPrePost(preL.data(), preR.data(), postL.data(), postR.data());
    tap.bumpEpoch();
    REQUIRE(tap.currentEpoch() == e0 + 1u);

    preL.fill(0.77f);
    preR.fill(0.77f);
    postL.fill(0.88f);
    postR.fill(0.88f);
    tap.pushStereoPrePost(preL.data(), preR.data(), postL.data(), postR.data());
    REQUIRE(tap.popPrePostBlock(preOut, postOut));
    CHECK(preOut[0] == Catch::Approx(0.77f));
    CHECK(postOut[0] == Catch::Approx(0.88f));
    CHECK_FALSE(tap.popPrePostBlock(preOut, postOut));
    CHECK(tap.sizeApprox() == 0u);
}

TEST_CASE("b4c.telemetry: FxSlotBank correlation, focused slot gating, send chain, and reset",
          "[engine][fx][slotbank][telemetry][b4c]")
{
    engine::fxbank::FxSlotBank bank;
    banktest::build(bank, 48000.0);

    const int gainType = findType(bank, fx::SlotKind::Insert, "gainTest");
    const int compType = findType(bank, fx::SlotKind::Insert, "compressor");
    const int sendDelayType = findType(bank, fx::SlotKind::Send, "delayBus");
    REQUIRE(gainType >= 0);
    REQUIRE(compType >= 0);
    REQUIRE(sendDelayType >= 0);

    const int slot0 = engine::fxbank::insertSlot(0, 0);
    const int slot3 = engine::fxbank::insertSlot(1, 0);
    const int send0 = engine::fxbank::sendASlot(0);

    bank.setType(slot0, gainType);
    bank.setKnob(slot0, gainType, 0, 1.0f);
    bank.setKnob(slot0, gainType, 5, 1.0f);
    bank.setType(slot3, compType);
    bank.setKnob(slot3, compType, 0, 0.1f);
    bank.setKnob(slot3, compType, 1, 0.8f);
    bank.setKnob(slot3, compType, 2, 0.05f);
    bank.setKnob(slot3, compType, 5, 1.0f);
    bank.setType(send0, sendDelayType);
    bank.setKnob(send0, sendDelayType, 0, 0.0f);
    bank.setKnob(send0, sendDelayType, 1, 0.5f);
    bank.setKnob(send0, sendDelayType, 5, 1.0f);

    const auto ctx = makeCtx(48000.0);
    (void)bank.beginBlock(ctx, false);

    base::rt::ScopedRealtimeThread rt;
    bank.setMeteredSlot(slot0);
    int ph0 = 0;
    int ph3 = 0;
    for (int b = 0; b < 12; ++b)
    {
        std::array<float, kN> l0{};
        std::array<float, kN> r0{};
        std::array<float, kN> l3{};
        std::array<float, kN> r3{};
        fillSine(l0, r0, 48000.0, 440.0, 0.5f, ph0, 1.0f);
        fillSine(l3, r3, 48000.0, 440.0, 0.95f, ph3, -1.0f);
        bank.processTrackChain(0, l0.data(), r0.data());
        bank.processTrackChain(1, l3.data(), r3.data());
    }
    engine::fxbank::FxMeterFeed feed{};
    bank.publish(feed);
    CHECK(feed.inPeakStereo[0] == Catch::Approx(0.5f).margin(0.02f));
    CHECK(feed.inPeakStereo[1] == Catch::Approx(0.5f).margin(0.02f));
    CHECK(feed.correlation > 0.99f);
    CHECK(feed.grDb == Catch::Approx(0.0f));
    const std::uint32_t seqAfterSlot0 = feed.telemetrySeq;
    CHECK(seqAfterSlot0 >= 12u);

    {
        std::array<float, kN> l3{};
        std::array<float, kN> r3{};
        fillSine(l3, r3, 48000.0, 440.0, 0.95f, ph3, -1.0f);
        bank.processTrackChain(1, l3.data(), r3.data());
    }
    bank.publish(feed);
    CHECK(feed.telemetrySeq == seqAfterSlot0);
    CHECK(feed.inPeakStereo[0] == Catch::Approx(0.5f).margin(0.02f));

    for (int b = 0; b < 80; ++b)
    {
        std::array<float, kN> l0{};
        std::array<float, kN> r0{};
        fillSine(l0, r0, 48000.0, 440.0, 0.5f, ph0, -1.0f);
        bank.processTrackChain(0, l0.data(), r0.data());
    }
    bank.publish(feed);
    CHECK(std::isfinite(feed.correlation));
    CHECK(feed.correlation < -0.99f);

    bank.setMeteredSlot(slot3);
    bank.publish(feed);
    CHECK(feed.inPeakStereo[0] == Catch::Approx(0.0f));
    CHECK(feed.inPeakStereo[1] == Catch::Approx(0.0f));
    CHECK(feed.outPeakStereo[0] == Catch::Approx(0.0f));
    CHECK(feed.outPeakStereo[1] == Catch::Approx(0.0f));
    CHECK(feed.correlation == Catch::Approx(1.0f));
    CHECK(feed.telemetrySeq == 0u);

    for (int b = 0; b < 6; ++b)
    {
        std::array<float, kN> zL{};
        std::array<float, kN> zR{};
        bank.processTrackChain(1, zL.data(), zR.data());
    }
    bank.publish(feed);
    CHECK(std::isfinite(feed.correlation));
    CHECK(feed.correlation == Catch::Approx(1.0f));

    {
        std::array<float, kN> badL{};
        std::array<float, kN> badR{};
        badL[0] = std::numeric_limits<float>::quiet_NaN();
        badR[0] = std::numeric_limits<float>::infinity();
        badL[1] = 0.25f;
        badR[1] = 0.25f;
        bank.processTrackChain(1, badL.data(), badR.data());
    }
    bank.publish(feed);
    CHECK(std::isfinite(feed.inPeakStereo[0]));
    CHECK(std::isfinite(feed.inPeakStereo[1]));
    CHECK(std::isfinite(feed.outPeakStereo[0]));
    CHECK(std::isfinite(feed.outPeakStereo[1]));
    CHECK(std::isfinite(feed.correlation));

    bank.setMeteredSlot(send0);
    int phS = 0;
    for (int b = 0; b < 24; ++b)
    {
        std::array<float, kN> sL{};
        std::array<float, kN> sR{};
        fillSine(sL, sR, 48000.0, 500.0, 0.5f, phS);
        (void)bank.processSendChain(0, sL.data(), sR.data());
    }
    bank.publish(feed);
    CHECK(feed.telemetrySeq >= 24u);
    CHECK(feed.inPeakStereo[0] == Catch::Approx(0.5f).margin(0.02f));
    CHECK(feed.delayTapLevels[0] > 0.05f);
    CHECK(feed.delayTapLevels[1] > 0.05f);

    bank.setMeteredSlot(-1);
    bank.publish(feed);
    CHECK(feed.inPeakStereo[0] == Catch::Approx(0.0f));
    CHECK(feed.inPeakStereo[1] == Catch::Approx(0.0f));
    CHECK(feed.outPeakStereo[0] == Catch::Approx(0.0f));
    CHECK(feed.outPeakStereo[1] == Catch::Approx(0.0f));
    CHECK(feed.grDb == Catch::Approx(0.0f));
    CHECK(feed.scDb == Catch::Approx(-96.0f));
    CHECK(feed.lfoPhase01 == Catch::Approx(0.0f));
    CHECK(feed.envFollow01 == Catch::Approx(0.0f));
    CHECK(feed.correlation == Catch::Approx(1.0f));
    CHECK(feed.telemetrySeq == 0u);
    for (float lv : feed.delayTapLevels)
        CHECK(lv == Catch::Approx(0.0f));
}
