// PR-COV-2 Pass 2: Forensic regression and branch-coverage tests for
// src/dsp/kernels/xy_limiter_kernels.h, src/engine/fx/XyOwn.{h,cpp}, and src/engine/fx/XyFx.{h,cpp}.
//
// Strictly exercises compiled public APIs with zero private-access hacks, zero sleeps, and zero
// static source-text matching.
#include "base/Limits.h"
#include "base/XyTracks.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/BlockOps.h"
#include "dsp/kernels/xy_limiter_kernels.h"
#include "engine/Block.h"
#include "engine/BlockContext.h"
#include "engine/fx/XyFx.h"
#include "engine/fx/XyOwn.h"
#include "engine/mix/OutputRouter.h"
#include "fx/EffectRegistry.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr double kPi = 3.14159265358979323846;
constexpr float kCeil = dsp::xy_limiter::kCeiling;

float peakOf(const float* x, int n) noexcept
{
    float m = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float a = std::fabs(x[i]);
        if (a > m)
        {
            m = a;
        }
    }
    return m;
}

bool allFinite(const float* x, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        if (! std::isfinite(x[i]))
        {
            return false;
        }
    }
    return true;
}

bool isAllZero(const float* x, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        if (x[i] != 0.0f)
        {
            return false;
        }
    }
    return true;
}

void fillSine(float* l, float* r, int n, int bin, float amp) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        const float v = amp * static_cast<float>(std::sin(2.0 * kPi * static_cast<double>(bin * i) / n));
        l[i] = v;
        r[i] = v;
    }
}

void fillDc(float* l, float* r, int n, float v) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        l[i] = v;
        r[i] = v;
    }
}

double beatsForFrames(int frames, double bpm, double sampleRate) noexcept
{
    return static_cast<double>(frames) * bpm / (60.0 * sampleRate);
}

engine::fxbank::XyEchoTank makeTank(std::size_t frames)
{
    engine::fxbank::XyEchoTank tank;
    tank.delayL.assign(frames, 0.0f);
    tank.delayR.assign(frames, 0.0f);
    return tank;
}

struct XyRig
{
    std::unique_ptr<engine::fxbank::XyFx> xy = std::make_unique<engine::fxbank::XyFx>();
    fx::ProcessContext ctx{};
    engine::BlockContext blk{};
    double sampleRate = 44100.0;

    XyRig()
    {
        ctx.sampleRate = sampleRate;
        ctx.bpm = 120.0;
        ctx.transportRunning = true;
        ctx.triggerMask = 0u;
        ctx.triggerOffset.fill(-1);
        ctx.midiTrackMask = 0u;
        ctx.sidechainL = nullptr;
        ctx.sidechainR = nullptr;
        blk.sampleRate = sampleRate;
        blk.frames = kN;
        blk.bpm = 120.0;
        blk.playing = true;
        blk.ppqStart = 0.0;
        blk.ppqEnd = beatsForFrames(kN, blk.bpm, sampleRate);
        blk.blockIndex = 0;
    }

    void buildPrepare(double sr = 44100.0, ::fx::Instances instances = ::fx::Instances::AllTypes)
    {
        sampleRate = sr;
        ctx.sampleRate = sr > 0.0 ? sr : base::kEngineRate;
        blk.sampleRate = ctx.sampleRate;
        blk.ppqStart = 0.0;
        blk.ppqEnd = beatsForFrames(kN, blk.bpm, blk.sampleRate);
        blk.blockIndex = 0;
        xy->build(::fx::EffectRegistry::builtin(), instances);
        REQUIRE(xy->prepare(sr, kN));
        xy->setContext(&ctx);
        xy->setBlock(&blk);
    }

    void field(engine::fxbank::XyField f, float value, int b = 0)
    {
        base::rt::ScopedRealtimeThread rt;
        xy->onField(f, value, b);
    }

    void select(const char* label)
    {
        const int idx = engine::fxbank::xyIndexOf(label);
        REQUIRE(idx >= 0);
        field(engine::fxbank::XyField::Effect, static_cast<float>(idx), 0);
    }

    void touch(bool on) { field(engine::fxbank::XyField::Touch, on ? 1.0f : 0.0f, 0); }

    void installNewRing()
    {
        auto ring = xy->makeHistoryRing();
        REQUIRE(ring != nullptr);
        engine::fxbank::XyHistoryRing* raw = ring.release();
        base::rt::ScopedRealtimeThread rt;
        xy->installHistoryRing(raw, blk.blockIndex);
    }

    void installNewTank()
    {
        auto tank = xy->makeEchoTank();
        REQUIRE(tank != nullptr);
        engine::fxbank::XyEchoTank* raw = tank.release();
        base::rt::ScopedRealtimeThread rt;
        xy->installEchoTank(raw, blk.blockIndex);
    }

    void advanceBlockMeta()
    {
        blk.blockIndex++;
        blk.ppqStart = blk.ppqEnd;
        blk.ppqEnd = blk.ppqStart + beatsForFrames(kN, blk.bpm, blk.sampleRate);
    }

    void process(float* l, float* r)
    {
        advanceBlockMeta();
        base::rt::ScopedRealtimeThread rt;
        xy->process(l, r);
    }

    void processSilent()
    {
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        process(l, r);
    }

    void processDc(float v)
    {
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, v);
        process(l, r);
    }
};
} // namespace

// ============================================================================
// 1. P0/P1 Regressions on XyFx + xy_limiter_kernels.h
// ============================================================================

TEST_CASE("cov2.xyfx.p0_02.option.negative.and.oob.ignored", "[cov2][xyfx][p0]")
{
    XyRig rig;
    rig.buildPrepare();
    const int filterIdx = engine::fxbank::xyIndexOf("FILTER");
    const int pairIdx = engine::fxbank::xyIndexOf("FILTER / REVERB");
    const int noiseIdx = engine::fxbank::xyIndexOf("NOISE SWEEP");
    REQUIRE(filterIdx >= 0);
    REQUIRE(pairIdx >= 0);
    REQUIRE(noiseIdx >= 0);

    std::array<std::array<int, engine::fxbank::XyFx::kOptions>, engine::fxbank::kXyFxCount> baseline{};
    for (int e = 0; e < engine::fxbank::kXyFxCount; ++e)
    {
        for (int w = 0; w < engine::fxbank::XyFx::kOptions; ++w)
        {
            baseline[static_cast<std::size_t>(e)][static_cast<std::size_t>(w)] = rig.xy->option(e, w);
        }
    }

    const int kBadB[] = {
        -1,
        -15,
        -16,
        INT_MIN,
        engine::fxbank::kXyFxCount * engine::fxbank::XyFx::kOptions,
        engine::fxbank::kXyFxCount * engine::fxbank::XyFx::kOptions + 1,
        INT_MAX,
    };

    rig.select("FILTER");
    for (int bad : kBadB)
    {
        rig.field(engine::fxbank::XyField::Option, 77.0f, bad);
    }

    for (int e = 0; e < engine::fxbank::kXyFxCount; ++e)
    {
        for (int w = 0; w < engine::fxbank::XyFx::kOptions; ++w)
        {
            CHECK(rig.xy->option(e, w) == baseline[static_cast<std::size_t>(e)][static_cast<std::size_t>(w)]);
        }
    }

    // Valid low half on single processor, non-selected effect, high half on pair, and processorless effect.
    rig.field(engine::fxbank::XyField::Option, 1.0f, filterIdx * engine::fxbank::XyFx::kOptions + 0);
    CHECK(rig.xy->option(filterIdx, 0) == 1);
    CHECK(rig.xy->optionCount(filterIdx) >= 1);

    rig.field(engine::fxbank::XyField::Option, 1.0f, noiseIdx * engine::fxbank::XyFx::kOptions + 1);
    CHECK(rig.xy->option(noiseIdx, 1) == 1);

    rig.select("FILTER / REVERB");
    rig.field(engine::fxbank::XyField::Option, 2.0f, pairIdx * engine::fxbank::XyFx::kOptions + 0);
    rig.field(engine::fxbank::XyField::Option, 1.0f, pairIdx * engine::fxbank::XyFx::kOptions + 8);
    CHECK(rig.xy->option(pairIdx, 0) == 2);
    CHECK(rig.xy->option(pairIdx, 8) == 1);
    CHECK(rig.xy->optionCount(pairIdx) >= 9);

    rig.select("NOISE SWEEP");
    rig.field(engine::fxbank::XyField::Option, 1.0f, noiseIdx * engine::fxbank::XyFx::kOptions + 0);
    CHECK(rig.xy->option(noiseIdx, 0) == 1);

    CHECK(rig.xy->optionCount(-5) == rig.xy->optionCount(0));
    CHECK(rig.xy->optionCount(engine::fxbank::kXyFxCount + 10) == rig.xy->optionCount(engine::fxbank::kXyFxCount - 1));
}

