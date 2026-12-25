// Wave 2B Audit v1 Regression Suite (FX):
//   - P1-04: Compressor in RMS mode (detect_ == 1) with NaN / +Inf / -Inf samples injected in external
//     ctx.sidechainL / ctx.sidechainR (and self-keyed fallback) scrubs non-finite inputs, keeps outputs
//     and telemetry finite, and recovers cleanly to compress subsequent valid audio (never stuck at kLevelFloor).
#include "unit/fx/FxTestUtil.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/kernels/compressor_kernels.h"
#include "fx/effects/Compressor.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <limits>

using fx::effects::Compressor;

namespace
{
constexpr int kFrames = base::kBlockFrames;
constexpr std::size_t kN = static_cast<std::size_t>(base::kBlockFrames);

float thrFraction(int db) noexcept
{
    return static_cast<float>(db + 52) / 52.0f;
}

float ratioFraction(double r) noexcept
{
    return static_cast<float>((std::lround(r * 10.0) - 10) / 290.0);
}

void configureRmsCompressing(Compressor& c) noexcept
{
    c.setOption(Compressor::kOptDetect, 1); // RMS detector (detect_ == 1)
    c.setParam(0, thrFraction(-30));        // -30 dB threshold
    c.setParam(1, ratioFraction(10.0));     // 10:1 ratio
    c.setParam(2, 0.0f);                    // fastest attack (0.05 ms)
    c.setParam(3, 0.05f);                   // fast release
    c.setParam(4, 0.0f);                    // 0 dB makeup
    c.setParam(5, 1.0f);                    // 100% wet
    c.reset();
}

void fillConstant(std::array<float, kN>& buf, float v) noexcept
{
    buf.fill(v);
}

bool allFinite(const std::array<float, kN>& buf) noexcept
{
    for (const float x : buf)
    {
        if (! std::isfinite(x))
            return false;
    }
    return true;
}
} // namespace

