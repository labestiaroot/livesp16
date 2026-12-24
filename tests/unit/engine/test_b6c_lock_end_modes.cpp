// PR-B6C Pass 2 Forensic Engine Suite (app::engine — tests_engine):
//   - LockChange::Ring == 3 enum parity and invalid-value clamping in seq::fxStepLocks & PlaybackLocks.
//   - 485-frame (~11 ms) anti-click linear glide on LockChange::Revert (STEP) in both PlaybackLocks and FxSlotBank,
//     verifying exact frame-by-frame / block-by-block intermediate values and final arrival at base.
//   - LockChange::Hold / legacy LockChange::Glide (LATCH) persistence until next lock, STOP, or pattern switch.
//   - SourceBank multi-rack glide/Hold isolation, resetPlaybackLocksForRack, and stopPlayback(false/true).
//   - FxSlotBank LockChange::Ring (RING) sparse 0..127 chain tail parity across 16x16 Racks, focusedRack switching
//     isolation, -90 dBFS (3.1622777e-5f) 128-frame tail release boundary, mixed Hold+Ring, 2D applyFxLocks routing,
//     immediate release APIs (clearStepLocks / silenceAndClear / clearRackStepLocks / clearTrackStepLocks /
//     releaseTrackChain double-release idempotency), and 128-chain pool exhaustion boundaries.
#include "FxBankTestUtil.h"
#include "VoiceHarness.h"

#include "base/Limits.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/FxLocks.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/PlaybackParams.h"
#include "model/Enums.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace
{
using engine::fxbank::FxSlotBank;
using engine::fxbank::FxStepLocks;
using engine::fxbank::insertSlot;
using engine::voice::PlaybackLocks;
using engine::voice::PlaybackParams;

namespace lockslot = engine::voice::lockslot;

int gainTestType(const FxSlotBank& bank)
{
    return fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "gainTest");
}

FxStepLocks makeSingleKnobLock(int type, int unit, int k, float value, std::uint8_t change) noexcept
{
    FxStepLocks locks{};
    locks.type[0] = -1;
    locks.type[1] = -1;
    locks.type[unit] = static_cast<std::int8_t>(type);
    locks.mask[unit] = static_cast<std::uint8_t>(1u << k);
    locks.value[unit][k] = value;
    locks.change[unit][k] = change;
    return locks;
}

FxStepLocks makeEmptyLocks(int type, int unit) noexcept
{
    FxStepLocks locks{};
    locks.type[0] = -1;
    locks.type[1] = -1;
    locks.type[unit] = static_cast<std::int8_t>(type);
    return locks;
}

void processConstantBlock(FxSlotBank& bank, int rack, int track, float amp) noexcept
{
    std::array<float, base::kBlockFrames> l{};
    std::array<float, base::kBlockFrames> r{};
    l.fill(amp);
    r.fill(amp);
    bank.processTrackChain(rack, track, l.data(), r.data());
}
} // namespace