TEST_CASE("cov2.xyfx.p0_03.null.context.safe.bailout", "[cov2][xyfx][p0]")
{
    // Case A: running_ == true and ctx_ == nullptr on processor-based effect (FILTER).
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("FILTER");
        rig.touch(true);
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillSine(l, r, kN, 3, 0.4f);
        rig.process(l, r);
        REQUIRE(rig.xy->running());
        REQUIRE(rig.xy->wetGain() > 0.0f);

        rig.xy->setContext(nullptr);
        alignas(16) float inL[kN]{};
        alignas(16) float inR[kN]{};
        fillSine(inL, inR, kN, 5, 0.35f);
        alignas(16) float outL[kN]{};
        alignas(16) float outR[kN]{};
        std::memcpy(outL, inL, sizeof outL);
        std::memcpy(outR, inR, sizeof outR);
        const std::int64_t f0 = rig.xy->frame();
        rig.process(outL, outR);

        CHECK_FALSE(rig.xy->running());
        CHECK(rig.xy->wetGain() == 0.0f);
        CHECK(rig.xy->outPeak() == Catch::Approx(rig.xy->inPeak()).margin(1e-6f));
        CHECK(rig.xy->frame() == f0 + kN);
        CHECK(std::memcmp(outL, inL, sizeof outL) == 0);
        CHECK(std::memcmp(outR, inR, sizeof outR) == 0);
    }

    // Case B: !running_ && gain_ > 0 && ctx_ == nullptr (after select() switches processor -> own).
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("FILTER");
        rig.touch(true);
        for (int i = 0; i < 4; ++i)
        {
            rig.processDc(0.3f);
        }
        REQUIRE(rig.xy->running());
        REQUIRE(rig.xy->wetGain() > 0.3f);

        rig.select("GATE");
        REQUIRE_FALSE(rig.xy->running());
        REQUIRE(rig.xy->wetGain() > 0.3f);

        rig.xy->setContext(nullptr);
        alignas(16) float inL[kN]{};
        alignas(16) float inR[kN]{};
        fillSine(inL, inR, kN, 2, 0.25f);
        alignas(16) float outL[kN]{};
        alignas(16) float outR[kN]{};
        std::memcpy(outL, inL, sizeof outL);
        std::memcpy(outR, inR, sizeof outR);
        rig.process(outL, outR);

        CHECK_FALSE(rig.xy->running());
        CHECK(rig.xy->wetGain() == 0.0f);
        CHECK(std::memcmp(outL, inL, sizeof outL) == 0);
        CHECK(std::memcmp(outR, inR, sizeof outR) == 0);
    }

    // Case C: !running_ && gain_ > 0 && ctx_ != nullptr && target == 0 drains bridge tail to zero.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("FILTER");
        rig.touch(true);
        for (int i = 0; i < 4; ++i)
        {
            rig.processDc(0.3f);
        }
        rig.select("GATE");
        rig.touch(false);
        REQUIRE_FALSE(rig.xy->running());
        REQUIRE(rig.xy->wetGain() > 0.0f);
        for (int i = 0; i < 16; ++i)
        {
            rig.processDc(0.1f);
        }
        CHECK(rig.xy->wetGain() == 0.0f);
    }

    // Case D: running_ == true && ctx_ == nullptr on processorless effect (GATE) continues safely.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("GATE");
        rig.touch(true);
        rig.processDc(0.4f);
        REQUIRE(rig.xy->running());
        rig.xy->setContext(nullptr);
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, 0.4f);
        rig.process(l, r);
        CHECK(rig.xy->running());
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
    }
}

TEST_CASE("cov2.xyfx.p0_04.looper.and.repeat.first.pass.and.wrap", "[cov2][xyfx][p0]")
{
    constexpr float kHistVal = 0.55f;
    // 44100 Hz @ 120 BPM => 22050 frames/beat, 4 beats == 88200 == ring->frames exactly.
    constexpr double kFramesPerBeat = 22050.0;

    auto primeHistory = [](XyRig& rig, int blocks)
    {
        rig.touch(false);
        for (int i = 0; i < blocks; ++i)
        {
            rig.processDc(kHistVal);
        }
    };

    // Subcase 1: BEAT REPEAT (speed == 1.0f) with backward beat snap emits history from pass 1.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("BEAT REPEAT");
        rig.installNewRing();
        primeHistory(rig, 100); // 6400 frames of kHistVal

        rig.blk.playing = true;
        rig.blk.ppqStart = 1.20;
        rig.blk.ppqEnd = rig.blk.ppqStart + beatsForFrames(kN, rig.blk.bpm, rig.sampleRate);
        rig.field(engine::fxbank::XyField::X, 0.0f); // 1/4 beat (11025 frames)
        rig.field(engine::fxbank::XyField::Y, 1.0f); // decay = 1.0
        rig.touch(true);

        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->process(l, r);
        }
        CHECK(rig.xy->loopAnchor() < rig.xy->frame() - kN);
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
        CHECK(l[kN - 1] > 0.05f);
        CHECK(r[kN - 1] > 0.05f);

        // Run past loop wrap to exercise cubic fast path and repeat decay.
        for (int i = 0; i < 200; ++i)
        {
            alignas(16) float bl[kN]{};
            alignas(16) float br[kN]{};
            rig.process(bl, br);
            REQUIRE(allFinite(bl, kN));
            REQUIRE(allFinite(br, kN));
        }
        CHECK(peakOf(l, kN) > 0.05f);
    }

    // Subcase 2: LOOPER speed == 2.0f with backward beat snap emits history on pass 1.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("LOOPER");
        rig.installNewRing();
        primeHistory(rig, 100);

        rig.field(engine::fxbank::XyField::XParam, static_cast<float>(engine::fxbank::kLooperLength));
        rig.field(engine::fxbank::XyField::YParam, static_cast<float>(engine::fxbank::kLooperSpeed));
        rig.field(engine::fxbank::XyField::X, 0.0f); // 1/32 beat (~2756 frames)
        rig.field(engine::fxbank::XyField::Y, 1.0f); // speed = 2.0f
        REQUIRE(rig.xy->looperRate() == Catch::Approx(2.0f).margin(1e-5f));

        rig.blk.playing = true;
        rig.blk.ppqStart = 1.20;
        rig.blk.ppqEnd = rig.blk.ppqStart + beatsForFrames(kN, rig.blk.bpm, rig.sampleRate);
        rig.touch(true);

        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->process(l, r);
        }
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
        CHECK(l[kN - 1] > 0.05f);
        CHECK(r[kN - 1] > 0.05f);

        for (int i = 0; i < 60; ++i)
        {
            alignas(16) float bl[kN]{};
            alignas(16) float br[kN]{};
            rig.process(bl, br);
            REQUIRE(allFinite(bl, kN));
            REQUIRE(allFinite(br, kN));
        }
    }

    // Subcase 3: LOOPER speed < 0.0f (reverse -2.0f / -1.0f) across ring wrap (88200 frames).
    // 1448 blocks = 92672 frames; split memcpy wrap hits at block 1378 (88192 mod 88200).
    // ppqStart = 92672 / 22050 = 4.20281 snaps anchor_ to 4.00 beats == 88200 == ring.start 0.0,
    // elapsed = 4472 > 2756 (1/32 beat), so reverse emits history on pass 1 and wraps pos < 0.0.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("LOOPER");
        rig.installNewRing();
        primeHistory(rig, 1448);
        REQUIRE(rig.xy->frame() == 1448LL * kN);

        rig.field(engine::fxbank::XyField::XParam, static_cast<float>(engine::fxbank::kLooperLength));
        rig.field(engine::fxbank::XyField::YParam, static_cast<float>(engine::fxbank::kLooperSpeed));
        rig.field(engine::fxbank::XyField::X, 0.0f); // 1/32 beat = 2756 frames
        rig.field(engine::fxbank::XyField::Y, 0.0f); // speed = -2.0f
        REQUIRE(rig.xy->looperRate() == Catch::Approx(-2.0f).margin(1e-5f));

        const double ppqAtFrame = static_cast<double>(rig.xy->frame()) / kFramesPerBeat;
        rig.blk.playing = true;
        rig.blk.ppqStart = ppqAtFrame;
        rig.blk.ppqEnd = ppqAtFrame + beatsForFrames(kN, rig.blk.bpm, rig.sampleRate);
        rig.touch(true);

        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->process(l, r);
        }
        CHECK(rig.xy->loopAnchor() == 88200LL);
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
        CHECK(l[kN - 1] > 0.05f);
        CHECK(r[kN - 1] > 0.05f);

        // Switch to reverse flag + neutral speed (rate = -1.0f) and run across wraps.
        rig.field(engine::fxbank::XyField::Y, 0.5f);
        rig.field(engine::fxbank::XyField::Reverse, 1.0f);
        CHECK(rig.xy->reversed());
        for (int i = 0; i < 60; ++i)
        {
            alignas(16) float bl[kN]{};
            alignas(16) float br[kN]{};
            rig.process(bl, br);
            REQUIRE(allFinite(bl, kN));
            REQUIRE(allFinite(br, kN));
        }

        // Fractional speed (~1.5f) exercises cubic interpolation path cleanly.
        rig.field(engine::fxbank::XyField::Reverse, 0.0f);
        rig.field(engine::fxbank::XyField::Y, 0.765f);
        for (int i = 0; i < 60; ++i)
        {
            alignas(16) float bl[kN]{};
            alignas(16) float br[kN]{};
            rig.process(bl, br);
            REQUIRE(allFinite(bl, kN));
            REQUIRE(allFinite(br, kN));
        }
    }

    // Subcase 4: Pre-roll offset > 0 (nearest beat +128 frames ahead of ppqStart).
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("LOOPER");
        rig.installNewRing();
        primeHistory(rig, 20);

        const double ppq = 1.0 - (128.0 / kFramesPerBeat);
        rig.blk.playing = true;
        rig.blk.ppqStart = ppq;
        rig.blk.ppqEnd = ppq + beatsForFrames(kN, rig.blk.bpm, rig.sampleRate);
        rig.field(engine::fxbank::XyField::X, 0.0f);
        rig.touch(true);

        const std::int64_t frameBefore = rig.xy->frame();
        alignas(16) float l0[kN]{};
        alignas(16) float r0[kN]{};
        fillDc(l0, r0, kN, 0.2f);
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->process(l0, r0);
        }
        CHECK(rig.xy->loopAnchor() > frameBefore);
        CHECK(allFinite(l0, kN));
        CHECK(allFinite(r0, kN));
        CHECK(l0[0] == Catch::Approx(0.2f).margin(1e-6f));

        // Record 0.25f over anchor_ (+128 frames), then feed silence and verify wrap emits recorded audio.
        bool emittedAudio = false;
        for (int i = 0; i < 60; ++i)
        {
            alignas(16) float bl[kN]{};
            alignas(16) float br[kN]{};
            fillDc(bl, br, kN, (i < 6) ? 0.25f : 0.0f);
            rig.process(bl, br);
            REQUIRE(allFinite(bl, kN));
            REQUIRE(allFinite(br, kN));
            if (i >= 44 && peakOf(bl, kN) > 0.05f)
            {
                emittedAudio = true;
            }
        }
        CHECK(emittedAudio);
    }

    // Subcase 5: playing == false (elapsed == 0) with speed == 2.0f and -2.0f stays finite without OOB.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("LOOPER");
        rig.installNewRing();
        primeHistory(rig, 20);

        rig.blk.playing = false;
        rig.field(engine::fxbank::XyField::XParam, static_cast<float>(engine::fxbank::kLooperLength));
        rig.field(engine::fxbank::XyField::YParam, static_cast<float>(engine::fxbank::kLooperSpeed));
        rig.field(engine::fxbank::XyField::X, 0.0f);
        rig.field(engine::fxbank::XyField::Y, 1.0f); // speed = 2.0f
        rig.touch(true);
        for (int i = 0; i < 8; ++i)
        {
            alignas(16) float bl[kN]{};
            alignas(16) float br[kN]{};
            fillDc(bl, br, kN, 0.3f);
            rig.process(bl, br);
            REQUIRE(allFinite(bl, kN));
            REQUIRE(allFinite(br, kN));
        }

        rig.touch(false);
        for (int i = 0; i < 20; ++i)
        {
            rig.processSilent();
        }
        rig.field(engine::fxbank::XyField::Y, 0.0f); // speed = -2.0f
        rig.touch(true);
        for (int i = 0; i < 8; ++i)
        {
            alignas(16) float bl[kN]{};
            alignas(16) float br[kN]{};
            fillDc(bl, br, kN, 0.3f);
            rig.process(bl, br);
            REQUIRE(allFinite(bl, kN));
            REQUIRE(allFinite(br, kN));
        }
    }
}

