// PR-B6C Pass 2 Forensic App Suite (app::app — tests_app):
//   - ModelParamSource::lockModeOf and ModelParamSource::cycleLockMode over real CommandBus + model::Project:
//     * allowRing = false cycles STEP (Revert=0) -> LATCH (Hold=1) -> STEP (Revert=0) (skipping Ring).
//     * allowRing = true cycles STEP (Revert=0) -> LATCH (Hold=1) -> RING (Ring=3) -> STEP (Revert=0) on fx1/fx2 keys
//       (including .div time-division aliases).
//     * Exactly 1 atomic "LOCK MODE" undo group per cycleLockMode call, including multi-step stepMask edits, with exact
//       undo/redo restoration of previous lock modes and preserved parameter values.
//     * Boundary guards (empty key, zero mask, out-of-range step, null pattern_, unlocked column, non-lockable keys,
//       invalid fx keys), nested outer group preservation, fallback delegation, scope isolation across
//       Scene/Track/Pattern/FX slot, domain::nextLockChange truth table, and edit::SetStepLock clamping.
#include "app/ModelParamSource.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Enums.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace
{
constexpr std::uint16_t guiScope(int scene, int track) noexcept
{
    return static_cast<std::uint16_t>(((scene & (base::kScenes - 1)) << 4) | (track & (base::kTracks - 1)));
}

void seedLock(edit::CommandBus& bus, int scene, int pattern, int track, int step0, model::LockSlot slot, double value,
              model::LockChange change = model::LockChange::Revert)
{
    const edit::StepAt at{base::SceneIndex{scene}, base::PatternIndex{pattern}, base::TrackIndex{track}, step0};
    REQUIRE(bus.execute(
        std::make_unique<edit::SetStepLock>(at, slot, edit::SetStepLock::Lock{value, change}, edit::Coalesce::No)));
}

struct RecordingFallback final : gui::ParamSource
{
    mutable int lockModeCalls = 0;
    int cycleCalls = 0;
    std::uint8_t nextMode = 1;
    mutable std::string lastKey;
    std::uint64_t lastMask = 0;
    bool lastAllowRing = false;

    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0.0f; }
    void set(std::string_view, std::uint16_t, float) override {}
    std::uint64_t revision() const noexcept override { return 0; }
    std::uint8_t lockModeOf(std::string_view key, std::uint16_t, int) const override
    {
        lastKey.assign(key);
        ++lockModeCalls;
        return 3u;
    }
    bool cycleLockMode(std::string_view key, std::uint16_t, std::uint64_t stepMask, bool allowRing,
                       std::uint8_t* outMode) override
    {
        ++cycleCalls;
        lastKey.assign(key);
        lastMask = stepMask;
        lastAllowRing = allowRing;
        if (outMode != nullptr)
            *outMode = nextMode;
        return true;
    }
};
} // namespace

TEST_CASE("b6c app: nextLockChange truth table for allowRing false and true", "[app][b6c][lockmode]")
{
    CHECK(domain::nextLockChange(model::LockChange::Revert, false) == model::LockChange::Hold);
    CHECK(domain::nextLockChange(model::LockChange::Hold, false) == model::LockChange::Revert);
    CHECK(domain::nextLockChange(model::LockChange::Glide, false) == model::LockChange::Revert);
    CHECK(domain::nextLockChange(model::LockChange::Ring, false) == model::LockChange::Revert);

    CHECK(domain::nextLockChange(model::LockChange::Revert, true) == model::LockChange::Hold);
    CHECK(domain::nextLockChange(model::LockChange::Hold, true) == model::LockChange::Ring);
    CHECK(domain::nextLockChange(model::LockChange::Glide, true) == model::LockChange::Ring);
    CHECK(domain::nextLockChange(model::LockChange::Ring, true) == model::LockChange::Revert);
}