TEST_CASE("b6c engine: LockChange::Ring == 3 parity and out-of-range clamping in fxStepLocks", "[engine][b6c][locks]")
{
    static_assert(static_cast<std::uint8_t>(model::LockChange::Revert) == 0u);
    static_assert(static_cast<std::uint8_t>(model::LockChange::Hold) == 1u);
    static_assert(static_cast<std::uint8_t>(model::LockChange::Glide) == 2u);
    static_assert(static_cast<std::uint8_t>(model::LockChange::Ring) == 3u);
    static_assert(static_cast<std::uint8_t>(engine::voice::LockChange::Ring) == 3u);
    static_assert(PlaybackLocks::kStepRevertGlideFrames == 485);
    static_assert(FxSlotBank::kStepRevertGlideFrames == 485);
    static_assert(FxSlotBank::kRingTailSilenceHoldFrames == 128);
    CHECK(FxSlotBank::kRingTailSilencePeak == Catch::Approx(3.1622777e-5f).margin(1e-11f));

    std::vector<float> values(model::kLockSlotCount, 0.0f);
    std::vector<std::uint8_t> changes(model::kLockSlotCount, 0u);
    const int fx1p1 = static_cast<int>(model::LockSlot::Fx1P1);
    const int fx1p2 = static_cast<int>(model::LockSlot::Fx1P2);
    const int fx1p3 = static_cast<int>(model::LockSlot::Fx1P3);
    const int fx1p4 = static_cast<int>(model::LockSlot::Fx1P4);
    const int fx2p1 = static_cast<int>(model::LockSlot::Fx2P1);
    const int fx2p2 = static_cast<int>(model::LockSlot::Fx2P2);
    const int fx2p3 = static_cast<int>(model::LockSlot::Fx2P3);

    values[static_cast<std::size_t>(fx1p1)] = 0.2f;
    values[static_cast<std::size_t>(fx1p2)] = 0.3f;
    values[static_cast<std::size_t>(fx1p3)] = 0.4f;
    values[static_cast<std::size_t>(fx1p4)] = 0.5f;
    values[static_cast<std::size_t>(fx2p1)] = 0.6f;
    values[static_cast<std::size_t>(fx2p2)] = 0.7f;
    values[static_cast<std::size_t>(fx2p3)] = 0.8f;

    changes[static_cast<std::size_t>(fx1p1)] = 0u;   // Revert
    changes[static_cast<std::size_t>(fx1p2)] = 1u;   // Hold
    changes[static_cast<std::size_t>(fx1p3)] = 2u;   // Glide
    changes[static_cast<std::size_t>(fx1p4)] = 3u;   // Ring
    changes[static_cast<std::size_t>(fx2p1)] = 4u;   // invalid -> 0
    changes[static_cast<std::size_t>(fx2p2)] = 5u;   // invalid -> 0
    changes[static_cast<std::size_t>(fx2p3)] = 255u; // invalid -> 0

    const std::uint64_t mask = (std::uint64_t{1} << fx1p1) | (std::uint64_t{1} << fx1p2) | (std::uint64_t{1} << fx1p3) |
                               (std::uint64_t{1} << fx1p4) | (std::uint64_t{1} << fx2p1) | (std::uint64_t{1} << fx2p2) |
                               (std::uint64_t{1} << fx2p3);
    const engine::notes::LockSet set{mask, values.data(), changes.data()};
    const FxStepLocks out = engine::seq::fxStepLocks(&set, 2, 4);

    CHECK(out.change[0][0] == 0u);
    CHECK(out.change[0][1] == 1u);
    CHECK(out.change[0][2] == 2u);
    CHECK(out.change[0][3] == 3u);
    CHECK(out.change[1][0] == 0u);
    CHECK(out.change[1][1] == 0u);
    CHECK(out.change[1][2] == 0u);
}

