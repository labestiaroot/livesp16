// Wave 2B Audit v1 Regression Suite — Domain 16x16 Hardening (app::domain — tests_domain):
//   - P1-20: rotateTrack, clearSteps, clearTriggers (StepEdits & Performer), columnOf/putColumn,
//            Clipboard::pasteSteps, and Performer::setPatternLength preserve/rotate/clear stepExtras.overrides,
//            trackLoops, trackProb, trackCond, and locks.
//   - P1-21: domain::scenes::resetScene and domain::scenes::resetTrack clear exclusive Prophet-6 AFS ownership
//            when the deleted rack/track owned AFS, leaving unrelated racks/tracks and Master AFS untouched.
//   - P1-22: Performer::applyCommittedMuteLatch and Performer::randomizeSlices called while a "RECORD" undo
//            group is open do NOT close or split the active "RECORD" group.
#include "domain/Performer.h"
#include "domain/SceneOps.h"
#include "domain/StepEdits.h"

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Enums.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace
{
model::StepCell fullCell(std::uint8_t vel = 120) noexcept
{
    model::StepCell c{};
    c.trig = model::Trig::Full;
    c.velocity = vel;
    return c;
}

model::StepLock makeLock(int step, int track, model::LockSlot slot, double value,
                         model::LockChange change = model::LockChange::Revert) noexcept
{
    model::StepLock l{};
    l.step = static_cast<std::uint8_t>(step);
    l.track = static_cast<std::uint8_t>(track);
    l.slot = slot;
    l.value = value;
    l.change = change;
    return l;
}
} // namespace

TEST_CASE("audit-v1 P1-20: rotateTrack and clearSteps rotate/clear locks and stepExtras.overrides cleanly",
          "[domain][audit-v1][p1-20][steps]")
{
    model::Pattern pat{};
    pat.length = 16;
    pat.cells[2][1] = fullCell(110);
    pat.cells[2][5] = fullCell(90);
    pat.setLock(makeLock(1, 2, model::LockSlot::Volume, 77.0));
    pat.stepExtras.setOverride(1, 2, 40, model::StepCondition::R1of2);

    // Other track (track 3) on same step 1 must stay untouched.
    pat.cells[3][1] = fullCell(100);
    pat.setLock(makeLock(1, 3, model::LockSlot::Pan, -20.0));
    pat.stepExtras.setOverride(1, 3, 65, model::StepCondition::First);

    domain::rotateTrack(pat, 2, domain::StepRange{0, 16}, 3);

    // Track 2 step 1 -> step 4, step 5 -> step 8.
    CHECK(pat.cells[2][1].empty());
    CHECK(pat.cells[2][4].trig == model::Trig::Full);
    CHECK(pat.cells[2][4].velocity == 110);
    CHECK(pat.cells[2][8].trig == model::Trig::Full);
    CHECK(pat.cells[2][8].velocity == 90);

    CHECK(pat.lock(1, 2, model::LockSlot::Volume) == nullptr);
    const auto* movedLock = pat.lock(4, 2, model::LockSlot::Volume);
    REQUIRE(movedLock != nullptr);
    CHECK(movedLock->value == Catch::Approx(77.0));

    CHECK(pat.stepExtras.findOverride(1, 2) == nullptr);
    const auto* movedOv = pat.stepExtras.findOverride(4, 2);
    REQUIRE(movedOv != nullptr);
    CHECK(movedOv->prob == 40);
    CHECK(movedOv->cond == model::StepCondition::R1of2);

    // Track 3 stayed at step 1.
    REQUIRE(pat.lock(1, 3, model::LockSlot::Pan) != nullptr);
    REQUIRE(pat.stepExtras.findOverride(1, 3) != nullptr);

    // clearSteps on step 4 removes cell, lock, and override on track 2 only.
    const int cleared = domain::clearSteps(pat, 2, std::uint64_t{1} << 4);
    CHECK(cleared == 1);
    CHECK(pat.cells[2][4].empty());
    CHECK(pat.lock(4, 2, model::LockSlot::Volume) == nullptr);
    CHECK(pat.stepExtras.findOverride(4, 2) == nullptr);
    CHECK(pat.cells[2][8].trig == model::Trig::Full);
    CHECK(pat.stepExtras.findOverride(1, 3) != nullptr);
}