TEST_CASE("b6c app: ModelParamSource cycleLockMode allowRing=false cycles STEP->LATCH->STEP with 1 undo group",
          "[app][b6c][lockmode]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src{bus, &pattern};
    const std::uint16_t scope = guiScope(0, 1);

    src.setLock("track.volume", scope, 1, 80.0f);
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Revert));

    const std::size_t depth0 = bus.history().undoDepth();
    std::uint8_t out = 99u;
    REQUIRE(src.cycleLockMode("track.volume", scope, std::uint64_t{1} << 0, false, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK(bus.history().undoDepth() == depth0 + 1u);
    CHECK(bus.undoLabel() == "LOCK MODE");

    REQUIRE(src.cycleLockMode("track.volume", scope, std::uint64_t{1} << 0, false, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Revert));
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Revert));
    CHECK(bus.history().undoDepth() == depth0 + 2u);
    CHECK(bus.undoLabel() == "LOCK MODE");

    // Undo / redo restores exact previous modes.
    REQUIRE(bus.undo());
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Hold));
    REQUIRE(bus.undo());
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Revert));
    REQUIRE(bus.redo());
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Hold));
    REQUIRE(bus.redo());
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Revert));
}

TEST_CASE("b6c app: ModelParamSource cycleLockMode allowRing=true cycles STEP->LATCH->RING->STEP on FX keys & .div",
          "[app][b6c][lockmode][fx]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src{bus, &pattern};
    const std::uint16_t scope = guiScope(0, 2);

    // delay.mix -> k=5 (Fx1P6); delay.time(.div) -> k=0 (Fx1P1); fx2 delay.feedback -> k=1 (Fx2P2).
    seedLock(bus, 0, 0, 2, 0, model::LockSlot::Fx1P6, 0.65, model::LockChange::Revert);
    seedLock(bus, 0, 0, 2, 3, model::LockSlot::Fx1P1, 0.40, model::LockChange::Glide);
    seedLock(bus, 0, 0, 2, 7, model::LockSlot::Fx2P2, 0.55, model::LockChange::Hold);

    const std::size_t depth0 = bus.history().undoDepth();
    std::uint8_t out = 99u;

    REQUIRE(src.cycleLockMode("fx1.delay.mix", scope, std::uint64_t{1} << 0, true, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 1u);
    CHECK(bus.history().undoDepth() == depth0 + 1u);
    CHECK(bus.undoLabel() == "LOCK MODE");

    REQUIRE(src.cycleLockMode("fx1.delay.mix", scope, std::uint64_t{1} << 0, true, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Ring));
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 3u);
    CHECK(bus.history().undoDepth() == depth0 + 2u);
    CHECK(bus.undoLabel() == "LOCK MODE");

    REQUIRE(src.cycleLockMode("fx1.delay.mix", scope, std::uint64_t{1} << 0, true, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Revert));
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 0u);
    CHECK(bus.history().undoDepth() == depth0 + 3u);
    CHECK(bus.undoLabel() == "LOCK MODE");

    // Undo / redo reverses and replays all 3 modes cleanly.
    REQUIRE(bus.undo());
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 3u);
    REQUIRE(bus.undo());
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 1u);
    REQUIRE(bus.undo());
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 0u);
    REQUIRE(bus.redo());
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 1u);
    REQUIRE(bus.redo());
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 3u);
    REQUIRE(bus.redo());
    CHECK(src.lockModeOf("fx1.delay.mix", scope, 1) == 0u);

    // .div suffix resolves to the base FX knob (delay.time -> Fx1P1); legacy Glide advances to Ring when
    // allowRing=true.
    CHECK(src.lockModeOf("fx1.delay.time.div", scope, 4) == static_cast<std::uint8_t>(model::LockChange::Glide));
    REQUIRE(src.cycleLockMode("fx1.delay.time.div", scope, std::uint64_t{1} << 3, true, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Ring));
    CHECK(src.lockModeOf("fx1.delay.time", scope, 4) == 3u);

    // FX2 slot maps independently to Fx2P2.
    REQUIRE(src.cycleLockMode("fx2.delay.feedback", scope, std::uint64_t{1} << 7, true, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Ring));
    CHECK(src.lockModeOf("fx2.delay.feedback", scope, 8) == 3u);
}

