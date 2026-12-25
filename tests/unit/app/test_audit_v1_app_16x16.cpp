// Wave 2B Audit v1 Regression Suite — App 16x16 & Device Routing Hardening (app::app — tests_app):
//   - P1-18: ModelParamSource::setLock and setLockMulti preserve existing LATCH (Hold) / RING (Ring) LockChange
//            mode when editing locked parameter values.
//   - P1-23 & P2-31: SequencePart and MotionPart use per-track editPatternFor consistently across fill() and edit
//            commands, and SequencePart::fill() computes own-grid TrackLength playhead when grid.isOwn.
//   - P1-24: DeviceMatrixBody TRACKS tab displays non-active deviceMatrixRack track metadata and dispatches
//            rack-aware track.toggleMuteInRack / track.toggleSoloInRack targeting the displayed rack, not
//            activeScene().
//   - P2-25: device.openSlot rejects global slot indices while device.openGlobalSlot opens global slots 0..4
//            (Track 1 FX1..3, Track 2 FX1..2) cleanly without colliding with DeviceScope.
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/SurfaceHost.h"

#include "base/Limits.h"
#include "domain/ModelSlots.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/bridge/EngineBridge.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "model/Enums.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cmath>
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

std::string atlasDir()
{
    return std::string(APP_SOURCE_DIR) + "/resources/atlas";
}

hal::ControlEvent makeTouch(std::int16_t phase, float cx, float cy) noexcept
{
    hal::ControlEvent e{};
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = phase;
    e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
    return e;
}

bool drawListContainsText(const gui::DrawList& dl, std::string_view needle) noexcept
{
    for (const auto& cmd : dl.commands())
    {
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    }
    return false;
}
} // namespace

TEST_CASE("audit-v1 P1-18: ModelParamSource::setLock and setLockMulti preserve LATCH/RING LockChange mode",
          "[app][audit-v1][p1-18][paramsource][lockmode]")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src{bus, &pattern};
    const std::uint16_t scope = guiScope(0, 1);

    // Seed Step 1 with LATCH (Hold) and Step 2 with RING (Ring).
    {
        const edit::StepAt at1{base::SceneIndex{0}, base::PatternIndex{0}, base::TrackIndex{1}, 0};
        const edit::StepAt at2{base::SceneIndex{0}, base::PatternIndex{0}, base::TrackIndex{1}, 1};
        REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(
            at1, model::LockSlot::Volume, edit::SetStepLock::Lock{50.0, model::LockChange::Hold}, edit::Coalesce::No)));
        REQUIRE(bus.execute(std::make_unique<edit::SetStepLock>(
            at2, model::LockSlot::Volume, edit::SetStepLock::Lock{70.0, model::LockChange::Ring}, edit::Coalesce::No)));
    }

    // 1. Single-step setLock must update values while preserving Hold and Ring modes.
    src.setLock("track.volume", scope, 1, 88.0f);
    src.setLock("track.volume", scope, 2, 92.0f);

    float v1 = 0.0f, v2 = 0.0f;
    REQUIRE(src.lockOf("track.volume", scope, 1, v1));
    REQUIRE(src.lockOf("track.volume", scope, 2, v2));
    CHECK(v1 == Catch::Approx(88.0f));
    CHECK(v2 == Catch::Approx(92.0f));
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK(src.lockModeOf("track.volume", scope, 2) == static_cast<std::uint8_t>(model::LockChange::Ring));

    // 2. Multi-step setLockMulti across Step 1 (Hold), Step 2 (Ring), and Step 3 (new -> Revert).
    const std::uint64_t mask = (std::uint64_t{1} << 0) | (std::uint64_t{1} << 1) | (std::uint64_t{1} << 2);
    REQUIRE(src.setLockMulti("track.volume", scope, mask, 63.0f));

    float v3 = 0.0f;
    REQUIRE(src.lockOf("track.volume", scope, 1, v1));
    REQUIRE(src.lockOf("track.volume", scope, 2, v2));
    REQUIRE(src.lockOf("track.volume", scope, 3, v3));
    CHECK(v1 == Catch::Approx(63.0f));
    CHECK(v2 == Catch::Approx(63.0f));
    CHECK(v3 == Catch::Approx(63.0f));
    CHECK(src.lockModeOf("track.volume", scope, 1) == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK(src.lockModeOf("track.volume", scope, 2) == static_cast<std::uint8_t>(model::LockChange::Ring));
    CHECK(src.lockModeOf("track.volume", scope, 3) == static_cast<std::uint8_t>(model::LockChange::Revert));
}