TEST_CASE("cov2.xy.p1.limiter.and.step.and.striptouch.nonfinite", "[cov2][xy][p1]")
{
    namespace xl = dsp::xy_limiter;
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float posInf = std::numeric_limits<float>::infinity();
    const float negInf = -std::numeric_limits<float>::infinity();
    const float fltMax = std::numeric_limits<float>::max();

    CHECK(xl::targetFor(posInf) == 0.0f);
    CHECK(xl::targetFor(negInf) == 0.0f);
    CHECK(xl::targetFor(qnan) == 0.0f);
    CHECK(xl::targetFor(-qnan) == 0.0f);
    CHECK(xl::targetFor(-1.0f) == 1.0f);
    CHECK(xl::targetFor(0.0f) == 1.0f);
    CHECK(xl::targetFor(kCeil) == 1.0f);
    CHECK(xl::targetFor(2.0f) == Catch::Approx(kCeil / 2.0f).margin(1e-7f));

    CHECK(xl::releaseBlock(0.9999f, 1.0f) == 1.0f);
    CHECK(xl::releaseBlock(0.5f, 0.9f) == Catch::Approx(0.55f).margin(1e-6f));

    CHECK(xl::vec::vectorEnd(-4) == 0);
    CHECK(xl::vec::vectorEnd(0) == 0);
    CHECK(xl::vec::vectorEnd(1) == 0);
    CHECK(xl::vec::vectorEnd(3) == 0);
    CHECK(xl::vec::vectorEnd(4) == 4);
    CHECK(xl::vec::vectorEnd(67) == 64);

    // Scalar vs SIMD bit-exact parity across SIMD body AND scalar tail (n = 67) with Inf/NaN/overflow.
    constexpr int kLen = 67;
    alignas(16) float sl[kLen]{};
    alignas(16) float sr[kLen]{};
    alignas(16) float vl[kLen]{};
    alignas(16) float vr[kLen]{};
    const float pattern[] = {posInf, negInf, qnan, -qnan, 0.5f, -0.5f, 2.0f, -2.0f, fltMax, -fltMax, 0.0f};
    for (int i = 0; i < kLen; ++i)
    {
        sl[i] = pattern[i % 11];
        sr[i] = pattern[(i + 3) % 11];
    }
    std::memcpy(vl, sl, sizeof sl);
    std::memcpy(vr, sr, sizeof sr);

    xl::scalar::applyRamp(sl, sr, kLen, 1.5f, 0.01f);
    xl::vec::applyRamp(vl, vr, kLen, 1.5f, 0.01f);
    CHECK(allFinite(sl, kLen));
    CHECK(allFinite(sr, kLen));
    CHECK(allFinite(vl, kLen));
    CHECK(allFinite(vr, kLen));
    CHECK(std::memcmp(sl, vl, sizeof sl) == 0);
    CHECK(std::memcmp(sr, vr, sizeof sr) == 0);
    CHECK(sl[0] == 0.0f);
    CHECK(sl[1] == 0.0f);
    CHECK(sl[2] == 0.0f);
    CHECK(sl[3] == 0.0f);
    CHECK(sl[8] == 0.0f);
    CHECK(sl[9] == 0.0f);
    CHECK(std::memcmp(sl + 64, vl + 64, sizeof(float) * 3) == 0);

    // Tail-only (n = 3) and zero-length (n = 0) calls.
    {
        alignas(16) float tL[3] = {posInf, 2.0f, qnan};
        alignas(16) float tR[3] = {negInf, -2.0f, 0.2f};
        alignas(16) float tvL[3]{};
        alignas(16) float tvR[3]{};
        std::memcpy(tvL, tL, sizeof tL);
        std::memcpy(tvR, tR, sizeof tR);
        xl::scalar::applyRamp(tL, tR, 3, 1.0f, 0.0f);
        xl::vec::applyRamp(tvL, tvR, 3, 1.0f, 0.0f);
        CHECK(std::memcmp(tL, tvL, sizeof tL) == 0);
        CHECK(std::memcmp(tR, tvR, sizeof tR) == 0);
        xl::vec::applyRamp(tvL, tvR, 0, 1.0f, 0.0f);
    }

    // Non-finite gain ramp parameters produce finite 0.0f identically in scalar and SIMD.
    for (float badGain : {posInf, negInf, qnan})
    {
        alignas(16) float aL[8] = {0.2f, -0.2f, 0.0f, 1.0f, -1.0f, 0.5f, -0.5f, 0.1f};
        alignas(16) float aR[8] = {0.1f, -0.1f, 0.3f, -0.3f, 0.0f, 2.0f, -2.0f, 0.4f};
        alignas(16) float bL[8]{};
        alignas(16) float bR[8]{};
        std::memcpy(bL, aL, sizeof aL);
        std::memcpy(bR, aR, sizeof aR);
        xl::scalar::applyRamp(aL, aR, 8, badGain, 0.0f);
        xl::vec::applyRamp(bL, bR, 8, badGain, 0.0f);
        CHECK(allFinite(aL, 8));
        CHECK(allFinite(aR, 8));
        CHECK(std::memcmp(aL, bL, sizeof aL) == 0);
        CHECK(std::memcmp(aR, bR, sizeof aR) == 0);
        CHECK(isAllZero(aL, 8));
        CHECK(isAllZero(aR, 8));
    }

    CHECK(engine::fxbank::looperStep(qnan) == 0);
    CHECK(engine::fxbank::looperStep(posInf) == engine::fxbank::kLooperSteps - 1);
    CHECK(engine::fxbank::looperStep(negInf) == 0);
    CHECK(engine::fxbank::looperStep(-0.1f) == 0);
    CHECK(engine::fxbank::looperStep(0.0f) == 0);
    CHECK(engine::fxbank::looperStep(0.5f) == 4);
    CHECK(engine::fxbank::looperStep(1.0f) == engine::fxbank::kLooperSteps - 1);
    CHECK(engine::fxbank::looperStep(2.0f) == engine::fxbank::kLooperSteps - 1);
    CHECK(engine::fxbank::looperStep(std::nextafter(1.0f, 0.0f)) == engine::fxbank::kLooperSteps - 1);

    CHECK(engine::fxbank::stepOf<5>(qnan) == 0);
    CHECK(engine::fxbank::stepOf<5>(posInf) == 4);
    CHECK(engine::fxbank::stepOf<5>(negInf) == 0);
    CHECK(engine::fxbank::stepOf<5>(-1.0f) == 0);
    CHECK(engine::fxbank::stepOf<5>(0.0f) == 0);
    CHECK(engine::fxbank::stepOf<5>(0.999999f) == 4);
    CHECK(engine::fxbank::stepOf<5>(1.0f) == 4);
    CHECK(engine::fxbank::stepOf<5>(2.0f) == 4);

    // onField(StripTouch, NaN / +Inf / -Inf) leaves X/Y/Strip untouched.
    XyRig rig;
    rig.buildPrepare();
    rig.field(engine::fxbank::XyField::Strip, 1.0f);
    rig.field(engine::fxbank::XyField::X, 0.3f);
    rig.field(engine::fxbank::XyField::Y, 0.7f);
    for (float bad : {qnan, posInf, negInf})
    {
        rig.field(engine::fxbank::XyField::StripTouch, bad);
        CHECK(rig.xy->x() == Catch::Approx(0.3f).margin(1e-6f));
        CHECK(rig.xy->y() == Catch::Approx(0.7f).margin(1e-6f));
        CHECK(rig.xy->stripEnabled());
    }

    rig.field(engine::fxbank::XyField::X, qnan);
    rig.field(engine::fxbank::XyField::Y, posInf);
    rig.field(engine::fxbank::XyField::Mix, qnan);
    rig.field(engine::fxbank::XyField::Release, qnan);
    CHECK(rig.xy->x() == 0.0f);
    CHECK(rig.xy->y() == 0.0f);
    CHECK(rig.xy->mix() == 0.0f);
    CHECK(rig.xy->releaseMs() == 0.0f);

    // XyFx::limitBlock sanitizes non-finite wet audio via stereoPeak -> targetFor(Inf) == 0.0f.
    rig.field(engine::fxbank::XyField::Mix, 100.0f);
    rig.select("GATE");
    rig.touch(true);
    for (int i = 0; i < 10; ++i)
    {
        rig.processDc(0.2f);
    }
    REQUIRE(rig.xy->wetGain() == Catch::Approx(1.0f).margin(0.02f));
    alignas(16) float l[kN]{};
    alignas(16) float r[kN]{};
    fillDc(l, r, kN, 0.2f);
    l[7] = posInf;
    r[19] = qnan;
    rig.process(l, r);
    CHECK(allFinite(l, kN));
    CHECK(allFinite(r, kN));
    CHECK(isAllZero(l, kN));
    CHECK(isAllZero(r, kN));
    CHECK(rig.xy->limiterGain() == 0.0f);
}