TEST_CASE("b6c app: ModelParamSource multi-step stepMask creates 1 atomic LOCK MODE group and preserves values",
          "[app][b6c][lockmode][multistep]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src{bus, &pattern};
    const std::uint16_t scope = guiScope(0, 3);

    seedLock(bus, 0, 0, 3, 0, model::LockSlot::Volume, 40.0, model::LockChange::Revert);
    seedLock(bus, 0, 0, 3, 3, model::LockSlot::Volume, 75.0, model::LockChange::Revert);
    seedLock(bus, 0, 0, 3, 15, model::LockSlot::Volume, 110.0, model::LockChange::Revert);
    seedLock(bus, 0, 0, 3, 63, model::LockSlot::Volume, 95.0, model::LockChange::Revert);

    // Include unlocked step 2 (bit 1) inside the mask; only locked steps must change.
    const std::uint64_t mask = (std::uint64_t{1} << 0) | (std::uint64_t{1} << 1) | (std::uint64_t{1} << 3) |
                               (std::uint64_t{1} << 15) | (std::uint64_t{1} << 63);
    const std::size_t depth0 = bus.history().undoDepth();
    std::uint8_t out = 99u;

    REQUIRE(src.cycleLockMode("track.volume", scope, mask, false, &out));
    CHECK(out == 1u);
    CHECK(bus.history().undoDepth() == depth0 + 1u);
    CHECK(bus.undoLabel() == "LOCK MODE");

    float v = 0.0f;
    CHECK(src.lockModeOf("track.volume", scope, 1) == 1u);
    REQUIRE(src.lockOf("track.volume", scope, 1, v));
    CHECK(v == Catch::Approx(40.0f));
    CHECK(src.lockModeOf("track.volume", scope, 4) == 1u);
    REQUIRE(src.lockOf("track.volume", scope, 4, v));
    CHECK(v == Catch::Approx(75.0f));
    CHECK(src.lockModeOf("track.volume", scope, 16) == 1u);
    REQUIRE(src.lockOf("track.volume", scope, 16, v));
    CHECK(v == Catch::Approx(110.0f));
    CHECK(src.lockModeOf("track.volume", scope, 64) == 1u);
    REQUIRE(src.lockOf("track.volume", scope, 64, v));
    CHECK(v == Catch::Approx(95.0f));
    CHECK_FALSE(src.lockOf("track.volume", scope, 2, v));
    CHECK(src.lockModeOf("track.volume", scope, 2) == 0u);

    // One undo reverts all 4 steps atomically.
    REQUIRE(bus.undo());
    CHECK(src.lockModeOf("track.volume", scope, 1) == 0u);
    CHECK(src.lockModeOf("track.volume", scope, 4) == 0u);
    CHECK(src.lockModeOf("track.volume", scope, 16) == 0u);
    CHECK(src.lockModeOf("track.volume", scope, 64) == 0u);
    REQUIRE(bus.redo());
    CHECK(src.lockModeOf("track.volume", scope, 1) == 1u);
    CHECK(src.lockModeOf("track.volume", scope, 64) == 1u);

    // Mixed modes in stepMask advance based on the first locked step's mode (step 1 = Hold -> Ring when
    // allowRing=true).
    seedLock(bus, 0, 0, 3, 3, model::LockSlot::Volume, 75.0, model::LockChange::Revert);
    REQUIRE(src.cycleLockMode("track.volume", scope, (std::uint64_t{1} << 0) | (std::uint64_t{1} << 3), true, &out));
    CHECK(out == static_cast<std::uint8_t>(model::LockChange::Ring));
    CHECK(src.lockModeOf("track.volume", scope, 1) == 3u);
    CHECK(src.lockModeOf("track.volume", scope, 4) == 3u);
}