TEST_CASE("audit-v1 P1-23 & P2-31: SequencePart & MotionPart per-track editPatternFor and own-grid playhead",
          "[app][audit-v1][p1-23][p2-31][sequence][motion]")
{
    edit::CommandBus bus;
    {
        auto p = model::newProject();
        auto& sc = p->scenes[0];
        sc.trackPatterns[1] = 3; // Track 1 (1-based Track 2) runs Pattern 3 independently of global Pattern 0.

        // Pattern 0 (global default): length 16, Track 1 trigger at step 0 + offset +5 + Volume lock.
        auto& pat0 = sc.patterns[0];
        pat0.length = 16;
        pat0.cells[1][0].trig = model::Trig::Full;
        pat0.cells[1][0].velocity = 120;
        pat0.cells[1][0].offset = 5;
        pat0.setLock({0, 1, model::LockSlot::Volume, 50.0, model::LockChange::Revert});

        // Pattern 3 (Track 1's own active pattern): length 32, Track 1 trigger at step 2 + offset -7 + Pan lock +
        // independent own-grid TrackLoop (start=2, len=6, rate=Div8 => stepPpq=0.5, periodPpq=3.0).
        auto& pat3 = sc.patterns[3];
        pat3.length = 32;
        pat3.cells[1][2].trig = model::Trig::Full;
        pat3.cells[1][2].velocity = 110;
        pat3.cells[1][2].offset = -7;
        pat3.setLock({2, 1, model::LockSlot::Pan, -30.0, model::LockChange::Revert});
        pat3.trackLoops.start[1] = 2;
        pat3.trackLoops.length[1] = 6;
        pat3.trackLoops.rate[1] = model::TrackRate::Div8;

        bus.replaceProject(std::move(p));
    }

    app::GuiHost gui{bus, nullptr, atlasDir()};
    gui.shell().state().focusedScene = 0;
    gui.shell().state().scene = 1;
    gui.shell().state().pattern = 1; // global pattern 0
    gui.shell().state().patternScope = static_cast<int>(model::PatternScope::Track);
    gui.shell().selectTrack(2); // 0-based track 1

    REQUIRE(gui.surface().router().steps().editPatternFor(0, 1) == 3);
    REQUIRE(gui.surface().performer().currentPattern() == 0);

    // P1-23 (SequencePart::fill): reads Track 1's Pattern 3, not Pattern 0.
    const auto* sv = static_cast<const gui::screens::SequenceView*>(gui.router().view("sequence"));
    REQUIRE(sv != nullptr);
    CHECK(sv->length == 32);
    CHECK(sv->cells[0].kind == gui::StepKind::Empty);
    CHECK(sv->cells[2].kind == gui::StepKind::Full);
    CHECK(sv->cells[2].offset24 == -7);
    CHECK(sv->trackLoopStart == 2);
    CHECK(sv->trackLoopLen == 6);

    // P2-31 (SequencePart::fill own-grid playhead when grid.isOwn):
    // Track 1 loop is start=2, len=6, rate=Div8 (stepPpq=0.5, periodPpq=3.0).
    // With origin=1.0 and heardPpq=2.25 => relPpq=1.25 => step offset 2 + frac 0.5 => ownStep=4 => playStep=5.
    engine::UiFeed feed{};
    feed.playing = true;
    feed.scene = 0;
    feed.pattern = 0; // global pattern is 0 while track 1 activePatternFor == 3
    feed.ppq = 2.25;
    feed.heardPpq = 2.25;
    feed.focusedTrackOriginPpq = 1.0;
    gui.context().frameFeed = &feed;

    sv = static_cast<const gui::screens::SequenceView*>(gui.router().view("sequence"));
    REQUIRE(sv != nullptr);
    CHECK(sv->playStep == 5);
    CHECK(sv->playFraction == Catch::Approx(0.5f).margin(1e-4f));

    // Wrapping past one 3.0-PPQ own-grid period (relPpq = 3.0 -> cycle 1, step offset 0 -> ownStep = 2 -> playStep =
    // 3).
    feed.ppq = 4.0;
    feed.heardPpq = 4.0;
    sv = static_cast<const gui::screens::SequenceView*>(gui.router().view("sequence"));
    REQUIRE(sv != nullptr);
    CHECK(sv->playStep == 3);
    CHECK(sv->playFraction == Catch::Approx(0.0f).margin(1e-4f));
    gui.context().frameFeed = nullptr;

    // P1-23 (SequencePart edit commands target Pattern 3, leaving Pattern 0 untouched).
    REQUIRE(gui.router().command({"seq.quantize", 1, 0, static_cast<int>(1u << 2)}));
    CHECK(bus.project().scenes[0].patterns[3].cells[1][2].offset == 0);
    CHECK(bus.project().scenes[0].patterns[0].cells[1][0].offset == 5);

    REQUIRE(gui.router().command({"seq.shift", 1, 0, 1}));
    CHECK(bus.project().scenes[0].patterns[3].cells[1][2].empty());
    CHECK(bus.project().scenes[0].patterns[3].cells[1][3].trig == model::Trig::Full);
    CHECK(bus.project().scenes[0].patterns[0].cells[1][0].trig == model::Trig::Full);

    REQUIRE(gui.router().command({"seq.setStepProb", 1, 3, 45}));
    CHECK(bus.project().scenes[0].patterns[3].stepExtras.effectiveProb(3, 1) == 45);
    CHECK(bus.project().scenes[0].patterns[0].stepExtras.effectiveProb(3, 1) == 100);

    // P1-23 (MotionPart::fill and edit commands target Pattern 3, leaving Pattern 0 untouched).
    const auto* mv = static_cast<const gui::screens::MotionView*>(gui.router().view("motion"));
    REQUIRE(mv != nullptr);
    CHECK(mv->length == 32);
    const std::uint64_t panBit = std::uint64_t{1} << static_cast<int>(model::LockSlot::Pan);
    const std::uint64_t volBit = std::uint64_t{1} << static_cast<int>(model::LockSlot::Volume);
    CHECK((mv->lanes & panBit) != 0u);
    CHECK((mv->lanes & volBit) == 0u);

    // Pan lock shifted from step 2 -> step 3 during seq.shift; clearing it on MotionPart mutates Pattern 3 only.
    REQUIRE(gui.router().command({"motion.clearStep", 1, static_cast<int>(model::LockSlot::Pan), 3}));
    CHECK(bus.project().scenes[0].patterns[3].lock(3, 1, model::LockSlot::Pan) == nullptr);
    CHECK(bus.project().scenes[0].patterns[0].lock(0, 1, model::LockSlot::Volume) != nullptr);
}