TEST_CASE("b6c engine: PlaybackLocks 485-frame frame-by-frame STEP glide, Ring-as-Revert, Hold, and sanitization",
          "[engine][b6c][playback][glide]")
{
    PlaybackLocks locks;
    PlaybackParams base;
    base.pitchCents = 200.0f; // non-zero target (2 st) ensures glide aims at base, not 0

    std::array<float, model::kLockSlotCount> values{};
    std::array<std::uint8_t, model::kLockSlotCount> change{};
    values[static_cast<std::size_t>(lockslot::Pitch)] = 14.0f; // 1400 cents
    change[static_cast<std::size_t>(lockslot::Pitch)] = static_cast<std::uint8_t>(engine::voice::LockChange::Revert);
    const std::uint64_t pitchMask = std::uint64_t{1} << lockslot::Pitch;

    const PlaybackParams locked = locks.resolve(base, pitchMask, values.data(), change.data());
    CHECK(locked.pitchCents == Catch::Approx(1400.0f));
    CHECK_FALSE(locks.hasActiveGlide());
    CHECK(locks.glideRemaining(lockslot::Pitch) == 0);

    // Next step without a lock arms the 485-frame anti-click glide without jumping on frame 0.
    const PlaybackParams glideStart = locks.resolveWithGlide(base, 0, nullptr, nullptr, 0);
    CHECK(glideStart.pitchCents == Catch::Approx(1400.0f));
    CHECK(locks.hasActiveGlide());
    CHECK(locks.glideRemaining(lockslot::Pitch) == 485);
    CHECK(locks.glideValue(lockslot::Pitch, -999.0f) == Catch::Approx(14.0f));

    // Zero/negative advance does not consume remaining frames.
    PlaybackParams noMove = base;
    CHECK(locks.advanceGlide(noMove, 0));
    CHECK(locks.glideRemaining(lockslot::Pitch) == 485);
    CHECK(locks.advanceGlide(noMove, -7));
    CHECK(locks.glideRemaining(lockslot::Pitch) == 485);

    float prevCents = glideStart.pitchCents;
    for (int f = 1; f < PlaybackLocks::kStepRevertGlideFrames; ++f)
    {
        PlaybackParams cur = base;
        REQUIRE(locks.advanceGlide(cur, 1));
        const float alpha = static_cast<float>(f) / static_cast<float>(PlaybackLocks::kStepRevertGlideFrames);
        const float expectedCents = (14.0f + (2.0f - 14.0f) * alpha) * engine::voice::kPitchCentsPerUnit;
        CHECK(cur.pitchCents == Catch::Approx(expectedCents).margin(1e-3f));
        CHECK(cur.pitchCents < prevCents);
        CHECK(cur.pitchCents > base.pitchCents);
        CHECK(locks.glideRemaining(lockslot::Pitch) == PlaybackLocks::kStepRevertGlideFrames - f);
        CHECK(locks.hasActiveGlide());
        prevCents = cur.pitchCents;
    }

    PlaybackParams finalP = base;
    REQUIRE(locks.advanceGlide(finalP, 1));
    CHECK(finalP.pitchCents == Catch::Approx(base.pitchCents));
    CHECK_FALSE(locks.hasActiveGlide());
    CHECK(locks.glideRemaining(lockslot::Pitch) == 0);
    CHECK(locks.glideValue(lockslot::Pitch, -999.0f) == Catch::Approx(-999.0f));

    // Finished glide is a clean no-op on subsequent calls.
    PlaybackParams extra = base;
    CHECK_FALSE(locks.advanceGlide(extra, 1));
    CHECK(locks.glideRemaining(-1) == 0);
    CHECK(locks.glideRemaining(model::kLockSlotCount) == 0);

    // LockChange::Ring (3) and invalid values (4, 5, 255) on voice params behave as Revert (485-frame glide).
    for (const std::uint8_t mode : {std::uint8_t{3}, std::uint8_t{4}, std::uint8_t{5}, std::uint8_t{255}})
    {
        INFO("mode=" << static_cast<int>(mode));
        locks.reset();
        values[static_cast<std::size_t>(lockslot::Pitch)] = -10.0f;
        change[static_cast<std::size_t>(lockslot::Pitch)] = mode;
        CHECK(locks.resolve(base, pitchMask, values.data(), change.data()).pitchCents == Catch::Approx(-1000.0f));
        const PlaybackParams g0 = locks.resolveWithGlide(base, 0, nullptr, nullptr, 0);
        CHECK(g0.pitchCents == Catch::Approx(-1000.0f));
        CHECK(locks.glideRemaining(lockslot::Pitch) == 485);
        CHECK(locks.heldMask() == 0u);
    }

    // Hold (1) and legacy Glide (2) stay latched across unlocked steps and clearGlides(); cleared only by reset().
    for (const std::uint8_t mode : {std::uint8_t{1}, std::uint8_t{2}})
    {
        INFO("holdMode=" << static_cast<int>(mode));
        locks.reset();
        values[static_cast<std::size_t>(lockslot::Pitch)] = 7.0f;
        change[static_cast<std::size_t>(lockslot::Pitch)] = mode;
        CHECK(locks.resolve(base, pitchMask, values.data(), change.data()).pitchCents == Catch::Approx(700.0f));
        CHECK(locks.resolveWithGlide(base, 0, nullptr, nullptr, 64).pitchCents == Catch::Approx(700.0f));
        CHECK_FALSE(locks.hasActiveGlide());
        locks.clearGlides();
        CHECK(locks.applyHeld(base).pitchCents == Catch::Approx(700.0f));
        locks.reset();
        CHECK(locks.applyHeld(base).pitchCents == Catch::Approx(base.pitchCents));
    }

    // A new Hold lock cancels an active glide immediately, and NaN/out-of-range pitch clamps cleanly.
    locks.reset();
    values[static_cast<std::size_t>(lockslot::Pitch)] = std::numeric_limits<float>::quiet_NaN();
    change[static_cast<std::size_t>(lockslot::Pitch)] = 0u;
    CHECK(locks.resolve(base, pitchMask, values.data(), change.data()).pitchCents == Catch::Approx(0.0f));
    const PlaybackParams nanGlide = locks.resolveWithGlide(base, 0, nullptr, nullptr, 0);
    CHECK(nanGlide.pitchCents == Catch::Approx(0.0f));
    CHECK(locks.hasActiveGlide());

    values[static_cast<std::size_t>(lockslot::Pitch)] = 99.0f;
    change[static_cast<std::size_t>(lockslot::Pitch)] = 1u;
    CHECK(locks.resolve(base, pitchMask, values.data(), change.data()).pitchCents ==
          Catch::Approx(engine::voice::kMaxPitchCents));
    CHECK_FALSE(locks.hasActiveGlide());
}