TEST_CASE("audit-v1 P1-20: clearTriggers, scenes::clearSteps, columnOf/putColumn, pasteSteps, and setPatternLength",
          "[domain][audit-v1][p1-20][scenes][performer]")
{
    SECTION("domain::clearTriggers, scenes::clearSteps, and Performer::clearTriggers clear overrides and locks")
    {
        edit::CommandBus bus;
        {
            auto proj = model::newProject();
            auto& pat = proj->scenes[0].patterns[0];
            pat.cells[1][2] = fullCell();
            pat.setLock(makeLock(2, 1, model::LockSlot::Volume, 55.0));
            pat.stepExtras.setOverride(2, 1, 35, model::StepCondition::First);
            // Track 1 step 6: override only (no trigger cell) to ensure override-only track still clears.
            pat.stepExtras.setOverride(6, 1, 25, model::StepCondition::NotFirst);
            // Track 2 isolation.
            pat.cells[2][2] = fullCell();
            pat.setLock(makeLock(2, 2, model::LockSlot::Pan, 12.0));
            pat.stepExtras.setOverride(2, 2, 80, model::StepCondition::R2of2);
            bus.replaceProject(std::move(proj));
        }

        // 1. domain::clearTriggers on step 2 of track 1.
        REQUIRE(domain::clearTriggers(bus, {0, 0, 1}, std::uint64_t{1} << 2) == 1);
        {
            const auto& pat = bus.project().scenes[0].patterns[0];
            CHECK(pat.cells[1][2].empty());
            CHECK(pat.lock(2, 1, model::LockSlot::Volume) == nullptr);
            CHECK(pat.stepExtras.findOverride(2, 1) == nullptr);
            CHECK(pat.stepExtras.findOverride(6, 1) != nullptr);
            CHECK(pat.stepExtras.findOverride(2, 2) != nullptr);
        }
        REQUIRE(bus.undo());
        REQUIRE(bus.project().scenes[0].patterns[0].stepExtras.findOverride(2, 1) != nullptr);

        // 2. domain::scenes::clearSteps on step 2 of track 1.
        auto clearCmd = domain::scenes::clearSteps(bus.project(), 0, 0, 1, 2, 1);
        REQUIRE(clearCmd != nullptr);
        REQUIRE(bus.execute(std::move(clearCmd)));
        {
            const auto& pat = bus.project().scenes[0].patterns[0];
            CHECK(pat.cells[1][2].empty());
            CHECK(pat.lock(2, 1, model::LockSlot::Volume) == nullptr);
            CHECK(pat.stepExtras.findOverride(2, 1) == nullptr);
            CHECK(pat.stepExtras.findOverride(2, 2) != nullptr);
        }
        REQUIRE(bus.undo());

        // 3. Performer::clearTriggers clears all cells, locks, and overrides on track 1.
        domain::Performer perf{bus, nullptr};
        REQUIRE(perf.clearTriggers(0, 0, 1));
        {
            const auto& pat = bus.project().scenes[0].patterns[0];
            CHECK(pat.cells[1][2].empty());
            CHECK(pat.lock(2, 1, model::LockSlot::Volume) == nullptr);
            CHECK(pat.stepExtras.findOverride(2, 1) == nullptr);
            CHECK(pat.stepExtras.findOverride(6, 1) == nullptr);
            // Track 2 untouched.
            CHECK(pat.cells[2][2].trig == model::Trig::Full);
            CHECK(pat.lock(2, 2, model::LockSlot::Pan) != nullptr);
            CHECK(pat.stepExtras.findOverride(2, 2) != nullptr);
        }

        // Calling clearTriggers again when only an override exists on track 4 returns true and removes it.
        {
            auto proj = std::make_unique<model::Project>(bus.project());
            proj->scenes[0].patterns[0].stepExtras.setOverride(3, 4, 50, model::StepCondition::R1of4);
            bus.replaceProject(std::move(proj));
        }
        REQUIRE(perf.clearTriggers(0, 0, 4));
        CHECK(bus.project().scenes[0].patterns[0].stepExtras.findOverride(3, 4) == nullptr);
    }

    SECTION("columnOf / putColumn and Clipboard::pasteSteps preserve loops, prob, cond, overrides, and locks")
    {
        edit::CommandBus bus;
        {
            auto proj = model::newProject();
            auto& pat = proj->scenes[0].patterns[0];
            pat.length = 16;
            pat.cells[1][2] = fullCell(105);
            pat.setLock(makeLock(2, 1, model::LockSlot::Pitch, 7.0, model::LockChange::Hold));
            pat.stepExtras.setOverride(2, 1, 55, model::StepCondition::R2of3);
            pat.trackLoops.start[1] = 4;
            pat.trackLoops.length[1] = 8;
            pat.trackLoops.rate[1] = model::TrackRate::Div8;
            pat.stepExtras.trackProb[1] = 80;
            pat.stepExtras.trackCond[1] = model::StepCondition::NotFirst;
            pat.trackMutes[1] = true;
            pat.trackSolos[1] = true;

            // Pre-existing stale override on destination track 6 step 8 to verify overwrite.
            pat.stepExtras.setOverride(8, 6, 10, model::StepCondition::First);
            bus.replaceProject(std::move(proj));
        }

        const auto& srcPat = bus.project().scenes[0].patterns[0];
        const auto col = domain::scenes::columnOf(srcPat, 1);
        CHECK(col.loopStart == 4);
        CHECK(col.loopLength == 8);
        CHECK(col.loopRate == model::TrackRate::Div8);
        CHECK(col.trackProb == 80);
        CHECK(col.trackCond == model::StepCondition::NotFirst);
        CHECK(col.mute);
        CHECK(col.solo);
        REQUIRE(col.locks.size() == 1);
        REQUIRE(col.overrides.size() == 1);

        model::Pattern dstPat{};
        domain::scenes::putColumn(dstPat, 5, col);
        CHECK(dstPat.cells[5][2].velocity == 105);
        CHECK(dstPat.trackLoops.start[5] == 4);
        CHECK(dstPat.trackLoops.length[5] == 8);
        CHECK(dstPat.trackLoops.rate[5] == model::TrackRate::Div8);
        CHECK(dstPat.stepExtras.trackProb[5] == 80);
        CHECK(dstPat.stepExtras.trackCond[5] == model::StepCondition::NotFirst);
        CHECK(dstPat.trackMutes[5]);
        CHECK(dstPat.trackSolos[5]);
        const auto* putLock = dstPat.lock(2, 5, model::LockSlot::Pitch);
        REQUIRE(putLock != nullptr);
        CHECK(putLock->value == Catch::Approx(7.0));
        CHECK(putLock->change == model::LockChange::Hold);
        const auto* putOv = dstPat.stepExtras.findOverride(2, 5);
        REQUIRE(putOv != nullptr);
        CHECK(putOv->prob == 55);
        CHECK(putOv->cond == model::StepCondition::R2of3);

        // Clipboard copySteps + pasteSteps onto track 6 at step 8.
        domain::scenes::Clipboard clip;
        REQUIRE(clip.copySteps(bus.project(), 0, 0, 1, 2, 4));
        auto pasteCmd = clip.pasteSteps(bus.project(), 0, 0, 6, 8);
        REQUIRE(pasteCmd != nullptr);
        REQUIRE(bus.execute(std::move(pasteCmd)));

        const auto& after = bus.project().scenes[0].patterns[0];
        CHECK(after.cells[6][8].trig == model::Trig::Full);
        CHECK(after.cells[6][8].velocity == 105);
        const auto* pastedLock = after.lock(8, 6, model::LockSlot::Pitch);
        REQUIRE(pastedLock != nullptr);
        CHECK(pastedLock->value == Catch::Approx(7.0));
        const auto* pastedOv = after.stepExtras.findOverride(8, 6);
        REQUIRE(pastedOv != nullptr);
        CHECK(pastedOv->prob == 55);
        CHECK(pastedOv->cond == model::StepCondition::R2of3);
    }

    SECTION("Performer::setPatternLength duplicates locks and stepExtras.overrides across extended bars")
    {
        edit::CommandBus bus;
        {
            auto proj = model::newProject();
            auto& pat = proj->scenes[0].patterns[0];
            pat.length = 16;
            pat.cells[1][3] = fullCell(118);
            pat.setLock(makeLock(3, 1, model::LockSlot::Pan, -25.0, model::LockChange::Hold));
            pat.stepExtras.setOverride(3, 1, 60, model::StepCondition::R1of4);
            bus.replaceProject(std::move(proj));
        }

        domain::Performer perf{bus, nullptr};
        REQUIRE(perf.setPatternLength(0, 0, 32));

        const auto& extended = bus.project().scenes[0].patterns[0];
        CHECK(extended.length == 32);
        CHECK(extended.cells[1][3].trig == model::Trig::Full);
        CHECK(extended.cells[1][19].trig == model::Trig::Full);
        CHECK(extended.cells[1][19].velocity == 118);

        const auto* origLock = extended.lock(3, 1, model::LockSlot::Pan);
        const auto* dupLock = extended.lock(19, 1, model::LockSlot::Pan);
        REQUIRE(origLock != nullptr);
        REQUIRE(dupLock != nullptr);
        CHECK(dupLock->value == Catch::Approx(-25.0));
        CHECK(dupLock->change == model::LockChange::Hold);

        const auto* origOv = extended.stepExtras.findOverride(3, 1);
        const auto* dupOv = extended.stepExtras.findOverride(19, 1);
        REQUIRE(origOv != nullptr);
        REQUIRE(dupOv != nullptr);
        CHECK(dupOv->prob == 60);
        CHECK(dupOv->cond == model::StepCondition::R1of4);

        REQUIRE(bus.undo());
        CHECK(bus.project().scenes[0].patterns[0].length == 16);
    }
}

