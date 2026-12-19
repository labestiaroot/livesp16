// PR-C3 FX reset hardening: EffectBase::clearAndReset(), MultiReverb::clearState() and tailSeconds alignment.
#include "base/Limits.h"
#include "fx/EffectBase.h"
#include "fx/EffectRegistry.h"
#include "fx/effects/MultiReverb.h"

#include <catch_amalgamated.hpp>

using namespace ::fx;
using namespace ::fx::effects;

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;
} // namespace

TEST_CASE("pr_c3.fx.reset.multireverb.clearState.resets.xfade.and.sleep", "[fx][pr_c3]")
{
    MultiReverb rev;
    rev.prepare(48000.0, kN);
    rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kPlate);
    rev.setOption(MultiReverb::kOptAlgorithm, MultiReverb::kHall);
    rev.setOption(kClearState, 1);
    CHECK_FALSE(rev.crossfading());
    CHECK_FALSE(rev.sleeping());
}

TEST_CASE("pr_c3.fx.reset.clearAndReset.clears.state", "[fx][pr_c3]")
{
    const auto* desc = EffectRegistry::builtin().find("multiReverb");
    REQUIRE(desc != nullptr);
    auto dirty = desc->create();
    auto fresh = desc->create();
    REQUIRE(dirty != nullptr);
    REQUIRE(fresh != nullptr);
    dirty->prepare(48000.0, kN);
    fresh->prepare(48000.0, kN);

    // Pollute dirty.
    for (int k = 0; k < 6; ++k)
        dirty->setParam(k, 0.9f);
    dirty->setOption(0, 4);
    // Process some audio to dirty internal state.
    {
        alignas(16) float l[kN] {};
        alignas(16) float r[kN] {};
        for (int i = 0; i < kN; ++i)
            l[i] = r[i] = 0.3f;
        fx::ProcessContext ctx {};
        ctx.sampleRate = 48000.0;
        ctx.bpm = 120.0;
        ctx.transportRunning = true;
        dirty->process(l, r, ctx);
    }

    // Aligned helper: clear state + reset.
    dirty->clearAndReset();

    // Align parameters/algo with fresh.
    for (int k = 0; k < 6; ++k)
    {
        dirty->setParam(k, 0.5f);
        fresh->setParam(k, 0.5f);
    }
    dirty->setOption(0, 2);
    fresh->setOption(0, 2);
    fresh->reset();

    alignas(16) float inL[kN] {};
    alignas(16) float inR[kN] {};
    for (int i = 0; i < kN; ++i)
        inL[i] = inR[i] = 0.25f;
    alignas(16) float dL[kN] {};
    alignas(16) float dR[kN] {};
    alignas(16) float fL[kN] {};
    alignas(16) float fR[kN] {};
    std::memcpy(dL, inL, sizeof inL);
    std::memcpy(dR, inR, sizeof inR);
    std::memcpy(fL, inL, sizeof inL);
    std::memcpy(fR, inR, sizeof inR);

    fx::ProcessContext ctx {};
    ctx.sampleRate = 48000.0;
    ctx.bpm = 120.0;
    ctx.transportRunning = true;
    dirty->process(dL, dR, ctx);
    fresh->process(fL, fR, ctx);

    CHECK(std::memcmp(dL, fL, sizeof dL) == 0);
    CHECK(std::memcmp(dR, fR, sizeof dR) == 0);
}

TEST_CASE("pr_c3.fx.reset.tailSeconds.alignment", "[fx][pr_c3]")
{
    const auto* desc = EffectRegistry::builtin().find("multiReverb");
    REQUIRE(desc != nullptr);
    CHECK(desc->tailSeconds == 2.5f);
    CHECK(::fx::EffectRegistry::builtin().find("reverb")->tailSeconds == 2.5f);
}