TEST_CASE("b6c engine: SourceBank multi-rack glide, Hold, pattern switch reset, and stopPlayback",
          "[engine][b6c][sourcebank]")
{
    auto pool = std::make_unique<engine::voice::GlobalVoicePool>();
    auto bank = std::make_unique<engine::sources::SourceBank>();
    pool->prepare(base::kEngineRate, base::kBlockFrames);
    bank->prepare(base::kEngineRate, base::kBlockFrames);
    bank->setVoicePool(pool.get());
    bank->setFocusedRack(0);

    std::vector<float> audio(256, 0.25f);
    voicetest::TestBuffer buf(audio);

    PlaybackParams p1;
    p1.pitchCents = 200.0f;
    PlaybackParams p5;
    p5.pitchCents = -100.0f;

    bank->setSample(1, 2, buf.get());
    bank->setPlayback(1, 2, p1);
    bank->setSample(5, 2, buf.get());
    bank->setPlayback(5, 2, p5);

    std::array<float, model::kLockSlotCount> values1{};
    std::array<std::uint8_t, model::kLockSlotCount> changes1{};
    values1[static_cast<std::size_t>(lockslot::Pitch)] = 12.0f;
    changes1[static_cast<std::size_t>(lockslot::Pitch)] = 0u; // Revert (STEP)
    const engine::notes::LockSet lockSet1{std::uint64_t{1} << lockslot::Pitch, values1.data(), changes1.data()};

    std::array<float, model::kLockSlotCount> values5{};
    std::array<std::uint8_t, model::kLockSlotCount> changes5{};
    values5[static_cast<std::size_t>(lockslot::Pitch)] = 7.0f;
    changes5[static_cast<std::size_t>(lockslot::Pitch)] = 1u; // Hold (LATCH)
    const engine::notes::LockSet lockSet5{std::uint64_t{1} << lockslot::Pitch, values5.data(), changes5.data()};

    engine::notes::NoteEvent ev1{};
    ev1.rack = 1;
    ev1.track = 2;
    ev1.velocity = 127;
    ev1.kind = engine::notes::NoteKind::On;
    ev1.locks = &lockSet1;
    bank->push(ev1);
    CHECK(bank->basePitchCents(1, 2) == Catch::Approx(1200.0f));

    engine::notes::NoteEvent ev5{};
    ev5.rack = 5;
    ev5.track = 2;
    ev5.velocity = 127;
    ev5.kind = engine::notes::NoteKind::On;
    ev5.locks = &lockSet5;
    bank->push(ev5);
    CHECK(bank->basePitchCents(5, 2) == Catch::Approx(700.0f));

    // Next unlocked note on Rack 1 Track 2 starts the 485-frame glide at 1200 cents (not 200 cents).
    ev1.locks = nullptr;
    ev5.locks = nullptr;
    bank->push(ev1);
    bank->push(ev5);
    CHECK(bank->basePitchCents(1, 2) == Catch::Approx(1200.0f));
    CHECK(bank->basePitchCents(5, 2) == Catch::Approx(700.0f));

    // Focus switches never disturb gliding or held Racks.
    bank->setFocusedRack(1);
    bank->advancePlaybackGlides(100);
    bank->setFocusedRack(5);
    bank->setFocusedRack(0);
    const float expected100 = (12.0f + (2.0f - 12.0f) * (100.0f / 485.0f)) * 100.0f;
    CHECK(bank->basePitchCents(1, 2) == Catch::Approx(expected100).margin(1e-2f));
    CHECK(bank->basePitchCents(5, 2) == Catch::Approx(700.0f));

    // Pattern switch on Rack 1 resets Rack 1 locks while preserving Rack 5 Hold.
    bank->resetPlaybackLocksForRack(1);
    bank->push(ev1);
    CHECK(bank->basePitchCents(1, 2) == Catch::Approx(200.0f));
    bank->push(ev5);
    CHECK(bank->basePitchCents(5, 2) == Catch::Approx(700.0f));

    // STOP (loopsOnly / hardStop=false) clears Hold on all Racks.
    bank->stopPlayback(false);
    bank->push(ev5);
    CHECK(bank->basePitchCents(5, 2) == Catch::Approx(-100.0f));

    // Re-arm Rack 1 glide and Rack 5 Hold, then hardStop (stopPlayback(true)).
    ev1.locks = &lockSet1;
    ev5.locks = &lockSet5;
    bank->push(ev1);
    bank->push(ev5);
    ev1.locks = nullptr;
    ev5.locks = nullptr;
    bank->push(ev1);
    bank->advancePlaybackGlides(64);
    CHECK(bank->basePitchCents(1, 2) > 200.0f);
    CHECK(bank->basePitchCents(1, 2) < 1200.0f);
    bank->stopPlayback(true);
    bank->push(ev1);
    bank->push(ev5);
    CHECK(bank->basePitchCents(1, 2) == Catch::Approx(200.0f));
    CHECK(bank->basePitchCents(5, 2) == Catch::Approx(-100.0f));
}