TEST_CASE("audit-v1 P1-21: resetScene and resetTrack clear exclusive Prophet-6 AFS ownership",
          "[domain][audit-v1][p1-21][afs]")
{
    SECTION("resetScene clears Rack-owned AFS on deleted rack, leaves unrelated rack AFS untouched")
    {
        edit::CommandBus bus;
        {
            auto proj = model::newProject();
            proj->scenes[5].name = "OTHER";
            auto& afs = proj->settings.afs;
            afs.enabled = true;
            afs.routeMode = model::AfsRouteMode::Post;
            afs.targetKind = model::AfsTargetKind::Rack;
            afs.targetRack = 2;
            afs.sendTrack = -1;
            bus.replaceProject(std::move(proj));
        }

        // Deleting unrelated scene 5 preserves scene 2 AFS ownership.
        auto resetOther = domain::scenes::resetScene(bus.project(), 5);
        REQUIRE(resetOther != nullptr);
        REQUIRE(bus.execute(std::move(resetOther)));
        CHECK(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.targetRack == 2);

        // Deleting owning scene 2 (even though scene 2 itself has default tracks) clears AFS.
        auto resetOwner = domain::scenes::resetScene(bus.project(), 2);
        REQUIRE(resetOwner != nullptr);
        REQUIRE(bus.execute(std::move(resetOwner)));
        CHECK_FALSE(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Off);
        CHECK(bus.project().settings.afs.sendTrack == -1);

        // Undo restores AFS ownership atomically.
        REQUIRE(bus.undo());
        CHECK(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
        CHECK(bus.project().settings.afs.targetRack == 2);
    }

    SECTION("resetTrack clears Track-owned AFS on owning (scene, track) only; resetScene also clears it")
    {
        edit::CommandBus bus;
        {
            auto proj = model::newProject();
            proj->scenes[1].tracks[5].name = "UNRELATED";
            proj->scenes[0].tracks[4].name = "OTHER_RACK";
            auto& afs = proj->settings.afs;
            afs.enabled = true;
            afs.routeMode = model::AfsRouteMode::Pre;
            afs.targetKind = model::AfsTargetKind::Track;
            afs.targetRack = 1;
            afs.sendTrack = 4;
            bus.replaceProject(std::move(proj));
        }

        // Different track in same scene -> AFS preserved.
        auto otherTrack = domain::scenes::resetTrack(bus.project(), 1, 5, true);
        REQUIRE(otherTrack != nullptr);
        REQUIRE(bus.execute(std::move(otherTrack)));
        CHECK(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.targetRack == 1);
        CHECK(bus.project().settings.afs.sendTrack == 4);

        // Same track index in different scene -> AFS preserved.
        auto otherSceneTrack = domain::scenes::resetTrack(bus.project(), 0, 4, true);
        REQUIRE(otherSceneTrack != nullptr);
        REQUIRE(bus.execute(std::move(otherSceneTrack)));
        CHECK(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.targetRack == 1);
        CHECK(bus.project().settings.afs.sendTrack == 4);

        // Owning (scene=1, track=4) -> AFS cleared.
        auto ownerTrack = domain::scenes::resetTrack(bus.project(), 1, 4, false);
        REQUIRE(ownerTrack != nullptr);
        REQUIRE(bus.execute(std::move(ownerTrack)));
        CHECK_FALSE(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Off);
        CHECK(bus.project().settings.afs.sendTrack == -1);

        // Undo restores Track-owned AFS; deleting the owning scene 1 also clears it.
        REQUIRE(bus.undo());
        REQUIRE(bus.project().settings.afs.enabled);
        auto ownerScene = domain::scenes::resetScene(bus.project(), 1);
        REQUIRE(ownerScene != nullptr);
        REQUIRE(bus.execute(std::move(ownerScene)));
        CHECK_FALSE(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Off);
    }

    SECTION("Master-owned AFS is never cleared by resetScene or resetTrack")
    {
        edit::CommandBus bus;
        {
            auto proj = model::newProject();
            proj->scenes[0].name = "SCENE_ZERO";
            proj->scenes[0].tracks[0].name = "TRK_ZERO";
            auto& afs = proj->settings.afs;
            afs.enabled = true;
            afs.routeMode = model::AfsRouteMode::Master;
            afs.targetKind = model::AfsTargetKind::Master;
            afs.targetRack = 0;
            afs.sendTrack = -1;
            bus.replaceProject(std::move(proj));
        }

        auto rt = domain::scenes::resetTrack(bus.project(), 0, 0, true);
        REQUIRE(rt != nullptr);
        REQUIRE(bus.execute(std::move(rt)));
        CHECK(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Master);

        auto rs = domain::scenes::resetScene(bus.project(), 0);
        REQUIRE(rs != nullptr);
        REQUIRE(bus.execute(std::move(rs)));
        CHECK(bus.project().settings.afs.enabled);
        CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Master);
    }
}