// ============================================================================
// 2. Deep Coverage of XyOwn.cpp
// ============================================================================

TEST_CASE("cov2.xyown.helpers.and.sample.rate.guards", "[cov2][xyown]")
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const double posInf = std::numeric_limits<double>::infinity();

    CHECK(engine::fxbank::tapeStopSeconds(0.0f) == Catch::Approx(engine::fxbank::kTapeMinSeconds).margin(1e-6f));
    CHECK(engine::fxbank::tapeStopSeconds(1.0f) == Catch::Approx(engine::fxbank::kTapeMaxSeconds).margin(1e-5f));
    CHECK(engine::fxbank::tapeStopSeconds(-1.0f) == Catch::Approx(engine::fxbank::kTapeMinSeconds).margin(1e-6f));
    CHECK(engine::fxbank::tapeStopSeconds(2.0f) == Catch::Approx(engine::fxbank::kTapeMaxSeconds).margin(1e-5f));
    CHECK(engine::fxbank::tapeStopSeconds(qnan) == Catch::Approx(engine::fxbank::kTapeMinSeconds).margin(1e-6f));

    CHECK(engine::fxbank::noiseSweepHz(0.0f) == Catch::Approx(100.0f).margin(1e-4f));
    CHECK(engine::fxbank::noiseSweepHz(1.0f) == Catch::Approx(12000.0f).margin(1.0f));
    CHECK(engine::fxbank::noiseSweepHz(qnan) == Catch::Approx(100.0f).margin(1e-4f));

    CHECK(engine::fxbank::synthNote(0.0f) == Catch::Approx(33.0f).margin(1e-5f));
    CHECK(engine::fxbank::synthNote(1.0f) == Catch::Approx(93.0f).margin(1e-5f));
    CHECK(engine::fxbank::synthNote(qnan) == Catch::Approx(33.0f).margin(1e-5f));
    CHECK(engine::fxbank::synthHz(69.0f) == Catch::Approx(440.0f).margin(1e-4f));

    CHECK(engine::fxbank::ownSpec(engine::fxbank::XyOwn::None) == nullptr);
    CHECK(engine::fxbank::ownSpec(engine::fxbank::XyOwn::NoiseSweep) != nullptr);
    CHECK(engine::fxbank::ownSpec(engine::fxbank::XyOwn::PingPong) != nullptr);

    CHECK(engine::fxbank::XyOwnFx::echoTankFrames(44100.0) == 88200u);
    CHECK(engine::fxbank::XyOwnFx::echoTankFrames(0.0) == 88200u);
    CHECK(engine::fxbank::XyOwnFx::echoTankFrames(-100.0) == 88200u);

    engine::fxbank::XyOwnFx own;
    own.prepare(-1.0);
    CHECK(own.echoTank() == nullptr);
    CHECK(own.tankBytes() == 0u);

    for (double badSr : {0.0, 99.9, -48000.0, std::numeric_limits<double>::quiet_NaN(), posInf})
    {
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, 0.25f);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = badSr;
        b.knob[0] = 0.5f;
        b.knob[1] = 0.7f;
        b.knob[2] = 0.5f;
        own.process(engine::fxbank::XyOwn::NoiseSweep, l, r, b);
        CHECK(l[0] == 0.25f);
        CHECK(r[kN - 1] == 0.25f);
    }

    {
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, 0.125f);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 44100.0;
        own.process(engine::fxbank::XyOwn::None, l, r, b);
        own.process(engine::fxbank::XyOwn::Looper, l, r, b);
        own.process(engine::fxbank::XyOwn::Repeat, l, r, b);
        own.process(engine::fxbank::XyOwn::TapeStop, l, r, b);
        CHECK(l[0] == 0.125f);
        CHECK(r[0] == 0.125f);
    }
}