TEST_CASE("b6c engine: FxSlotBank 485-frame STEP revert glide and LATCH Hold/Glide persistence",
          "[engine][b6c][fx][glide]")
{
    auto bankPtr = std::make_unique<FxSlotBank>();
    FxSlotBank& bank = *bankPtr;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    REQUIRE(gt >= 0);

    bank.beginBlock(banktest::context(base::kEngineRate, 120.0, true), true);
    bank.setFocusedRack(0);
    REQUIRE(bank.setTrackType(1, 2, 0, gt));
    REQUIRE(bank.setTrackKnob(1, 2, 0, gt, 0, 0.25f));
    const int chain = bank.trackChainFor(1, 2);
    REQUIRE(chain >= 0);
    REQUIRE(chain < engine::fxbank::kMaxTrackChains);

    // Apply STEP (Revert) lock on knob 0.
    bank.applyTrackStepLocks(1, 2, makeSingleKnobLock(gt, 0, 0, 0.85f, 0u));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.85f));
    CHECK(bank.lockMaskTrack(1, 2, 0) == 1u);
    CHECK_FALSE(bank.glideActiveForTrack(1, 2, 0));

    // Next unlocked step arms the 485-frame glide at 0.85 (no 1-sample jump to 0.25).
    bank.applyTrackStepLocks(1, 2, makeEmptyLocks(gt, 0));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.85f));
    CHECK(bank.glideActiveForTrack(1, 2, 0));
    CHECK(bank.glideActiveForChain(chain, 0));
    CHECK(bank.glideRemainingFramesForChain(chain, 0, 0) == 485);
    CHECK_FALSE(bank.insertSleeping(1, 2));
    CHECK(bank.anyAwake());

    float prev = 0.85f;
    for (int block = 1; block <= 7; ++block)
    {
        processConstantBlock(bank, 1, 2, 0.05f);
        const int elapsed = block * base::kBlockFrames; // 64..448
        const float expected = 0.85f + (0.25f - 0.85f) * (static_cast<float>(elapsed) / 485.0f);
        const float cur = bank.effectiveTrack(1, 2, 0, 0);
        CHECK(cur == Catch::Approx(expected).margin(1e-5f));
        CHECK(cur < prev);
        CHECK(cur > 0.25f);
        CHECK(bank.glideActiveForTrack(1, 2, 0));
        CHECK(bank.glideRemainingFramesForChain(chain, 0, 0) == 485 - elapsed);
        prev = cur;
    }

    // Block 8 reaches 512 frames >= 485: lands exactly at stored base 0.25 and clears glide state.
    processConstantBlock(bank, 1, 2, 0.05f);
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.25f));
    CHECK_FALSE(bank.glideActiveForTrack(1, 2, 0));
    CHECK(bank.glideRemainingFramesForChain(chain, 0, 0) == 0);

    // Hold (1) and legacy Glide (2) latch across unlocked steps and audio blocks.
    for (const std::uint8_t holdMode : {std::uint8_t{1}, std::uint8_t{2}})
    {
        INFO("holdMode=" << static_cast<int>(holdMode));
        bank.applyTrackStepLocks(1, 2, makeSingleKnobLock(gt, 0, 0, 0.72f, holdMode));
        CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.72f));
        CHECK(bank.holdMaskForChain(chain, 0) == 1u);
        bank.applyTrackStepLocks(1, 2, makeEmptyLocks(gt, 0));
        for (int b = 0; b < 10; ++b)
            processConstantBlock(bank, 1, 2, 0.01f);
        CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.72f));
        CHECK_FALSE(bank.glideActiveForTrack(1, 2, 0));
        bank.clearTrackStepLocks(1, 2);
        CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.25f));
        CHECK(bank.holdMaskForChain(chain, 0) == 0u);
    }
}