TEST_CASE(
    "audit-v1 P1-24: DeviceMatrixBody TRACKS tab displays non-active deviceMatrixRack and dispatches rack mute/solo",
    "[app][audit-v1][p1-24][deviceMatrix]")
{
    edit::CommandBus bus;
    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].name = "R0_KICK";
        p->scenes[0].tracks[0].mute = false;
        p->scenes[0].tracks[0].solo = false;

        p->scenes[3].tracks[0].name = "R3_BASS";
        p->scenes[3].tracks[0].mute = true;
        p->scenes[3].tracks[0].solo = false;
        p->scenes[3].tracks[0].insertFx[0].type = model::EffectType::StudioEq;

        p->scenes[3].tracks[1].name = "R3_LEAD";
        p->scenes[3].tracks[1].mute = false;
        p->scenes[3].tracks[1].solo = true;
        bus.replaceProject(std::move(p));
    }

    app::GuiHost gui{bus, nullptr, atlasDir()};
    REQUIRE(gui.shell().state().activeScene() == 0);
    REQUIRE(gui.shell().open("device.matrix"));
    REQUIRE(gui.router().command({"device.matrix.setRack", 3, 0, 0}));
    REQUIRE(gui.shell().state().deviceMatrixRack == 3);
    REQUIRE(gui.shell().state().activeScene() == 0);

    // View model reports Rack 3's track metadata, not activeScene() (Rack 0).
    const auto* mv = static_cast<const gui::screens::DeviceMatrixView*>(gui.router().view("device.matrix"));
    REQUIRE(mv != nullptr);
    CHECK(mv->hasRackTrackInfo);
    CHECK(mv->selectedRack == 3);
    CHECK(mv->trackOutputs[0].name.view() == "R3_BASS");
    CHECK(mv->trackOutputs[0].muted);
    CHECK_FALSE(mv->trackOutputs[0].soloed);
    CHECK(mv->trackOutputs[1].name.view() == "R3_LEAD");
    CHECK(mv->trackOutputs[1].soloed);

    // Rendered TRACKS tab draws Rack 3's track names, not Rack 0's.
    gui::DrawList dl;
    double nowMs = 1000.0;
    gui.shell().frame(dl, nowMs);
    CHECK(drawListContainsText(dl, "R3_BASS"));
    CHECK(drawListContainsText(dl, "R3_LEAD"));
    CHECK_FALSE(drawListContainsText(dl, "R0_KICK"));

    // Clean tap on row 0 in PadMuteView::Mute dispatches track.toggleMuteInRack targeting Rack 3 (not Rack 0).
    gui.shell().state().padMuteView = gui::UiState::PadMuteView::Mute;
    gui.shell().dispatch(makeTouch(gui::touch::kDown, 100.0f, 228.0f), nowMs += 10.0);
    gui.shell().dispatch(makeTouch(gui::touch::kUp, 100.0f, 228.0f), nowMs += 10.0);
    CHECK_FALSE(bus.project().scenes[3].tracks[0].mute);
    CHECK_FALSE(bus.project().scenes[0].tracks[0].mute);

    // Clean tap on row 0 in PadMuteView::Solo dispatches track.toggleSoloInRack targeting Rack 3 (not Rack 0).
    gui.shell().state().padMuteView = gui::UiState::PadMuteView::Solo;
    gui.shell().dispatch(makeTouch(gui::touch::kDown, 100.0f, 228.0f), nowMs += 10.0);
    gui.shell().dispatch(makeTouch(gui::touch::kUp, 100.0f, 228.0f), nowMs += 10.0);
    CHECK(bus.project().scenes[3].tracks[0].solo);
    CHECK_FALSE(bus.project().scenes[0].tracks[0].solo);
}