TEST_CASE("cov2.xyown.noise_sweep.modes.sweeps.and.sample_rate", "[cov2][xyown]")
{
    engine::fxbank::XyOwnFx own;
    own.prepare(44100.0);

    for (int type = 0; type <= 1; ++type)
    {
        for (int color = 0; color <= 1; ++color)
        {
            own.start(engine::fxbank::XyOwn::NoiseSweep);
            engine::fxbank::XyOwnBlock b{};
            b.option[0] = type;
            b.option[1] = color;
            b.sampleRate = 44100.0;

            float peakSum = 0.0f;
            for (int blk = 0; blk < 6; ++blk)
            {
                b.knob[0] = static_cast<float>(blk) / 5.0f;
                b.knob[1] = (blk % 2 == 0) ? 0.3f : 0.9f;
                b.knob[2] = (blk < 3) ? 0.0f : 1.0f;
                if (blk == 4)
                {
                    b.sampleRate = 48000.0;
                }
                alignas(16) float l[kN]{};
                alignas(16) float r[kN]{};
                own.process(engine::fxbank::XyOwn::NoiseSweep, l, r, b);
                REQUIRE(allFinite(l, kN));
                REQUIRE(allFinite(r, kN));
                peakSum += peakOf(l, kN) + peakOf(r, kN);
            }
            CHECK(peakSum > 0.1f);
        }
    }

    // Non-finite knob values and extreme finite sampleRate recover cleanly with finite output.
    {
        own.start(engine::fxbank::XyOwn::NoiseSweep);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 1.0e30;
        b.knob[0] = std::numeric_limits<float>::quiet_NaN();
        b.knob[1] = 0.8f;
        b.knob[2] = std::numeric_limits<float>::infinity();
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        own.process(engine::fxbank::XyOwn::NoiseSweep, l, r, b);
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));

        b.sampleRate = 44100.0;
        b.knob[0] = 0.5f;
        b.knob[1] = 0.8f;
        b.knob[2] = 0.4f;
        own.process(engine::fxbank::XyOwn::NoiseSweep, l, r, b);
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
        CHECK(peakOf(l, kN) > 0.01f);
    }
}

TEST_CASE("cov2.xyown.synth.waveforms.quantize.and.glide", "[cov2][xyown]")
{
    engine::fxbank::XyOwnFx own;
    own.prepare(44100.0);

    for (int wave = 0; wave < 3; ++wave)
    {
        own.start(engine::fxbank::XyOwn::Synth);
        CHECK(own.synthHzNow() == 0.0f);

        engine::fxbank::XyOwnBlock b{};
        b.option[0] = wave;
        b.option[1] = 0;
        b.knob[0] = 0.4f;
        b.knob[1] = 0.7f;
        b.knob[2] = 0.8f;
        b.sampleRate = 44100.0;

        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        own.process(engine::fxbank::XyOwn::Synth, l, r, b);
        REQUIRE(allFinite(l, kN));
        REQUIRE(allFinite(r, kN));
        CHECK(peakOf(l, kN) > 0.01f);
        CHECK(peakOf(r, kN) > 0.01f);

        const float hzStart = own.synthHzNow();
        CHECK(hzStart == Catch::Approx(engine::fxbank::synthHz(engine::fxbank::synthNote(0.4f))).margin(1e-2f));

        b.knob[0] = 0.9f;
        b.knob[2] = 0.3f;
        own.process(engine::fxbank::XyOwn::Synth, l, r, b);
        const float hzMid = own.synthHzNow();
        CHECK(hzMid > hzStart);
        CHECK(hzMid < engine::fxbank::synthHz(engine::fxbank::synthNote(0.9f)));

        b.sampleRate = 48000.0;
        b.knob[0] = 1.0f;
        for (int i = 0; i < 6; ++i)
        {
            std::memset(l, 0, sizeof l);
            std::memset(r, 0, sizeof r);
            own.process(engine::fxbank::XyOwn::Synth, l, r, b);
            REQUIRE(allFinite(l, kN));
            REQUIRE(allFinite(r, kN));
        }
    }

    // Semitone quantization (option[1] == 1).
    {
        own.start(engine::fxbank::XyOwn::Synth);
        engine::fxbank::XyOwnBlock b{};
        b.option[0] = 1;
        b.option[1] = 1;
        b.knob[0] = 0.413f;
        b.knob[1] = 0.8f;
        b.knob[2] = 0.7f;
        b.sampleRate = 44100.0;
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        own.process(engine::fxbank::XyOwn::Synth, l, r, b);
        const float rawNote = engine::fxbank::synthNote(0.413f);
        const float expectedHz = engine::fxbank::synthHz(std::round(rawNote));
        CHECK(own.synthHzNow() == Catch::Approx(expectedHz).margin(1e-2f));
    }

    // start(NoiseSweep) vs start(Synth) state resets.
    own.start(engine::fxbank::XyOwn::NoiseSweep);
    {
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 44100.0;
        b.knob[0] = 0.6f;
        b.knob[1] = 0.7f;
        b.knob[2] = 0.5f;
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        own.process(engine::fxbank::XyOwn::NoiseSweep, l, r, b);
        CHECK(peakOf(l, kN) > 0.01f);
    }
    own.start(engine::fxbank::XyOwn::Synth);
    CHECK(own.synthHzNow() == 0.0f);

    // Extreme finite sampleRate stays finite without float-cast overflow.
    {
        engine::fxbank::XyOwnBlock b{};
        b.option[0] = 2;
        b.knob[0] = 0.0f;
        b.knob[1] = 0.5f;
        b.knob[2] = 0.5f;
        b.sampleRate = 1.0e30;
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        own.process(engine::fxbank::XyOwn::Synth, l, r, b);
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
    }
}

TEST_CASE("cov2.xyown.gate.playing.precount.freerun.and.sr_change", "[cov2][xyown]")
{
    engine::fxbank::XyOwnFx own;
    own.prepare(44100.0);
    own.start(engine::fxbank::XyOwn::Gate);

    // Negative pre-count ppqStart wraps into [0, 1).
    {
        engine::fxbank::XyOwnBlock b{};
        b.knob[0] = 0.0f;
        b.knob[1] = 1.0f;
        b.sampleRate = 44100.0;
        b.bpm = 120.0;
        b.playing = true;
        b.ppqStart = -0.1;
        b.ppqEnd = -0.05;
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, 1.0f);
        own.process(engine::fxbank::XyOwn::Gate, l, r, b);
        REQUIRE(allFinite(l, kN));
        CHECK(own.gateGain() < 0.8f);
        CHECK(l[kN - 1] < 0.8f);

        b.ppqStart = 0.1;
        b.ppqEnd = 0.15;
        for (int i = 0; i < 6; ++i)
        {
            fillDc(l, r, kN, 1.0f);
            own.process(engine::fxbank::XyOwn::Gate, l, r, b);
        }
        CHECK(own.gateGain() > 0.9f);
    }

    // Free-run mode wraps gatePhase_ >= 1.0 and handles sampleRate change.
    {
        own.start(engine::fxbank::XyOwn::Gate);
        engine::fxbank::XyOwnBlock b{};
        b.knob[0] = 1.0f;
        b.knob[1] = 1.0f;
        b.sampleRate = 48000.0;
        b.bpm = 120.0;
        b.playing = false;

        bool sawLow = false;
        bool sawHighAfterLow = false;
        for (int blk = 0; blk < 40; ++blk)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            fillDc(l, r, kN, 1.0f);
            own.process(engine::fxbank::XyOwn::Gate, l, r, b);
            REQUIRE(allFinite(l, kN));
            if (own.gateGain() < 0.25f)
            {
                sawLow = true;
            }
            else if (sawLow && own.gateGain() > 0.75f)
            {
                sawHighAfterLow = true;
            }
        }
        CHECK(sawLow);
        CHECK(sawHighAfterLow);
    }

    // Non-finite ppqStart and invalid bpm fall back cleanly via blockBeats().
    {
        engine::fxbank::XyOwnBlock b{};
        b.knob[0] = 0.5f;
        b.knob[1] = 0.8f;
        b.sampleRate = 44100.0;
        b.bpm = -10.0;
        b.playing = true;
        b.ppqStart = std::numeric_limits<double>::quiet_NaN();
        b.ppqEnd = 1.0;
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, 0.5f);
        own.process(engine::fxbank::XyOwn::Gate, l, r, b);
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
    }
}