TEST_CASE("b6c engine: FxSlotBank RING sparse 0..127 tail parity across Racks, -90 dBFS release, and 2D applyFxLocks",
          "[engine][b6c][fx][ring]")
{
    auto bankPtr = std::make_unique<FxSlotBank>();
    FxSlotBank& bank = *bankPtr;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    REQUIRE(gt >= 0);

    bank.beginBlock(banktest::context(base::kEngineRate, 120.0, true), true);
    bank.setFocusedRack(0);

    REQUIRE(bank.setTrackType(1, 2, 0, gt));
    REQUIRE(bank.setTrackKnob(1, 2, 0, gt, 0, 0.20f));
    REQUIRE(bank.setTrackType(5, 2, 0, gt));
    REQUIRE(bank.setTrackKnob(5, 2, 0, gt, 0, 0.35f));

    const int chain1 = bank.trackChainFor(1, 2);
    const int chain5 = bank.trackChainFor(5, 2);
    REQUIRE(chain1 >= 0);
    REQUIRE(chain1 < engine::fxbank::kMaxTrackChains);
    REQUIRE(chain5 >= 0);
    REQUIRE(chain5 < engine::fxbank::kMaxTrackChains);
    CHECK(chain1 != chain5);
    CHECK(bank.insertSlotForRack(1, 2, 0) != bank.insertSlotForRack(5, 2, 0));

    // Drive distinct RING locks via 2D seq::applyFxLocks while focusedRack remains 0.
    constexpr float kUnityKnob = 100.0f / 127.0f; // GainTest index 100 => exact unity gain 1.0f
    constexpr float kRack5Ring = 0.90f;
    std::array<float, model::kLockSlotCount> v1{};
    std::array<std::uint8_t, model::kLockSlotCount> c1{};
    v1[static_cast<std::size_t>(model::LockSlot::Fx1P1)] = kUnityKnob;
    c1[static_cast<std::size_t>(model::LockSlot::Fx1P1)] = static_cast<std::uint8_t>(model::LockChange::Ring);
    const engine::notes::LockSet set1{std::uint64_t{1} << static_cast<int>(model::LockSlot::Fx1P1), v1.data(),
                                      c1.data()};

    std::array<float, model::kLockSlotCount> v5{};
    std::array<std::uint8_t, model::kLockSlotCount> c5{};
    v5[static_cast<std::size_t>(model::LockSlot::Fx1P1)] = kRack5Ring;
    c5[static_cast<std::size_t>(model::LockSlot::Fx1P1)] = static_cast<std::uint8_t>(model::LockChange::Ring);
    const engine::notes::LockSet set5{std::uint64_t{1} << static_cast<int>(model::LockSlot::Fx1P1), v5.data(),
                                      c5.data()};

    auto routerPtr = std::make_unique<engine::notes::NoteRouter>();
    engine::notes::NoteRouter& router = *routerPtr;
    engine::notes::NoteEvent e1{};
    e1.rack = 1;
    e1.track = 2;
    e1.velocity = 127;
    e1.kind = engine::notes::NoteKind::On;
    e1.source = engine::notes::NoteSource::Sequencer;
    e1.locks = &set1;
    engine::notes::NoteEvent e5{};
    e5.rack = 5;
    e5.track = 2;
    e5.velocity = 127;
    e5.kind = engine::notes::NoteKind::On;
    e5.source = engine::notes::NoteSource::Sequencer;
    e5.locks = &set5;
    router.setFocusedRack(0);
    router.setAudibleRacks((1u << 1) | (1u << 5));
    router.setAudibleTracks(1, 0xFFFFu);
    router.setAudibleTracks(5, 0xFFFFu);
    REQUIRE(router.push(e1));
    REQUIRE(router.push(e5));
    router.process();
    CHECK(engine::seq::applyFxLocks(router, bank) == 2);

    // Ramp GainTest on Rack 1 to exact unity (1.0f) during the locked step itself.
    processConstantBlock(bank, 1, 2, 0.01f);
    processConstantBlock(bank, 5, 2, 0.01f);
    CHECK_FALSE(bank.ringActiveForTrack(1, 2, 0));
    CHECK_FALSE(bank.ringActiveForTrack(5, 2, 0));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(kUnityKnob));
    CHECK(bank.effectiveTrack(5, 2, 0, 0) == Catch::Approx(kRack5Ring));

    // Next unlocked step transitions both distinct sparse chains into RING tail sustain.
    bank.applyTrackStepLocks(1, 2, makeEmptyLocks(gt, 0));
    bank.applyTrackStepLocks(5, 2, makeEmptyLocks(gt, 0));
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.ringActiveForTrack(5, 2, 0));
    CHECK(bank.ringActiveForChain(chain1, 0));
    CHECK(bank.ringActiveForChain(chain5, 0));
    CHECK_FALSE(bank.insertSleeping(1, 2));
    CHECK_FALSE(bank.insertSleeping(5, 2));
    CHECK(bank.anyAwake());

    // Switching focusedRack between 0, 1, and 5 never cuts RING tails and projects only focusedRack on 1D surface.
    bank.setFocusedRack(0);
    CHECK(bank.effective(insertSlot(2, 0), 0) == Catch::Approx(0.0f));
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.ringActiveForTrack(5, 2, 0));
    bank.setFocusedRack(1);
    CHECK(bank.effective(insertSlot(2, 0), 0) == Catch::Approx(kUnityKnob));
    CHECK(bank.ringActiveForTrack(5, 2, 0));
    bank.setFocusedRack(5);
    CHECK(bank.effective(insertSlot(2, 0), 0) == Catch::Approx(kRack5Ring));
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    bank.setFocusedRack(0);

    // Exact -90 dBFS (3.1622777e-5f) threshold and 128-frame consecutive silence release.
    const float above = FxSlotBank::kRingTailSilencePeak * 1.01f;
    const float below = FxSlotBank::kRingTailSilencePeak * 0.99f;
    processConstantBlock(bank, 1, 2, above);
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.ringSilentFramesForChain(chain1, 0) == 0);

    // 1 block below -90 dBFS: accumulates 64 silent frames, stays active.
    processConstantBlock(bank, 1, 2, below);
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.ringSilentFramesForChain(chain1, 0) == base::kBlockFrames);

    // Negative peak just above -90 dBFS on R channel only resets silentFrames to 0.
    {
        std::array<float, base::kBlockFrames> l{};
        std::array<float, base::kBlockFrames> r{};
        r[31] = -above;
        bank.processTrackChain(1, 2, l.data(), r.data());
    }
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.ringSilentFramesForChain(chain1, 0) == 0);

    // 2 consecutive blocks at exact threshold (<= kRingTailSilencePeak) reach 128 frames and release into glide.
    processConstantBlock(bank, 1, 2, FxSlotBank::kRingTailSilencePeak);
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.ringSilentFramesForChain(chain1, 0) == base::kBlockFrames);
    processConstantBlock(bank, 5, 2, above); // Rack 5 still hot

    processConstantBlock(bank, 1, 2, FxSlotBank::kRingTailSilencePeak);
    CHECK_FALSE(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.glideActiveForTrack(1, 2, 0));
    CHECK(bank.glideRemainingFramesForChain(chain1, 0, 0) == 485);
    CHECK(bank.ringActiveForTrack(5, 2, 0)); // Rack 5 unaffected

    for (int b = 0; b < 8; ++b)
        processConstantBlock(bank, 1, 2, 0.0f);
    CHECK_FALSE(bank.glideActiveForTrack(1, 2, 0));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.20f));
    CHECK(bank.effectiveTrack(5, 2, 0, 0) == Catch::Approx(kRack5Ring));

    // Mixed Hold (k=0) + Ring (k=1) on Rack 1 Track 2: Ring releases & glides while Hold remains latched.
    REQUIRE(bank.setTrackKnob(1, 2, 0, gt, 1, 0.15f));
    FxStepLocks mixed = makeEmptyLocks(gt, 0);
    mixed.mask[0] = 0x03u;
    mixed.value[0][0] = 0.70f;
    mixed.change[0][0] = static_cast<std::uint8_t>(model::LockChange::Hold);
    mixed.value[0][1] = 0.80f;
    mixed.change[0][1] = static_cast<std::uint8_t>(model::LockChange::Ring);
    bank.applyTrackStepLocks(1, 2, mixed);
    bank.applyTrackStepLocks(1, 2, makeEmptyLocks(gt, 0));
    CHECK(bank.ringActiveForTrack(1, 2, 0));
    processConstantBlock(bank, 1, 2, 0.0f);
    processConstantBlock(bank, 1, 2, 0.0f);
    CHECK_FALSE(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.70f));
    CHECK(bank.glideActiveForTrack(1, 2, 0));
    CHECK(bank.glideRemainingFramesForChain(chain1, 0, 0) == 0);
    CHECK(bank.glideRemainingFramesForChain(chain1, 0, 1) == 485);
    for (int b = 0; b < 8; ++b)
        processConstantBlock(bank, 1, 2, 0.0f);
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.70f));
    CHECK(bank.effectiveTrack(1, 2, 0, 1) == Catch::Approx(0.15f));
}

