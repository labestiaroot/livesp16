// PR-HF1 Pass 2: FxProcessor / FxSlotBank phantom active bits on blank scratch projects.
#include "engine/fx/FxSlotBank.h"
#include "engine/voice/stretch/StretchGovernor.h"
#include "unit/engine/FxBankTestUtil.h"

#include "fx/EffectRegistry.h"

#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <string_view>

using engine::fxbank::FxSlotBank;

namespace
{
constexpr int kN = base::kBlockFrames;

bool allMaskZero(const FxSlotBank& bank)
{
    for (const auto w : bank.sparseActiveSlotsMask())
        if (w != 0)
            return false;
    return true;
}
} // namespace

TEST_CASE("fx.slotbank: mutators on an EffectType::Off slot keep sparseActiveSlotsMask_ cleared",
          "[engine][fx][slotbank][hf1]")
{
    FxSlotBank bank;
    banktest::build(bank);

    CHECK_FALSE(bank.anyActive());
    REQUIRE(allMaskZero(bank));

    auto& proc = bank.physicalSlot(0);

    proc.setDisabled(true);
    proc.setDisabled(false);
    proc.setBypass(true);
    proc.setBypass(false);
    proc.setParam(-1, 0, 0.5f);
    proc.setQuirkProfile(0x1u);
    CHECK(proc.idle());

    proc.silenceAndClear();

    bank.setBypass(0, true);
    bank.setBypass(0, false);
    bank.silenceAndClear();

    CHECK_FALSE(bank.anyActive());
    CHECK(allMaskZero(bank));
}

TEST_CASE("fx.slotbank: a tail-sleeping slot stays dispatchable on wake and is skipped by StretchGovernor::governorInput()",
          "[engine][fx][slotbank][hf1]")
{
    FxSlotBank bank;
    banktest::build(bank);

    auto& proc = bank.physicalSlot(0);
    int dist = -1;
    for (int t = 0; t < proc.typeCount(); ++t)
        if (proc.descriptor(t) != nullptr && proc.descriptor(t)->id == "distortion")
            dist = t;
    REQUIRE(dist >= 0);

    proc.setParam(dist, 0, 0.9f);
    proc.setParam(dist, 5, 1.0f);
    proc.requestType(dist);

    bank.setBypass(0, false);
    CHECK((bank.sparseActiveSlotsMask()[0] & 1u) != 0u);

    auto ctx = bank.context();
    ctx.triggerOffset.fill(-1);

    for (int b = 0; b < 8 && !proc.tailSleeping(); ++b)
    {
        std::array<float, kN> l {}, r {};
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        (void)proc.process(l.data(), r.data(), ctx);
    }
    for (int b = 0; b < 64 && !proc.tailSleeping(); ++b)
    {
        std::array<float, kN> l {}, r {};
        l.fill(0.0f);
        r.fill(0.0f);
        base::rt::ScopedRealtimeThread rt;
        (void)proc.process(l.data(), r.data(), ctx);
    }
    REQUIRE(proc.tailSleeping());

    bank.setBypass(0, false);
    CHECK((bank.sparseActiveSlotsMask()[0] & 1u) != 0u);

    const auto gi = engine::voice::stretch::governorInput(bank);
    CHECK(gi.activeInserts == 0);
}

TEST_CASE("fx.slotbank: OnDemand adopt on an Off slot refreshes idle and keeps active mask cleared",
          "[engine][fx][slotbank][hf1]")
{
    FxSlotBank bank;
    bank.build(fx::EffectRegistry::builtin(), banktest::kTestFlags, fx::Instances::OnDemand);
    REQUIRE(bank.prepare(44100.0, base::kBlockFrames));
    auto& proc = bank.physicalSlot(0);
    int dist = -1;
    for (int t = 0; t < proc.typeCount(); ++t)
        if (proc.descriptor(t) != nullptr && proc.descriptor(t)->id == "distortion")
            dist = t;
    REQUIRE(dist >= 0);
    auto inst = bank.acquireInstance(0, dist);
    REQUIRE(inst != nullptr);
    CHECK(bank.adopt(0, dist, inst.release()) == nullptr);
    CHECK_FALSE(bank.anyActive());
    CHECK(allMaskZero(bank));
}