TEST_CASE("cov2.xyown.echo.guards.tank.swap.modes.and.sanitize", "[cov2][xyown]")
{
    engine::fxbank::XyOwnFx own;
    own.prepare(8000.0);

    for (auto kind : {engine::fxbank::XyOwn::EchoOut, engine::fxbank::XyOwn::Spiral, engine::fxbank::XyOwn::PingPong})
    {
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, 0.4f);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 8000.0;
        own.process(kind, l, r, b);
        CHECK(l[0] == 0.4f);
        CHECK(r[kN - 1] == 0.4f);
    }

    // Undersized (< 66) and mismatched (delayR < delayL) tanks return safely.
    {
        auto tiny = makeTank(65);
        own.setEchoTank(&tiny);
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        fillDc(l, r, kN, 0.3f);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 8000.0;
        own.process(engine::fxbank::XyOwn::EchoOut, l, r, b);
        CHECK(l[0] == 0.3f);

        engine::fxbank::XyEchoTank mismatched;
        mismatched.delayL.assign(100, 0.0f);
        mismatched.delayR.assign(99, 0.0f);
        own.setEchoTank(&mismatched);
        own.process(engine::fxbank::XyOwn::Spiral, l, r, b);
        CHECK(l[0] == 0.3f);
    }

    // Large -> small tank switch resets lenNow_, write_, elapsed_ with zero OOB.
    {
        auto big = makeTank(8192);
        auto small = makeTank(128);
        own.setEchoTank(&big);
        CHECK(own.tankBytes() == big.bytes());
        own.start(engine::fxbank::XyOwn::EchoOut);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 8000.0;
        b.bpm = 120.0;
        b.knob[0] = 0.5f;
        b.knob[1] = 0.6f;
        for (int i = 0; i < 10; ++i)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            fillDc(l, r, kN, 0.3f);
            own.process(engine::fxbank::XyOwn::EchoOut, l, r, b);
            REQUIRE(allFinite(l, kN));
        }

        own.setEchoTank(&small);
        CHECK(own.tankBytes() == small.bytes());
        for (int i = 0; i < 6; ++i)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            fillDc(l, r, kN, i == 0 ? 0.5f : 0.0f);
            own.process(engine::fxbank::XyOwn::EchoOut, l, r, b);
            REQUIRE(allFinite(l, kN));
            REQUIRE(allFinite(r, kN));
        }
    }

    // EchoOut capture window close + delay glide (moving true/false, pos < 0 wrap) + invalid bpm fallback.
    {
        auto tank = makeTank(4096);
        own.setEchoTank(&tank);
        own.start(engine::fxbank::XyOwn::EchoOut);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 8000.0;
        b.bpm = 120.0;    // 0.125 beat = 500 frames
        b.knob[0] = 0.0f; // target = 500
        b.knob[1] = 0.7f;

        for (int blk = 0; blk < 14; ++blk)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            fillDc(l, r, kN, (blk < 10) ? 0.5f : 0.0f);
            own.process(engine::fxbank::XyOwn::EchoOut, l, r, b);
            REQUIRE(allFinite(l, kN));
            REQUIRE(allFinite(r, kN));
            if (blk == 12)
            {
                CHECK(peakOf(l, kN) > 0.05f);
            }
        }

        // Small delta (500 -> 1000): moving == true.
        b.knob[0] = 0.25f;
        for (int i = 0; i < 4; ++i)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            own.process(engine::fxbank::XyOwn::EchoOut, l, r, b);
            REQUIRE(allFinite(l, kN));
        }
        // Large positive delta and large negative delta: moving == false.
        b.knob[0] = 1.0f;
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            own.process(engine::fxbank::XyOwn::EchoOut, l, r, b);
            CHECK(allFinite(l, kN));
        }
        b.knob[0] = 0.0f;
        b.bpm = 0.0;
        for (int i = 0; i < 70; ++i)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            fillDc(l, r, kN, i == 0 ? 0.25f : 0.0f);
            own.process(engine::fxbank::XyOwn::EchoOut, l, r, b);
            REQUIRE(allFinite(l, kN));
        }
    }

    // Spiral: HP filter + Pade (|x| <= 2) + tanh (|x| > 2) + sampleRate != sampleRate_ tone branch.
    {
        auto tank = makeTank(256);
        own.setEchoTank(&tank);
        own.start(engine::fxbank::XyOwn::Spiral);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 8000.0;
        b.bpm = 240.0;
        b.knob[0] = 0.0f;
        b.knob[1] = 1.0f;
        b.knob[2] = 0.4f;

        for (int i = 0; i < 6; ++i)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            fillSine(l, r, kN, 4, (i < 2) ? 0.3f : 0.0f);
            own.process(engine::fxbank::XyOwn::Spiral, l, r, b);
            REQUIRE(allFinite(l, kN));
            REQUIRE(allFinite(r, kN));
        }

        b.sampleRate = 9600.0;
        b.knob[2] = 0.85f;
        for (int i = 0; i < 12; ++i)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            for (int n = 0; n < kN; ++n)
            {
                l[n] = (n % 2 == 0) ? 12.0f : -12.0f;
                r[n] = -l[n];
            }
            own.process(engine::fxbank::XyOwn::Spiral, l, r, b);
            REQUIRE(allFinite(l, kN));
            REQUIRE(allFinite(r, kN));
        }
    }

    // PingPong: LP filter + L/R cross-feedback + non-finite sanitization across all 3 echo modes.
    {
        auto tank = makeTank(256);
        own.setEchoTank(&tank);
        own.start(engine::fxbank::XyOwn::PingPong);
        engine::fxbank::XyOwnBlock b{};
        b.sampleRate = 8000.0;
        b.bpm = 240.0;
        b.knob[0] = 0.0f;
        b.knob[1] = 0.8f;
        b.knob[2] = 0.7f;

        alignas(16) float l0[kN]{};
        alignas(16) float r0[kN]{};
        fillDc(l0, r0, kN, 0.0f);
        for (int n = 0; n < kN; ++n)
        {
            l0[n] = 0.8f;
        }
        own.process(engine::fxbank::XyOwn::PingPong, l0, r0, b);

        bool sawRightEcho = false;
        b.knob[2] = 0.3f;
        for (int i = 0; i < 16; ++i)
        {
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            own.process(engine::fxbank::XyOwn::PingPong, l, r, b);
            REQUIRE(allFinite(l, kN));
            REQUIRE(allFinite(r, kN));
            if (peakOf(r, kN) > 0.01f)
            {
                sawRightEcho = true;
            }
        }
        CHECK(sawRightEcho);

        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float posInf = std::numeric_limits<float>::infinity();
        for (auto kind :
             {engine::fxbank::XyOwn::EchoOut, engine::fxbank::XyOwn::Spiral, engine::fxbank::XyOwn::PingPong})
        {
            own.setEchoTank(&tank);
            own.start(kind);
            alignas(16) float l[kN]{};
            alignas(16) float r[kN]{};
            fillDc(l, r, kN, 0.0f);
            l[0] = qnan;
            l[1] = posInf;
            r[0] = -posInf;
            r[1] = qnan;
            own.process(kind, l, r, b);
            for (int i = 0; i < 10; ++i)
            {
                alignas(16) float cl[kN]{};
                alignas(16) float cr[kN]{};
                own.process(kind, cl, cr, b);
                REQUIRE(allFinite(cl, kN));
                REQUIRE(allFinite(cr, kN));
            }
        }
    }

    own.setEchoTank(nullptr);
    CHECK(own.echoTank() == nullptr);
    CHECK(own.tankBytes() == 0u);
}

// ============================================================================
// 3. Deep Coverage of XyFx.cpp
// ============================================================================

