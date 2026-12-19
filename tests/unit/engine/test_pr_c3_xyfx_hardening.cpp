// PR-C3 XY FX hardening: executable behaviour checks for the smooth fade on select(),
// HOLD off decoupled from LATCH when LATCH is active, and no re-latch when Strip=off.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Block.h"
#include "engine/BlockContext.h"
#include "engine/fx/XyFx.h"
#include "engine/fx/XyOwn.h"
#include "fx/EffectRegistry.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;

struct XyRig
{
    std::unique_ptr<engine::fxbank::XyFx> xy = std::make_unique<engine::fxbank::XyFx>();
    fx::ProcessContext ctx {};
    engine::BlockContext blk {};
    XyRig()
    {
        ctx.sampleRate = 44100.0;
        ctx.bpm = 120.0;
        ctx.transportRunning = true;
        ctx.triggerOffset.fill(-1);
        blk.sampleRate = 44100.0;
        blk.frames = kN;
        blk.bpm = 120.0;
        blk.playing = true;
        blk.ppqStart = 0.0;
        blk.ppqEnd = 0.25 * kN / 44100.0 * 120.0 / 60.0;
        blk.blockIndex = 0;
    }
    void buildPrepare()
    {
        xy->build(::fx::EffectRegistry::builtin());
        REQUIRE(xy->prepare(44100.0, kN));
        xy->setContext(&ctx);
        xy->setBlock(&blk);
    }
    void select(const char* label)
    {
        const int idx = engine::fxbank::xyIndexOf(label);
        REQUIRE(idx >= 0);
        base::rt::ScopedRealtimeThread rt;
        xy->onField(engine::fxbank::XyField::Effect, static_cast<float>(idx), 0);
    }
    void touch(bool on)
    {
        base::rt::ScopedRealtimeThread rt;
        xy->onField(engine::fxbank::XyField::Touch, on ? 1.0f : 0.0f, 0);
    }
    void processBlock()
    {
        blk.blockIndex++;
        blk.ppqStart = blk.ppqEnd;
        blk.ppqEnd = blk.ppqStart + 0.25 * kN / 44100.0 * 120.0 / 60.0;
        base::rt::ScopedRealtimeThread rt;
        alignas(16) float l[kN] {};
        alignas(16) float r[kN] {};
        for (int i = 0; i < kN; ++i)
            l[i] = r[i] = 0.4f;
        xy->process(l, r);
    }
};
} // namespace

TEST_CASE("pr_c3.xyfx.select.smooth.fade.preserves.gain", "[engine][xy][pr_c3]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.select("FILTER");
    rig.touch(true);
    for (int i = 0; i < 4; ++i)
        rig.processBlock();
    REQUIRE(rig.xy->running());
    const float gainBefore = rig.xy->wetGain();
    REQUIRE(gainBefore > 0.5f);

    const int gateIdx = engine::fxbank::xyIndexOf("GATE");
    REQUIRE(gateIdx >= 0);
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Effect, static_cast<float>(gateIdx), 0);
    }
    // Smooth fade: gain is NOT hard-cut to zero on select(); it is preserved for the bridge fade.
    CHECK_FALSE(rig.xy->running());
    CHECK(rig.xy->wetGain() > 0.5f);
    CHECK(rig.xy->wetGain() == Catch::Approx(gainBefore).margin(1e-6f));

    rig.processBlock();
    CHECK(rig.xy->running());
}

TEST_CASE("pr_c3.xyfx.hold.off.decoupled.from.latch.when.latch.active", "[engine][xy][pr_c3]")
{
    // Scenario A: LATCH active -> HOLD off does not clear latched_.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("FILTER");
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->onField(engine::fxbank::XyField::Latch, 1.0f, 0);
            rig.xy->onField(engine::fxbank::XyField::Touch, 1.0f, 0);
            rig.xy->onField(engine::fxbank::XyField::Touch, 0.0f, 0); // latches
        }
        REQUIRE(rig.xy->latched());
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->onField(engine::fxbank::XyField::Hold, 1.0f, 0);
            rig.xy->onField(engine::fxbank::XyField::Hold, 0.0f, 0);
        }
        CHECK(rig.xy->latched());
    }

    // Scenario B: LATCH inactive, HOLD active -> HOLD off clears latched_.
    {
        XyRig rig;
        rig.buildPrepare();
        rig.select("FILTER");
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->onField(engine::fxbank::XyField::Hold, 1.0f, 0);
            rig.xy->onField(engine::fxbank::XyField::Touch, 1.0f, 0);
            rig.xy->onField(engine::fxbank::XyField::Touch, 0.0f, 0); // latches (hold active)
        }
        REQUIRE(rig.xy->latched());
        {
            base::rt::ScopedRealtimeThread rt;
            rig.xy->onField(engine::fxbank::XyField::Hold, 0.0f, 0);
        }
        CHECK_FALSE(rig.xy->latched());
    }
}

TEST_CASE("pr_c3.xyfx.no.re.latch.when.strip.off", "[engine][xy][pr_c3]")
{
    XyRig rig;
    rig.buildPrepare();
    rig.select("FILTER");
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Hold, 1.0f, 0);
        rig.xy->onField(engine::fxbank::XyField::Strip, 1.0f, 0);
        rig.xy->onStrip(50, true); // stripTouch on, latched_ cleared by contact
    }
    CHECK_FALSE(rig.xy->latched());
    // Turning Strip off must not re-latch (no onStrip release path).
    {
        base::rt::ScopedRealtimeThread rt;
        rig.xy->onField(engine::fxbank::XyField::Strip, 0.0f, 0);
    }
    CHECK_FALSE(rig.xy->stripEnabled());
    CHECK_FALSE(rig.xy->latched());
}