TEST_CASE("b6c app: ModelParamSource boundaries, unlocked columns, scope isolation, fallback, and SetStepLock clamp",
          "[app][b6c][lockmode][bounds]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src{bus, &pattern};
    app::ModelParamSource noPattern{bus, nullptr};
    const std::uint16_t s0t1 = guiScope(0, 1);
    const std::uint16_t s2t4 = guiScope(2, 4);

    // Unlocked column and invalid arguments return false/0 with zero undo entries.
    const std::size_t depth0 = bus.history().undoDepth();
    std::uint8_t out = 42u;
    CHECK(src.lockModeOf("track.volume", s0t1, 1) == 0u);
    CHECK_FALSE(src.cycleLockMode("track.volume", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK(out == 42u);
    CHECK_FALSE(src.cycleLockMode("", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK_FALSE(src.cycleLockMode("track.volume", s0t1, 0u, true, &out));
    CHECK(src.lockModeOf("track.volume", s0t1, 0) == 0u);
    CHECK(src.lockModeOf("track.volume", s0t1, base::kStepsPerPattern + 1) == 0u);
    CHECK(noPattern.lockModeOf("track.volume", s0t1, 1) == 0u);
    CHECK_FALSE(noPattern.cycleLockMode("track.volume", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK(src.lockModeOf("track.solo", s0t1, 1) == 0u);
    CHECK_FALSE(src.cycleLockMode("track.solo", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK_FALSE(src.cycleLockMode("track.type", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK_FALSE(src.cycleLockMode("fx3.delay.mix", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK_FALSE(src.cycleLockMode("fx1.", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK_FALSE(src.cycleLockMode("fx1.delay.", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK_FALSE(src.cycleLockMode("fx1.unknown.mix", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK_FALSE(src.cycleLockMode("fx1.delay.unknown", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK(bus.history().undoDepth() == depth0);

    // Scope isolation across Scene/Rack, Track, Pattern, and FX1 vs FX2 vs catalogue slot.
    seedLock(bus, 0, 0, 1, 0, model::LockSlot::Fx1P6, 0.50, model::LockChange::Revert);
    seedLock(bus, 0, 0, 1, 0, model::LockSlot::Fx2P6, 0.50, model::LockChange::Revert);
    seedLock(bus, 0, 0, 1, 0, model::LockSlot::Volume, 90.0, model::LockChange::Revert);
    seedLock(bus, 2, 0, 4, 0, model::LockSlot::Fx1P6, 0.50, model::LockChange::Revert);
    seedLock(bus, 0, 1, 1, 0, model::LockSlot::Fx1P6, 0.50, model::LockChange::Revert);

    REQUIRE(src.cycleLockMode("fx1.delay.mix", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK(out == 1u);
    CHECK(src.lockModeOf("fx1.delay.mix", s0t1, 1) == 1u);
    CHECK(src.lockModeOf("fx2.delay.mix", s0t1, 1) == 0u);
    CHECK(src.lockModeOf("track.volume", s0t1, 1) == 0u);
    CHECK(src.lockModeOf("fx1.delay.mix", s2t4, 1) == 0u);
    pattern = 1;
    CHECK(src.lockModeOf("fx1.delay.mix", s0t1, 1) == 0u);
    pattern = 0;

    // Nested outer group is respected (cycleLockMode does not close the outer group).
    const std::size_t depthBeforeGroup = bus.history().undoDepth();
    bus.beginGroup("OUTER");
    REQUIRE(src.cycleLockMode("fx1.delay.mix", s0t1, std::uint64_t{1} << 0, true, &out));
    CHECK(out == 3u);
    CHECK(bus.inGroup());
    bus.endGroup();
    CHECK(bus.history().undoDepth() == depthBeforeGroup + 1u);
    CHECK(bus.undoLabel() == "OUTER");

    // Non-catalogue key delegates to fallback ParamSource.
    RecordingFallback fallback;
    src.setFallback(&fallback);
    CHECK(src.lockModeOf("clap.p0", s0t1, 2) == 3u);
    CHECK(fallback.lockModeCalls == 1);
    CHECK(fallback.lastKey == "clap.p0");
    REQUIRE(src.cycleLockMode("clap.p0", s0t1, std::uint64_t{1} << 1, true, &out));
    CHECK(fallback.cycleCalls == 1);
    CHECK(fallback.lastMask == (std::uint64_t{1} << 1));
    CHECK(fallback.lastAllowRing);
    CHECK(out == 1u);
    src.setFallback(nullptr);

    // edit::SetStepLock clamps out-of-range LockChange (4, 255) to Revert (0).
    seedLock(bus, 0, 0, 1, 5, model::LockSlot::Fx1P6, 0.4, static_cast<model::LockChange>(4));
    CHECK(src.lockModeOf("fx1.delay.mix", s0t1, 6) == 0u);
    seedLock(bus, 0, 0, 1, 6, model::LockSlot::Fx1P6, 0.4, static_cast<model::LockChange>(255));
    CHECK(src.lockModeOf("fx1.delay.mix", s0t1, 7) == 0u);
}