TEST_CASE("b6c engine: FxSlotBank immediate releases, double-release idempotency, and 128-chain pool bounds",
          "[engine][b6c][fx][release][bounds]")
{
    auto bankPtr = std::make_unique<FxSlotBank>();
    FxSlotBank& bank = *bankPtr;
    banktest::build(bank);
    const int gt = gainTestType(bank);
    REQUIRE(gt >= 0);

    bank.beginBlock(banktest::context(base::kEngineRate, 120.0, true), true);
    const auto armRing = [&](int rack, int track, float baseVal, float ringVal)
    {
        REQUIRE(bank.setTrackType(rack, track, 0, gt));
        REQUIRE(bank.setTrackKnob(rack, track, 0, gt, 0, baseVal));
        bank.applyTrackStepLocks(
            rack, track, makeSingleKnobLock(gt, 0, 0, ringVal, static_cast<std::uint8_t>(model::LockChange::Ring)));
        bank.applyTrackStepLocks(rack, track, makeEmptyLocks(gt, 0));
        REQUIRE(bank.ringActiveForTrack(rack, track, 0));
    };

    // clearStepLocks() (STOP) releases every active RING tail immediately and restores stored bases.
    armRing(1, 2, 0.20f, 0.85f);
    armRing(5, 2, 0.30f, 0.90f);
    armRing(5, 3, 0.40f, 0.95f);
    bank.clearStepLocks();
    CHECK_FALSE(bank.ringActiveForTrack(1, 2, 0));
    CHECK_FALSE(bank.ringActiveForTrack(5, 2, 0));
    CHECK_FALSE(bank.ringActiveForTrack(5, 3, 0));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.20f));
    CHECK(bank.effectiveTrack(5, 2, 0, 0) == Catch::Approx(0.30f));

    // silenceAndClear() (hardStop) releases every active RING tail immediately and restores stored bases.
    armRing(1, 2, 0.20f, 0.85f);
    armRing(5, 2, 0.30f, 0.90f);
    bank.silenceAndClear();
    CHECK_FALSE(bank.ringActiveForTrack(1, 2, 0));
    CHECK_FALSE(bank.ringActiveForTrack(5, 2, 0));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.20f));
    CHECK(bank.effectiveTrack(5, 2, 0, 0) == Catch::Approx(0.30f));

    // clearRackStepLocks(1) (pattern switch on Rack 1) leaves Rack 5 active.
    armRing(1, 2, 0.20f, 0.85f);
    armRing(5, 2, 0.30f, 0.90f);
    armRing(5, 3, 0.40f, 0.95f);
    bank.clearRackStepLocks(1);
    CHECK_FALSE(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.effectiveTrack(1, 2, 0, 0) == Catch::Approx(0.20f));
    CHECK(bank.ringActiveForTrack(5, 2, 0));
    CHECK(bank.ringActiveForTrack(5, 3, 0));

    // clearTrackStepLocks(5, 2) leaves Rack 5 Track 3 active.
    bank.clearTrackStepLocks(5, 2);
    CHECK_FALSE(bank.ringActiveForTrack(5, 2, 0));
    CHECK(bank.effectiveTrack(5, 2, 0, 0) == Catch::Approx(0.30f));
    CHECK(bank.ringActiveForTrack(5, 3, 0));

    // New lock during active RING tail immediately ends RING sustain.
    bank.applyTrackStepLocks(5, 3, makeSingleKnobLock(gt, 0, 0, 0.50f, 0u));
    CHECK_FALSE(bank.ringActiveForTrack(5, 3, 0));
    CHECK(bank.effectiveTrack(5, 3, 0, 0) == Catch::Approx(0.50f));

    // releaseTrackChain() clears mapping and is idempotent on double release.
    const int beforeCount = bank.allocatedChainCount();
    REQUIRE(bank.releaseTrackChain(1, 2));
    CHECK(bank.trackChainFor(1, 2) == -1);
    CHECK_FALSE(bank.ringActiveForTrack(1, 2, 0));
    CHECK(bank.allocatedChainCount() == beforeCount - 1);
    CHECK_FALSE(bank.releaseTrackChain(1, 2));
    CHECK(bank.allocatedChainCount() == beforeCount - 1);

    // Out-of-range chain/unit/knob inspection calls return false / 0 safely.
    CHECK_FALSE(bank.ringActiveForChain(-1, 0));
    CHECK_FALSE(bank.ringActiveForChain(engine::fxbank::kMaxTrackChains, 0));
    CHECK_FALSE(bank.ringActiveForChain(0, engine::fxbank::kInsertUnits));
    CHECK(bank.ringSilentFramesForChain(engine::fxbank::kMaxTrackChains, 0) == 0);
    CHECK(bank.glideRemainingFramesForChain(0, 0, base::kKnobs) == 0);
    CHECK(bank.holdMaskForChain(-1, 0) == 0u);

    // Sparse pool capacity boundary: exactly 128 chains allocatable; 129th rejected cleanly.
    const std::uint64_t failsBefore = bank.chainAllocFailed();
    for (int r = 0; r < 8; ++r)
        for (int t = 0; t < base::kTracks; ++t)
            CHECK(bank.allocateTrackChain(r, t) >= 0);
    CHECK(bank.allocatedChainCount() == engine::fxbank::kMaxTrackChains);
    CHECK(bank.chainPoolExhausted());
    CHECK(bank.allocateTrackChain(8, 0) == -1);
    CHECK(bank.chainAllocFailed() == failsBefore + 1u);
}