TEST_CASE("audit_v1.p1_04: Compressor RMS mode recovers cleanly after NaN and Inf in external sidechain",
          "[audit-v1][fx][compressor][nan]")
{
    [[maybe_unused]] const std::size_t rtViolationsBefore = base::rt::violationCount();

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    SECTION("NaN and +Inf/-Inf in both sidechainL and sidechainR recover and resume compression")
    {
        Compressor comp;
        comp.prepare(44100.0, kFrames);
        configureRmsCompressing(comp);

        alignas(16) std::array<float, kN> audioL{};
        alignas(16) std::array<float, kN> audioR{};
        alignas(16) std::array<float, kN> scL{};
        alignas(16) std::array<float, kN> scR{};

        fx::ProcessContext ctx = fxtest::context(44100.0, 120.0);
        ctx.sidechainL = scL.data();
        ctx.sidechainR = scR.data();

        // Phase 1: warm up with valid loud sidechain to establish active RMS compression.
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 12; ++b)
            {
                fillConstant(audioL, 0.8f);
                fillConstant(audioR, 0.8f);
                fillConstant(scL, 0.8f);
                fillConstant(scR, 0.8f);
                comp.process(audioL.data(), audioR.data(), ctx);
            }
        }
        const float baselineGain = comp.gain();
        const float baselineLevelDb = comp.levelDb();
        REQUIRE(std::isfinite(baselineGain));
        REQUIRE(std::isfinite(baselineLevelDb));
        REQUIRE(baselineGain < 0.5f);
        REQUIRE(baselineLevelDb > -10.0f);

        // Phase 2: inject NaN, -NaN, +Inf, -Inf into external sidechain buffers across 2 blocks.
        bool poisonOutputsFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 2; ++b)
            {
                fillConstant(audioL, 0.8f);
                fillConstant(audioR, 0.8f);
                fillConstant(scL, 0.5f);
                fillConstant(scR, 0.5f);
                scL[0] = qnan;
                scL[17] = pinf;
                scL[63] = ninf;
                scR[3] = -qnan;
                scR[31] = pinf;
                scR[48] = qnan;
                comp.process(audioL.data(), audioR.data(), ctx);
                if (! allFinite(audioL) || ! allFinite(audioR))
                    poisonOutputsFinite = false;
            }
        }
        CHECK(poisonOutputsFinite);
        CHECK(std::isfinite(comp.gain()));
        CHECK(std::isfinite(comp.levelDb()));
        CHECK(std::isfinite(comp.telemetry(Compressor::kTelGainReduction)));
        CHECK(std::isfinite(comp.telemetry(Compressor::kTelMinGain)));
        fx::EffectTelemetry tel{};
        comp.fillTelemetry(tel);
        CHECK(std::isfinite(tel.grDb));
        CHECK(std::isfinite(tel.scDb));

        // Phase 3: feed valid loud sidechain past multiple RMS window wraps (win_ = 132 samples -> > 3 blocks).
        bool recoveryOutputsFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 16; ++b)
            {
                fillConstant(audioL, 0.8f);
                fillConstant(audioR, 0.8f);
                fillConstant(scL, 0.8f);
                fillConstant(scR, 0.8f);
                comp.process(audioL.data(), audioR.data(), ctx);
                if (! allFinite(audioL) || ! allFinite(audioR))
                    recoveryOutputsFinite = false;
            }
        }
        CHECK(recoveryOutputsFinite);
        CHECK(std::isfinite(comp.gain()));
        CHECK(std::isfinite(comp.levelDb()));
        // Must NOT be permanently stuck at kLevelFloor (-160 dB) or unity gain (1.0f).
        const float floorDb = static_cast<float>(20.0 * std::log10(static_cast<double>(dsp::compressor::kLevelFloor)));
        CHECK(comp.levelDb() > floorDb + 100.0f);
        CHECK(comp.levelDb() == Catch::Approx(baselineLevelDb).margin(1.0f));
        CHECK(comp.gain() < 0.5f);
        CHECK(comp.gain() == Catch::Approx(baselineGain).margin(0.05f));
        CHECK(comp.telemetry(Compressor::kTelGainReduction) > 0.1f);
        // Output audio must actually be compressed below the 0.8f input amplitude.
        CHECK(audioL[kN - 1] < 0.45f);
        CHECK(audioR[kN - 1] < 0.45f);
    }

    SECTION("NaN / +Inf injected on a single sidechain channel (sidechainR only) does not poison RMS sum")
    {
        Compressor comp;
        comp.prepare(44100.0, kFrames);
        configureRmsCompressing(comp);

        alignas(16) std::array<float, kN> audioL{};
        alignas(16) std::array<float, kN> audioR{};
        alignas(16) std::array<float, kN> scL{};
        alignas(16) std::array<float, kN> scR{};

        fx::ProcessContext ctx = fxtest::context(44100.0, 120.0);
        ctx.sidechainL = scL.data();
        ctx.sidechainR = scR.data();

        // Poison only sidechainR while sidechainL stays valid.
        fillConstant(audioL, 0.75f);
        fillConstant(audioR, 0.75f);
        fillConstant(scL, 0.75f);
        fillConstant(scR, 0.0f);
        scR[9] = qnan;
        scR[42] = pinf;
        {
            base::rt::ScopedRealtimeThread rt;
            comp.process(audioL.data(), audioR.data(), ctx);
        }
        CHECK(allFinite(audioL));
        CHECK(allFinite(audioR));
        CHECK(std::isfinite(comp.gain()));
        CHECK(std::isfinite(comp.levelDb()));

        // Subsequent clean sidechain blocks compress cleanly.
        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 12; ++b)
            {
                fillConstant(audioL, 0.75f);
                fillConstant(audioR, 0.75f);
                fillConstant(scL, 0.75f);
                fillConstant(scR, 0.75f);
                comp.process(audioL.data(), audioR.data(), ctx);
            }
        }
        CHECK(allFinite(audioL));
        CHECK(allFinite(audioR));
        CHECK(comp.levelDb() > -10.0f);
        CHECK(comp.gain() < 0.5f);
    }

    SECTION("Self-keyed RMS mode (null sidechain) also scrubs NaN and +Inf in audio input and recovers")
    {
        Compressor comp;
        comp.prepare(44100.0, kFrames);
        configureRmsCompressing(comp);

        alignas(16) std::array<float, kN> audioL{};
        alignas(16) std::array<float, kN> audioR{};
        const fx::ProcessContext ctx = fxtest::context(44100.0, 120.0);

        fillConstant(audioL, 0.8f);
        fillConstant(audioR, 0.8f);
        audioL[11] = qnan;
        audioR[29] = pinf;
        {
            base::rt::ScopedRealtimeThread rt;
            comp.process(audioL.data(), audioR.data(), ctx);
        }
        CHECK(std::isfinite(comp.gain()));
        CHECK(std::isfinite(comp.levelDb()));

        {
            base::rt::ScopedRealtimeThread rt;
            for (int b = 0; b < 14; ++b)
            {
                fillConstant(audioL, 0.8f);
                fillConstant(audioR, 0.8f);
                comp.process(audioL.data(), audioR.data(), ctx);
            }
        }
        CHECK(allFinite(audioL));
        CHECK(allFinite(audioR));
        CHECK(comp.levelDb() > -10.0f);
        CHECK(comp.gain() < 0.5f);
        CHECK(audioL[kN - 1] < 0.45f);
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == rtViolationsBefore);
#endif
}