TEST_CASE("audit-v1 P1-22: applyCommittedMuteLatch and randomizeSlices do not split an open RECORD undo group",
          "[domain][audit-v1][p1-22][undo]")
{
    edit::CommandBus bus;
    {
        auto proj = model::newProject();
        proj->scenes[0].tracks[0].type = model::TrackType::Sample;
        proj->scenes[0].tracks[0].slices.gridCount = 8;
        proj->scenes[0].patterns[0].cells[0][0] = fullCell();
        proj->scenes[0].patterns[0].cells[0][4] = fullCell();
        bus.replaceProject(std::move(proj));
    }

    domain::Performer perf{bus, nullptr};
    const std::size_t depthBefore = bus.history().undoDepth();

    // Open an active RECORD group (simulating live recording pass).
    bus.beginGroup("RECORD");
    REQUIRE(bus.inGroup());
    REQUIRE(perf.setStepTrigger(0, 0, 1, 2, true));
    REQUIRE(bus.undoLabel() == "RECORD");

    // 1. applyCommittedMuteLatch inside open RECORD group must NOT close or split it.
    std::array<std::uint16_t, base::kRacks> trackMasks{};
    trackMasks[0] = static_cast<std::uint16_t>(1u << 2);
    REQUIRE(perf.applyCommittedMuteLatch(static_cast<std::uint16_t>(1u << 0), trackMasks));
    CHECK(bus.inGroup());
    CHECK(bus.undoLabel() == "RECORD");
    CHECK(bus.project().scenes[0].bus.mute);
    CHECK(bus.project().scenes[0].tracks[2].mute);

    // 2. randomizeSlices inside open RECORD group must NOT close or split it.
    const int randomized = perf.randomizeSlices(0, 0, 0);
    CHECK(randomized == 2);
    CHECK(bus.inGroup());
    CHECK(bus.undoLabel() == "RECORD");
    CHECK(bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Slice) != nullptr);
    CHECK(bus.project().scenes[0].patterns[0].lock(4, 0, model::LockSlot::Slice) != nullptr);

    // Further recording edit still belongs to the same RECORD group.
    REQUIRE(perf.setStepTrigger(0, 0, 1, 6, true));
    bus.endGroup();

    CHECK_FALSE(bus.inGroup());
    CHECK(bus.history().undoDepth() == depthBefore + 1u);
    CHECK(bus.undoLabel() == "RECORD");

    // One undo reverts the entire recording pass cleanly.
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[0].patterns[0].cells[1][2].empty());
    CHECK(bus.project().scenes[0].patterns[0].cells[1][6].empty());
    CHECK_FALSE(bus.project().scenes[0].bus.mute);
    CHECK_FALSE(bus.project().scenes[0].tracks[2].mute);
    CHECK(bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Slice) == nullptr);
    CHECK(bus.project().scenes[0].patterns[0].lock(4, 0, model::LockSlot::Slice) == nullptr);

    // Outside an active group, each still creates its own single atomic undo group.
    REQUIRE(perf.applyCommittedMuteLatch(static_cast<std::uint16_t>(1u << 0), trackMasks));
    CHECK_FALSE(bus.inGroup());
    CHECK(bus.undoLabel() == "MUTE LATCH");
    CHECK(perf.randomizeSlices(0, 0, 0) == 2);
    CHECK_FALSE(bus.inGroup());
    CHECK(bus.undoLabel() == "RANDOMIZE SLICES");
}