TEST_CASE("audit-v1 P2-25: device.openSlot rejects global slots; device.openGlobalSlot opens global slots 0..4 cleanly",
          "[app][audit-v1][p2-25][device][fx]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, atlasDir()};

    // device.openSlot strictly expects DeviceScope (0..4) + unitIndex and rejects global slot indices >= 5 or < 0.
    CHECK_FALSE(gui.router().command({"device.openSlot", -1, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.openSlot", 5, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.openSlot", domain::kRackChainBase, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.openSlot", domain::kSendAChainBase, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.openSlot", domain::kMasterChainBase, 0, 0}));

    // device.openSlot with scope=0 opens DeviceScope::Master (NOT Track 1 FX1 global slot 0).
    REQUIRE(gui.router().command({"device.openSlot", static_cast<int>(gui::screens::DeviceScope::Master), 0, 0}));
    CHECK(gui.shell().current().id == "device.fx");
    {
        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::Master));
        CHECK(dv->globalSlot == domain::kMasterChainBase);
    }

    // device.openGlobalSlot rejects out-of-range global slots.
    CHECK_FALSE(gui.router().command({"device.openGlobalSlot", -1, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.openGlobalSlot", domain::kTotalLogicalFxSlots, 0, 0}));

    // device.openGlobalSlot opens global slots 0..4 (Track 1 FX1..3, Track 2 FX1..2) without colliding with
    // DeviceScope.
    for (int slot = 0; slot <= 4; ++slot)
    {
        CAPTURE(slot);
        REQUIRE(gui.router().command({"device.openGlobalSlot", slot, 0, 0}));
        CHECK(gui.shell().current().id == "device.fx");
        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(dv->bus == slot / base::kTrackChainMax);
        CHECK(dv->unit == slot % base::kTrackChainMax);
        CHECK(dv->globalSlot == slot);
    }

    // Verify Rack, SendA, SendB, and Master global slots also decode cleanly via device.openGlobalSlot.
    REQUIRE(gui.router().command({"device.openGlobalSlot", domain::kRackChainBase + 4, 0, 0}));
    {
        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::Scene));
        CHECK(dv->rack == 1);
        CHECK(dv->unit == 1);
        CHECK(dv->globalSlot == domain::kRackChainBase + 4);
    }

    REQUIRE(gui.router().command({"device.openGlobalSlot", domain::kSendBChainBase + 1, 0, 0}));
    {
        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::SendB));
        CHECK(dv->unit == 1);
        CHECK(dv->globalSlot == domain::kSendBChainBase + 1);
    }

    REQUIRE(gui.router().command({"device.openGlobalSlot", domain::kMasterChainBase + 2, 0, 0}));
    {
        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::Master));
        CHECK(dv->unit == 2);
        CHECK(dv->globalSlot == domain::kMasterChainBase + 2);
    }
}
