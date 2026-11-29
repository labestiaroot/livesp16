// The sequencer's FX p-locks (SEQ-025/026, FX-078…080; v1 SequencerStage::applyFxLocks): the step's Fx1P* / Fx2P*
// locks reach the track's insert slots after the router, unlocked knobs snap back to the stored value at every step,
// PARAM steps apply locks too, and neither the sequencer's paired Offs nor ratchet repeats touch the FX.
#include "FxBankTestUtil.h"
#include "SeqRig.h"

#include "engine/seq/FxLocks.h"

#include <catch_amalgamated.hpp>

namespace seq = engine::seq;
using engine::fxbank::insertSlot;

namespace
{
int gainTestType(const engine::fxbank::FxSlotBank& bank)
{
    return fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "gainTest");
}

void lock(model::Pattern& p, int step, int track, model::LockSlot slot, double v)
{
    p.setLock(model::StepLock {static_cast<std::uint8_t>(step), static_cast<std::uint8_t>(track), slot, v,
                               model::LockChange::Revert});
}

// Runs the rig to `ppq`, applying the FX locks after every block's router pass.
int runTo(seqtest::Rig& rig, engine::fxbank::FxSlotBank& bank, double ppq)
{
    int applied = 0;
    while (rig.clock.ppqAt(rig.clock.block) < ppq)
    {
        rig.step();
        applied += seq::applyFxLocks(rig.router, bank);
    }
    return applied;
}
} // namespace

TEST_CASE("fx.locks: a step's LockSet becomes FxStepLocks (FX1 = Fx1P1…P6, FX2 = Fx2P1…P6)", "[seq][fx][locks]")
{
    std::vector<float> values(model::kLockSlotCount, 0.0f);
    const int a = static_cast<int>(model::LockSlot::Fx1P3), b = static_cast<int>(model::LockSlot::Fx2P1);
    const int pitch = static_cast<int>(model::LockSlot::Pitch);
    values[static_cast<std::size_t>(a)] = 0.3f;
    values[static_cast<std::size_t>(b)] = 0.9f;
    values[static_cast<std::size_t>(pitch)] = 5.0f;
    const engine::notes::LockSet set {(1ull << a) | (1ull << b) | (1ull << pitch), values.data(), nullptr};
    const auto l = seq::fxStepLocks(&set, 3, -1);
    CHECK(l.type[0] == 3);
    CHECK(l.type[1] == -1);
    CHECK(l.mask[0] == (1u << 2));
    CHECK(l.mask[1] == 1u);
    CHECK(l.value[0][2] == 0.3f);
    CHECK(l.value[1][0] == 0.9f);
    const auto none = seq::fxStepLocks(nullptr, 1, 2);
    CHECK(none.mask[0] == 0);
    CHECK(none.mask[1] == 0);
    CHECK(none.type[1] == 2);
}

TEST_CASE("fx.locks: locked steps set the knob, unlocked steps snap it back, PARAM steps lock, Offs and repeats do not",
          "[seq][fx][locks]")
{
    engine::fxbank::FxSlotBank bank;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    REQUIRE(gt >= 0);
    const int track = 2, s = insertSlot(track, 1);
    REQUIRE(banktest::post(bank, "fx2.type", static_cast<float>(gt + 1), track));
    REQUIRE(banktest::post(bank, "fx2.gainTest.gain", 0.25f, track));
    REQUIRE(bank.effective(s, 0) == 0.25f);

    seqtest::Rig rig;
    seq::PerfStage perf;
    perf.setSequencer(&rig.seq);
    rig.perf = &perf;
    rig.seq.setGateSteps(0, track, 1.0f); // a gated track: every note's Off is a Sequencer event
    auto p = seqtest::pattern(16, track, {0, 4});
    lock(p, 0, track, model::LockSlot::Fx2P1, 0.75);
    lock(p, 0, track, model::LockSlot::RetriggerCount, 3.0); // repeats at 1/4 step after step 0
    p.cells[track][8].trig = model::Trig::Param;
    lock(p, 8, track, model::LockSlot::Fx2P1, 0.6);
    rig.setPattern(0, 0, p);
    rig.clock.play();

    CHECK(runTo(rig, bank, 0.2) == 1); // step 0 (its repeats and Offs do not count)
    CHECK(bank.effective(s, 0) == 0.75f);
    CHECK(bank.lockMask(s) == 1u);
    CHECK(runTo(rig, bank, 0.9) == 0); // the repeats and every Off: the lock holds
    CHECK(rig.of(engine::notes::NoteKind::Off, track).size() >= 3u);
    CHECK(bank.effective(s, 0) == 0.75f);
    CHECK(runTo(rig, bank, 1.1) == 1); // step 4 without a lock: back to the stored value
    CHECK(bank.effective(s, 0) == 0.25f);
    CHECK(bank.lockMask(s) == 0u);
    CHECK(runTo(rig, bank, 2.1) == 1); // step 8: a PARAM step's lock
    CHECK(bank.effective(s, 0) == 0.6f);
    // The other insert (FX1, Off) and other tracks stay untouched.
    CHECK(bank.lockMask(insertSlot(track, 0)) == 0u);
    CHECK(bank.lockMask(insertSlot(3, 1)) == 0u);
}