TEST_CASE("cov2.xyfx.build.select.bridge.and.retire.paths", "[cov2][xyfx]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.field(engine::fxbank::XyField::Effect, -5.0f);
    CHECK(rig.xy->effect() == 0);
    rig.field(engine::fxbank::XyField::Effect, 999.0f);
    CHECK(rig.xy->effect() == engine::fxbank::kXyFxCount - 1);
    const int same = rig.xy->effect();
    rig.field(engine::fxbank::XyField::Effect, static_cast<float>(same));
    CHECK(rig.xy->effect() == same);

    // Processor -> Pair -> Pair -> Processor -> EchoOut -> Spiral -> PingPong -> NoiseSweep -> SynthSweep -> Looper.
    rig.select("FILTER");
    rig.touch(true);
    for (int i = 0; i < 4; ++i)
    {
        rig.processDc(0.3f);
    }
    REQUIRE(rig.xy->running());

    // Re-enable FILTER while shell is still stopping (current == pending path in setDisabled).
    rig.field(engine::fxbank::XyField::Output, 2.0f);
    rig.xy->routeOutput(0x0004u, 0u); // drops bit 0 => immediate setDisabled(true) while shell is running
    rig.touch(false);                 // release clears hardStopping_ once stopped
    rig.touch(true);
    rig.processDc(0.3f);
    CHECK(rig.xy->running());

    // Switch FILTER -> REVERB (pending != current) and force immediate disable + re-enable.
    rig.select("REVERB");
    rig.field(engine::fxbank::XyField::Output, 0.0f);
    rig.xy->routeOutput(0x0001u, 0u); // drops bit 2 => immediate setDisabled(true)
    rig.touch(false);
    rig.touch(true);
    rig.processDc(0.3f);
    CHECK(rig.xy->running());

    rig.select("FILTER / REVERB");
    CHECK_FALSE(rig.xy->running());
    rig.processDc(0.3f);
    CHECK(rig.xy->running());
    CHECK(rig.xy->pairActive());
    CHECK(rig.xy->secondRunning());

    rig.select("FILTER / DELAY");
    CHECK(rig.xy->running());
    CHECK(rig.xy->pairActive());
    rig.processDc(0.3f);

    rig.select("FILTER");
    CHECK_FALSE(rig.xy->running());
    rig.processDc(0.3f);
    CHECK(rig.xy->running());

    // Same-pointer install no-op and swap-retire for echo tank.
    rig.select("ECHO OUT");
    {
        auto tank = rig.xy->makeEchoTank();
        REQUIRE(tank != nullptr);
        engine::fxbank::XyEchoTank* rawTank = tank.release();
        base::rt::ScopedRealtimeThread rt;
        rig.xy->installEchoTank(rawTank, rig.blk.blockIndex);
        rig.xy->installEchoTank(rawTank, rig.blk.blockIndex);
    }
    CHECK(rig.xy->echoTankBytes() > 0u);
    {
        auto prev = rig.xy->makeEchoTank();
        REQUIRE(prev != nullptr);
        base::rt::ScopedRealtimeThread rt;
        rig.xy->installEchoTank(prev.release(), rig.blk.blockIndex);
    }
    (void)rig.xy->collectRetired(rig.blk.blockIndex);
    CHECK(rig.xy->retiredPending() >= 1u);
    rig.processDc(0.25f);
    CHECK(rig.xy->running());

    // Same-pointer install no-op for history ring + Spiral -> PingPong auto-detaches ring.
    rig.select("SPIRAL");
    {
        auto ring = rig.xy->makeHistoryRing();
        REQUIRE(ring != nullptr);
        engine::fxbank::XyHistoryRing* rawRing = ring.release();
        base::rt::ScopedRealtimeThread rt;
        rig.xy->installHistoryRing(rawRing, rig.blk.blockIndex);
        rig.xy->installHistoryRing(rawRing, rig.blk.blockIndex);
    }
    rig.processDc(0.25f);
    CHECK(rig.xy->running());
    rig.select("PING-PONG");
    CHECK(rig.xy->historyRingBytes() == 0u);
    rig.processDc(0.25f);
    CHECK(rig.xy->running());

    rig.select("NOISE SWEEP");
    CHECK(rig.xy->echoTankBytes() == 0u);
    rig.processDc(0.1f);
    rig.select("SYNTH SWEEP");
    rig.processDc(0.1f);

    rig.select("LOOPER");
    rig.installNewRing();
    rig.processDc(0.2f);
    CHECK(rig.xy->running());

    // Re-engaging processorless effect while tail is fading triggers startOwn() + bridge crossfade.
    rig.field(engine::fxbank::XyField::Release, 200.0f);
    rig.touch(false);
    rig.processDc(0.2f);
    REQUIRE(rig.xy->running());
    rig.touch(true);
    rig.processDc(0.2f);
    CHECK(rig.xy->running());

    // Explicit detach helpers + collectRetired.
    rig.xy->detachHistoryRing(rig.blk.blockIndex);
    rig.xy->detachEchoTank(rig.blk.blockIndex);
    CHECK(rig.xy->collectRetired(rig.blk.blockIndex + 10) >= 1u);
    CHECK(rig.xy->retiredPending() == 0u);

    // Re-prepare with both buffers still attached frees them cleanly; sr = 0.0 falls back to 44100.
    rig.select("SPIRAL");
    rig.installNewRing();
    rig.installNewTank();
    CHECK(rig.xy->onDemandBytes() > 0u);
    REQUIRE(rig.xy->prepare(0.0, kN));
    CHECK(rig.xy->onDemandBytes() == 0u);
    rig.xy->setContext(&rig.ctx);
    rig.xy->setBlock(&rig.blk);

    // Destructor with ring + echo tank + retired entry still attached leaks nothing.
    {
        XyRig doomed;
        doomed.buildPrepare();
        doomed.select("SPIRAL");
        doomed.installNewRing();
        doomed.installNewTank();
        doomed.installNewRing();
        CHECK(doomed.xy->onDemandBytes() > 0u);
        (void)doomed.xy->collectRetired(doomed.blk.blockIndex);
        CHECK(doomed.xy->retiredPending() >= 1u);
    }
}

TEST_CASE("cov2.xyfx.all.fields.remap.pair.and.strip", "[cov2][xyfx]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.select("FILTER / REVERB");

    rig.field(engine::fxbank::XyField::XParam, 0.0f);
    rig.field(engine::fxbank::XyField::YParam, 8.0f);
    CHECK(rig.xy->xParam() == 0);
    CHECK(rig.xy->yParam() == 8);
    CHECK(rig.xy->knobX() == 0);
    CHECK(rig.xy->knobY() == 8);
    rig.field(engine::fxbank::XyField::X, 0.25f, 1);
    rig.field(engine::fxbank::XyField::Y, 0.75f, 1);
    CHECK_FALSE(rig.xy->engaged());

    rig.field(engine::fxbank::XyField::YParam, 0.0f);
    CHECK(rig.xy->knobY() == 0);
    rig.field(engine::fxbank::XyField::XParam, -10.0f);
    rig.field(engine::fxbank::XyField::YParam, 99.0f);
    CHECK(rig.xy->xParam() == engine::fxbank::kXyAxisOff);
    CHECK(rig.xy->yParam() == engine::fxbank::kXyKnobs - 1);

    rig.field(engine::fxbank::XyField::X, 0.6f, 0);
    CHECK(rig.xy->engaged());

    rig.field(engine::fxbank::XyField::Mix, 50.0f);
    CHECK(rig.xy->mix() == Catch::Approx(0.5f).margin(1e-6f));
    rig.field(engine::fxbank::XyField::Mix, 150.0f);
    CHECK(rig.xy->mix() == 1.0f);
    rig.field(engine::fxbank::XyField::Mix, -20.0f);
    CHECK(rig.xy->mix() == 0.0f);
    rig.field(engine::fxbank::XyField::Mix, 50.0f);

    rig.field(engine::fxbank::XyField::Output, 5.0f);
    CHECK(rig.xy->output() == 5);
    rig.field(engine::fxbank::XyField::Output, -2.0f);
    CHECK(rig.xy->output() == 0);
    rig.field(engine::fxbank::XyField::Output, 99.0f);
    CHECK(rig.xy->output() == engine::mix::kOutAssigns - 1);

    rig.field(engine::fxbank::XyField::Tracks, static_cast<float>(base::xy::kGroupB));
    CHECK(rig.xy->tracks() == base::xy::kGroupB);
    rig.field(engine::fxbank::XyField::Tracks, static_cast<float>(base::xy::kGroupA));
    CHECK(rig.xy->tracks() == base::xy::kGroupA);
    rig.field(engine::fxbank::XyField::Tracks, static_cast<float>(0x00FF));
    CHECK(rig.xy->tracks() == 0x00FF);
    rig.field(engine::fxbank::XyField::Tracks, 999999.0f);
    CHECK(rig.xy->tracks() == base::xy::kAllTracks);
    rig.field(engine::fxbank::XyField::Tracks, -99.0f);
    CHECK(rig.xy->tracks() == base::xy::kGroupB);

    rig.field(engine::fxbank::XyField::Limiter, 0.0f);
    CHECK_FALSE(rig.xy->limiter());
    CHECK(rig.xy->limiterGain() == 1.0f);
    rig.field(engine::fxbank::XyField::Limiter, 1.0f);
    CHECK(rig.xy->limiter());

    rig.field(engine::fxbank::XyField::Latch, 1.0f);
    CHECK(rig.xy->latch());
    rig.touch(true);
    rig.touch(false);
    CHECK(rig.xy->latched());
    rig.field(engine::fxbank::XyField::Latch, 0.0f);
    CHECK_FALSE(rig.xy->latch());
    CHECK_FALSE(rig.xy->latched());

    rig.field(engine::fxbank::XyField::Hold, 1.0f);
    rig.touch(true);
    rig.touch(false);
    CHECK(rig.xy->latched());
    rig.field(engine::fxbank::XyField::Bypass, 1.0f);
    CHECK(rig.xy->bypassed());
    CHECK_FALSE(rig.xy->latched());
    rig.field(engine::fxbank::XyField::Bypass, 0.0f);

    rig.field(engine::fxbank::XyField::Reverse, 1.0f);
    CHECK(rig.xy->reversed());
    rig.xy->setReverse(false);
    CHECK_FALSE(rig.xy->reversed());

    rig.field(engine::fxbank::XyField::Strip, 1.0f);
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onStrip(80, true);
    }
    CHECK(rig.xy->stripEnabled());
    rig.field(engine::fxbank::XyField::Strip, 0.0f);
    CHECK_FALSE(rig.xy->stripEnabled());

    rig.field(engine::fxbank::XyField::Release, 5000.0f);
    CHECK(rig.xy->releaseMs() == Catch::Approx(engine::fxbank::kXyReleaseMaxMs).margin(1e-3f));
    rig.field(engine::fxbank::XyField::Count, 1.0f);

    CHECK(rig.xy->knobDefault(0, 0) >= 0.0f);
    CHECK(rig.xy->knobDefault(0, 0) <= 1.0f);
    CHECK(rig.xy->routedTracks() == base::xy::kOutput);
    CHECK(rig.xy->routedOutput() == 0);
}

TEST_CASE("cov2.xyfx.tape.stop.drain.and.looper.midflight.jump", "[cov2][xyfx]")
{
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("TAPE STOP");
        rig.touch(true);
        rig.processDc(0.4f);

        rig.touch(false);
        rig.installNewRing();
        for (int i = 0; i < 40; ++i)
        {
            rig.processDc(0.5f);
        }
        rig.field(engine::fxbank::XyField::XParam, 0.0f);
        rig.field(engine::fxbank::XyField::X, 0.0f); // 0.1 s = 4410 frames (~69 blocks)
        rig.touch(true);

        bool sawAudible = false;
        alignas(16) float tailL[kN]{};
        alignas(16) float tailR[kN]{};
        for (int blk = 0; blk < 90; ++blk)
        {
            fillDc(tailL, tailR, kN, 0.5f);
            rig.process(tailL, tailR);
            REQUIRE(allFinite(tailL, kN));
            REQUIRE(allFinite(tailR, kN));
            if (blk >= 8 && blk <= 20 && peakOf(tailL, kN) > 0.1f)
            {
                sawAudible = true;
            }
        }
        CHECK(sawAudible);
        CHECK(isAllZero(tailL, kN));
        CHECK(isAllZero(tailR, kN));
    }

    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("LOOPER");
        rig.touch(true);
        rig.processDc(0.3f);

        rig.touch(false);
        rig.installNewRing();
        for (int i = 0; i < 200; ++i)
        {
            rig.processDc(0.4f);
        }
        rig.blk.playing = false;
        rig.field(engine::fxbank::XyField::XParam, static_cast<float>(engine::fxbank::kLooperLength));
        rig.field(engine::fxbank::XyField::YParam, static_cast<float>(engine::fxbank::kLooperSpeed));
        rig.field(engine::fxbank::XyField::X, 1.0f); // 4 bars (triggers loopLength halving)
        rig.field(engine::fxbank::XyField::Y, 0.5f);
        rig.touch(true);

        for (int i = 0; i < 60; ++i)
        {
            rig.processDc(0.0f);
        }
        CHECK(rig.xy->loopHead() > 3000.0);

        rig.field(engine::fxbank::XyField::X, 0.0f); // mid-flight jump down to 1/32 beat
        alignas(16) float l[kN]{};
        alignas(16) float r[kN]{};
        rig.process(l, r);
        CHECK(allFinite(l, kN));
        CHECK(allFinite(r, kN));
        CHECK(rig.xy->loopFrames() > 0);
        CHECK(rig.xy->loopHead() < static_cast<double>(rig.xy->loopFrames()));

        rig.xy->setBlock(nullptr);
        const std::int64_t f0 = rig.xy->frame();
        rig.xy->skipOutputBlock();
        CHECK(rig.xy->frame() == f0 + kN);
        rig.process(l, r);
        CHECK(allFinite(l, kN));
    }
}

TEST_CASE("cov2.xyfx.limiter.above.ceiling.release.and.fullwet.modes", "[cov2][xyfx]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.select("GATE");
    rig.field(engine::fxbank::XyField::Mix, 100.0f);
    rig.touch(true);

    for (int i = 0; i < 10; ++i)
    {
        rig.processDc(0.2f);
    }
    REQUIRE(rig.xy->wetGain() == 1.0f);

    alignas(16) float lowL[kN]{};
    alignas(16) float lowR[kN]{};
    fillDc(lowL, lowR, kN, 0.5f);
    rig.process(lowL, lowR);
    CHECK(rig.xy->outPeak() <= kCeil);
    CHECK(rig.xy->limiterGain() == 1.0f);

    alignas(16) float hotL[kN]{};
    alignas(16) float hotR[kN]{};
    fillDc(hotL, hotR, kN, 2.0f);
    rig.process(hotL, hotR);
    CHECK(peakOf(hotL, kN) <= kCeil + 1e-6f);
    CHECK(peakOf(hotR, kN) <= kCeil + 1e-6f);
    const float gr = rig.xy->limiterGain();
    CHECK(gr < 1.0f);

    alignas(16) float relL[kN]{};
    alignas(16) float relR[kN]{};
    fillDc(relL, relR, kN, 0.2f);
    rig.process(relL, relR);
    CHECK(rig.xy->limiterGain() > gr);
    CHECK(rig.xy->limiterGain() <= 1.0f);

    rig.field(engine::fxbank::XyField::Limiter, 0.0f);
    alignas(16) float rawL[kN]{};
    alignas(16) float rawR[kN]{};
    fillDc(rawL, rawR, kN, 1.8f);
    rig.process(rawL, rawR);
    CHECK(peakOf(rawL, kN) > kCeil);
    CHECK(rig.xy->limiterGain() == 1.0f);

    rig.field(engine::fxbank::XyField::Mix, 50.0f);
    for (int i = 0; i < 12; ++i)
    {
        rig.processDc(0.2f);
    }
    CHECK(rig.xy->wetGain() == Catch::Approx(0.5f).margin(1e-6f));
}

TEST_CASE("cov2.xyfx.sleep.lifecycle.all.five.states.and.route_output", "[cov2][xyfx]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.select("FILTER");

    CHECK(rig.xy->sleeping());
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);

    rig.processDc(0.3f);
    CHECK_FALSE(rig.xy->sleeping());
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Active);
    for (int i = 0; i < base::kIdleSleepHoldBlocks; ++i)
    {
        rig.processSilent();
    }
    CHECK(rig.xy->sleeping());
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);

    rig.xy->setBusSleeping(false);
    CHECK_FALSE(rig.xy->sleeping());
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Active);
    rig.xy->setBusSleeping(true);
    CHECK(rig.xy->sleeping());
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);
    rig.xy->setBusSleeping(false);

    // Off when routedTracks == 0 or routedOutput < 0.
    rig.field(engine::fxbank::XyField::Tracks, 0.0f);
    rig.xy->routeOutput(0xFFFFu, 0u);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Off);
    rig.field(engine::fxbank::XyField::Tracks, static_cast<float>(base::xy::kOutput));
    rig.xy->routeOutput(0u, 0u);
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Off);

    // Active -> MutedBypassed -> Draining -> Sleeping.
    rig.xy->routeOutput(0xFFFFu, 0u);
    rig.touch(true);
    for (int i = 0; i < 4; ++i)
    {
        rig.processDc(0.3f);
    }
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Active);

    rig.xy->setBusSleeping(true);
    CHECK_FALSE(rig.xy->sleeping());
    rig.xy->setBusSleeping(false);

    rig.xy->stop();
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::MutedBypassed);
    rig.touch(false);
    for (int i = 0; i < 16 && rig.xy->running(); ++i)
    {
        rig.processSilent();
    }
    CHECK_FALSE(rig.xy->running());
    rig.processSilent(); // idleBlocks_ 0 -> 1 transitions Active -> Draining
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Draining);
    for (int i = 0; i < base::kIdleSleepHoldBlocks; ++i)
    {
        rig.processSilent();
    }
    CHECK(rig.xy->dspLifecycleState() == dsp::DspLifecycleState::Sleeping);

    // routeOutput while running: track change fades down, output switch with old port present stops first,
    // output switch with old port absent disables and switches immediately.
    rig.touch(true);
    for (int i = 0; i < 4; ++i)
    {
        rig.processDc(0.3f);
    }
    REQUIRE(rig.xy->running());
    rig.field(engine::fxbank::XyField::Tracks, static_cast<float>(base::xy::kGroupB));
    rig.xy->routeOutput(0xFFFFu, 0x00F0u);
    rig.processDc(0.3f);
    rig.xy->routeOutput(0xFFFFu, 0x00F0u);

    rig.field(engine::fxbank::XyField::Tracks, static_cast<float>(base::xy::kOutput));
    rig.xy->routeOutput(0xFFFFu, 0x00F0u);
    for (int i = 0; i < 12; ++i)
    {
        rig.processDc(0.3f);
    }
    rig.field(engine::fxbank::XyField::Output, 2.0f);
    rig.xy->routeOutput(0xFFFFu, 0x00F0u);
    CHECK(rig.xy->routedOutput() == 0);
    for (int i = 0; i < 16 && rig.xy->running(); ++i)
    {
        rig.processDc(0.2f);
    }

    rig.xy->routeOutput(0xFFFFu, 0x00F0u);
    rig.touch(false);
    rig.touch(true);
    rig.processDc(0.3f);
    rig.field(engine::fxbank::XyField::Output, 3.0f);
    rig.xy->routeOutput(0x0008u, 0x00F0u);
    CHECK(rig.xy->routedOutput() == 3);
    CHECK_FALSE(rig.xy->running());

    rig.select("GATE");
    rig.touch(false);
    rig.touch(true);
    rig.processDc(0.3f);
    rig.field(engine::fxbank::XyField::Output, 4.0f);
    rig.xy->routeOutput(0x0010u, 0x00F0u);
    CHECK(rig.xy->routedOutput() == 4);
    CHECK_FALSE(rig.xy->running());
}
