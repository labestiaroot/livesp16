// PR-B7A-R2 Pass 2 forensic app QA suite (app):
//   - ModelParamSource.{h,cpp}: PatternResolver per-scene masking, empty resolver, legacy const int* fallback, and
//     guard branches across setLock/lockOf/setLockMulti/lockModeOf/cycleLockMode.
//   - GuiHost.cpp:79-92: values() routes Global uiScene offline to pattern_ vs off-scene/scoped/online to
//     activePatternFor().
//   - FrameMixerAndTransport.cpp:413-441: midi.noteOn / midi.noteOff offline rejection, OOB track/note checks,
//     velocity clamping, and noteOff NoteKind::Off delivery through engine bridge.
//   - FrameSceneManager.cpp + EffectsMatrix.cpp:299-300 + EffectsSpectrum.cpp:86-141: deviceMatrixRack SSOT reset
//     on scene.focus / scene.selectGlobal / scene.delete, track.menu + device.openDefault -> rack 0, and direct
//     EffectsPart resolveMatrixTarget() / useDeviceTarget() branch matrix.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/views/track/EffectsInternal.h"

#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/notes/NoteEvent.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "model/Enums.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace
{
constexpr std::uint16_t guiScope(int scene, int track) noexcept
{
    return static_cast<std::uint16_t>(((scene & (base::kScenes - 1)) << 4) | (track & (base::kTracks - 1)));
}

void setTrackPatternQuiet(edit::CommandBus& bus, int scene, int track, int pat)
{
    auto p = std::make_unique<model::Project>(bus.project());
    p->scenes[static_cast<std::size_t>(scene)].trackPatterns[static_cast<std::size_t>(track)] =
        static_cast<std::uint8_t>(pat);
    bus.replaceProject(std::move(p));
}
} // namespace

TEST_CASE("b7a.r2.app: ModelParamSource PatternResolver resolves per-scene patterns, empty resolver, and fallback",
          "[b7a-r2][app][paramsource]")
{
    edit::CommandBus bus;
    app::ModelParamSource resolved{bus, [](int scene) -> int
                                   {
                                       if (scene == 0)
                                           return 1;
                                       if (scene == 3)
                                           return 5;
                                       if (scene == 12)
                                           return base::kPatterns + 11; // masks to 11
                                       return 0;
                                   }};

    const std::uint16_t s0t1 = guiScope(0, 1);
    const std::uint16_t s3t2 = guiScope(3, 2);
    const std::uint16_t s12t4 = guiScope(12, 4);

    // Single-step lock routing per scene.
    resolved.setLock("track.volume", s0t1, 1, 51.0f);
    resolved.setLock("track.volume", s3t2, 2, 77.0f);
    resolved.setLock("track.volume", s12t4, 3, 93.0f);

    float v = 0.0f;
    REQUIRE(resolved.lockOf("track.volume", s0t1, 1, v));
    CHECK(v == Catch::Approx(51.0f));
    REQUIRE(resolved.lockOf("track.volume", s3t2, 2, v));
    CHECK(v == Catch::Approx(77.0f));
    REQUIRE(resolved.lockOf("track.volume", s12t4, 3, v));
    CHECK(v == Catch::Approx(93.0f));

    CHECK(bus.project().scenes[0].patterns[1].lock(0, 1, model::LockSlot::Volume) != nullptr);
    CHECK(bus.project().scenes[0].patterns[0].lock(0, 1, model::LockSlot::Volume) == nullptr);
    CHECK(bus.project().scenes[3].patterns[5].lock(1, 2, model::LockSlot::Volume) != nullptr);
    CHECK(bus.project().scenes[12].patterns[11].lock(2, 4, model::LockSlot::Volume) != nullptr);

    // Multi-step lock and lockModeOf / cycleLockMode follow resolved pattern.
    const std::uint64_t mask = (std::uint64_t{1} << 4) | (std::uint64_t{1} << 5);
    REQUIRE(resolved.setLockMulti("track.volume", s3t2, mask, 64.0f));
    REQUIRE(resolved.lockOf("track.volume", s3t2, 5, v));
    CHECK(v == Catch::Approx(64.0f));
    REQUIRE(resolved.lockOf("track.volume", s3t2, 6, v));
    CHECK(v == Catch::Approx(64.0f));
    CHECK(resolved.lockModeOf("track.volume", s3t2, 5) == static_cast<std::uint8_t>(model::LockChange::Revert));
    std::uint8_t nextMode = 99u;
    REQUIRE(resolved.cycleLockMode("track.volume", s3t2, mask, false, &nextMode));
    CHECK(nextMode == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK(resolved.lockModeOf("track.volume", s3t2, 5) == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK(resolved.lockModeOf("track.volume", s3t2, 6) == static_cast<std::uint8_t>(model::LockChange::Hold));

    // Empty PatternResolver{} fails closed across all lock methods.
    app::ModelParamSource emptyResolver{bus, app::ModelParamSource::PatternResolver{}};
    CHECK_FALSE(emptyResolver.lockOf("track.volume", s0t1, 1, v));
    emptyResolver.setLock("track.volume", s0t1, 1, 12.0f);
    CHECK_FALSE(emptyResolver.setLockMulti("track.volume", s0t1, std::uint64_t{1} << 0, 12.0f));
    CHECK(emptyResolver.lockModeOf("track.volume", s0t1, 1) == 0u);
    CHECK_FALSE(emptyResolver.cycleLockMode("track.volume", s0t1, std::uint64_t{1} << 0, false, &nextMode));

    // Non-track / invalid step guards.
    CHECK_FALSE(resolved.lockOf("track.volume", s0t1, 0, v));
    CHECK_FALSE(resolved.lockOf("track.volume", s0t1, base::kStepsPerPattern + 1, v));
    CHECK_FALSE(resolved.lockOf("master.volume", 0, 1, v));
    resolved.setLock("track.volume", s0t1, 0, 20.0f);
    resolved.setLock("master.volume", 0, 1, 20.0f);
    CHECK_FALSE(resolved.setLockMulti("master.volume", 0, std::uint64_t{1}, 20.0f));

    // Legacy const int* constructor fallback continues working.
    int legacyPattern = 2;
    app::ModelParamSource legacy{bus, &legacyPattern};
    legacy.setLock("track.volume", s0t1, 4, 44.0f);
    REQUIRE(legacy.lockOf("track.volume", s0t1, 4, v));
    CHECK(v == Catch::Approx(44.0f));
    CHECK(bus.project().scenes[0].patterns[2].lock(3, 1, model::LockSlot::Volume) != nullptr);
}

TEST_CASE("b7a.r2.app: GuiHost values() resolves pattern_ vs activePatternFor() offline and online",
          "[b7a-r2][app][guihost]")
{
    SECTION("offline Global uiScene uses pattern_ while other scene or Track scope uses activePatternFor()")
    {
        edit::CommandBus bus;
        setTrackPatternQuiet(bus, 0, 0, 2);
        setTrackPatternQuiet(bus, 1, 0, 3);
        app::GuiHost gui{bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
        gui.shell().state().scene = 1; // uiScene = 0
        gui.shell().selectTrack(1);    // track 0

        const std::uint16_t s0t0 = guiScope(0, 0);
        const std::uint16_t s1t0 = guiScope(1, 0);
        gui.shell().values().setLock("track.volume", s0t0, 1, 33.0f);
        CHECK(bus.project().scenes[0].patterns[0].lock(0, 0, model::LockSlot::Volume) != nullptr);
        CHECK(bus.project().scenes[0].patterns[2].lock(0, 0, model::LockSlot::Volume) == nullptr);

        // sc != uiScene offline -> activePatternFor(1, 0) = 3.
        gui.shell().values().setLock("track.volume", s1t0, 1, 45.0f);
        CHECK(bus.project().scenes[1].patterns[3].lock(0, 0, model::LockSlot::Volume) != nullptr);
        CHECK(bus.project().scenes[1].patterns[0].lock(0, 0, model::LockSlot::Volume) == nullptr);

        // Track scope on uiScene offline -> activePatternFor(0, 0) = 2.
        {
            auto p = std::make_unique<model::Project>(bus.project());
            p->settings.patternScope = model::PatternScope::Track;
            bus.replaceProject(std::move(p));
        }
        gui.shell().values().setLock("track.volume", s0t0, 2, 66.0f);
        CHECK(bus.project().scenes[0].patterns[2].lock(1, 0, model::LockSlot::Volume) != nullptr);
    }

    SECTION("online GuiHost always resolves via performer activePatternFor()")
    {
        edit::CommandBus bus;
        app::EngineHost engine(2, 2, 44100.0);
        app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
        gui.shell().state().scene = 1;
        gui.shell().selectTrack(1);

        const std::uint16_t s0t0 = guiScope(0, 0);
        gui.shell().values().setLock("track.volume", s0t0, 1, 82.0f);
        float v = 0.0f;
        REQUIRE(gui.shell().values().lockOf("track.volume", s0t0, 1, v));
        CHECK(v == Catch::Approx(82.0f));
    }
}

TEST_CASE("b7a.r2.app: midi.noteOn and midi.noteOff validate bounds, clamp velocity, and deliver to engine bridge",
          "[b7a-r2][app][midi]")
{
    SECTION("offline rejects both commands")
    {
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
        CHECK_FALSE(gui.router().command({"midi.noteOn", 0, 60, 100}));
        CHECK_FALSE(gui.router().command({"midi.noteOff", 0, 60, 0}));
    }

    SECTION("online bounds, velocity clamping, and noteOff delivery")
    {
        edit::CommandBus bus;
        app::EngineHost engine(2, 2, 44100.0);
        app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};

        CHECK_FALSE(gui.router().command({"midi.noteOn", -1, 60, 90}));
        CHECK_FALSE(gui.router().command({"midi.noteOn", base::kTracks, 60, 90}));
        CHECK_FALSE(gui.router().command({"midi.noteOn", 0, -1, 90}));
        CHECK_FALSE(gui.router().command({"midi.noteOn", 0, 128, 90}));
        CHECK_FALSE(gui.router().command({"midi.noteOff", -1, 60, 0}));
        CHECK_FALSE(gui.router().command({"midi.noteOff", base::kTracks, 60, 0}));
        CHECK_FALSE(gui.router().command({"midi.noteOff", 0, -1, 0}));
        CHECK_FALSE(gui.router().command({"midi.noteOff", 0, 128, 0}));

        REQUIRE(gui.router().command({"midi.noteOn", 1, 60, 0}));    // -> 100
        REQUIRE(gui.router().command({"midi.noteOn", 2, 62, -10}));  // -> 100
        REQUIRE(gui.router().command({"midi.noteOn", 3, 64, 250}));  // -> 127
        REQUIRE(gui.router().command({"midi.noteOn", 4, 65, 95}));   // -> 95
        REQUIRE(gui.router().command({"midi.noteOff", 4, 65, 127})); // -> Off, vel 0

        engine.bridge().drain(engine.engine());
        const auto events = engine.engine().router().pendingEvents();
        REQUIRE(events.size() == 5u);

        CHECK(events[0].track == 1);
        CHECK(events[0].key == 60);
        CHECK(events[0].velocity == 100);
        CHECK(events[0].kind == engine::notes::NoteKind::On);

        CHECK(events[1].track == 2);
        CHECK(events[1].key == 62);
        CHECK(events[1].velocity == 100);
        CHECK(events[1].kind == engine::notes::NoteKind::On);

        CHECK(events[2].track == 3);
        CHECK(events[2].key == 64);
        CHECK(events[2].velocity == 127);
        CHECK(events[2].kind == engine::notes::NoteKind::On);

        CHECK(events[3].track == 4);
        CHECK(events[3].key == 65);
        CHECK(events[3].velocity == 95);
        CHECK(events[3].kind == engine::notes::NoteKind::On);

        CHECK(events[4].track == 4);
        CHECK(events[4].key == 65);
        CHECK(events[4].velocity == 0);
        CHECK(events[4].kind == engine::notes::NoteKind::Off);
    }
}

TEST_CASE("b7a.r2.app: deviceMatrixRack SSOT reset paths, device.openDefault, and EffectsPart direct matrix",
          "[b7a-r2][app][device][ssot]")
{
    SECTION("scene.focus, scene.selectGlobal, scene.delete, and track.menu + device.openDefault")
    {
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
        auto& st = gui.shell().state();

        // scene.focus(2) clears pinned rack 5.
        REQUIRE(gui.router().command({"device.matrix.setRack", 5, 0, 0}));
        REQUIRE(st.deviceMatrixRack == 5);
        REQUIRE(gui.router().command({"scene.focus", 2, 0, 0}));
        CHECK(st.focusedScene == 2);
        CHECK(st.previewRack == -1);
        CHECK(st.deviceMatrixRack == -1);

        // scene.focus(-1, 3) updates previewRack and clears deviceMatrixRack.
        REQUIRE(gui.router().command({"device.matrix.setRack", 5, 0, 0}));
        REQUIRE(gui.router().command({"scene.focus", -1, 3, 0}));
        CHECK(st.focusedScene == -1);
        CHECK(st.previewRack == 3);
        CHECK(st.deviceMatrixRack == -1);

        // scene.focus(-1, -1) preserves existing previewRack while clearing deviceMatrixRack.
        REQUIRE(gui.router().command({"device.matrix.setRack", 5, 0, 0}));
        REQUIRE(gui.router().command({"scene.focus", -1, -1, 0}));
        CHECK(st.focusedScene == -1);
        CHECK(st.previewRack == 3);
        CHECK(st.deviceMatrixRack == -1);

        // scene.selectGlobal(4) sets previewRack = 4 and clears focusedScene + deviceMatrixRack.
        REQUIRE(gui.router().command({"device.matrix.setRack", 5, 0, 0}));
        REQUIRE(gui.router().command({"scene.selectGlobal", 4, 0, 0}));
        CHECK(st.focusedScene == -1);
        CHECK(st.previewRack == 4);
        CHECK(st.deviceMatrixRack == -1);

        // scene.delete(2) keeps pinned rack 5; scene.delete(5) resets it to -1 (mutate scenes so resetScene applies).
        {
            auto p = std::make_unique<model::Project>(bus.project());
            p->scenes[2].tracks[0].volume = 55;
            p->scenes[5].tracks[0].volume = 44;
            bus.replaceProject(std::move(p));
        }
        REQUIRE(gui.router().command({"device.matrix.setRack", 5, 0, 0}));
        REQUIRE(gui.router().command({"scene.delete", 2, 0, 0}));
        CHECK(bus.project().scenes[2].tracks[0].volume == model::Track{}.volume);
        CHECK(st.deviceMatrixRack == 5);
        REQUIRE(gui.router().command({"scene.delete", 5, 0, 0}));
        CHECK(bus.project().scenes[5].tracks[0].volume == model::Track{}.volume);
        CHECK(st.deviceMatrixRack == -1);

        // track.menu + device.openDefault -> device.fx FxDeviceSlot->rack == 0 (not stale 5).
        REQUIRE(gui.router().command({"scene.focus", 0, 0, 0}));
        REQUIRE(gui.router().command({"device.matrix.setRack", 5, 0, 0}));
        REQUIRE(gui.shell().open("track.menu"));
        REQUIRE(gui.router().command({"device.openDefault", 0, 0, 0}));
        CHECK(st.deviceMatrixRack == -1);
        REQUIRE(gui.shell().open("device.fx"));
        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->rack == 0);
    }

    SECTION("EffectsPart resolveMatrixTarget and useDeviceTarget direct branch coverage")
    {
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
        app::AppContext ctx{};
        ctx.bus = &bus;
        ctx.host = &gui.shell();
        app::track::Shared sh{ctx};
        app::track::EffectsPart part{sh};

        gui.shell().state().focusedScene = 0;
        gui.shell().state().deviceMatrixRack = 5;

        int outRack = -1;
        domain::ChainAddress outAddr{};
        const int trackScope = static_cast<int>(gui::screens::DeviceScope::Track);

        // track.menu: useDeviceTarget() == false -> resolveMatrixTarget uses sh.scene() (0), not pinned 5.
        REQUIRE(gui.shell().open("track.menu"));
        CHECK_FALSE(part.useDeviceTarget());
        REQUIRE(part.resolveMatrixTarget(trackScope, 2, 0, outRack, outAddr));
        CHECK(outRack == 0);
        CHECK(outAddr.target == domain::ChainTarget::Track);
        CHECK(outAddr.busIndex == 2);
        CHECK(outAddr.unitIndex == 0);

        // device.matrix: useDeviceTarget() == true -> uses pinned rack 5.
        REQUIRE(gui.shell().open("device.matrix"));
        CHECK(part.useDeviceTarget());
        REQUIRE(part.resolveMatrixTarget(trackScope, 2, 0, outRack, outAddr));
        CHECK(outRack == 5);

        // device.fx: useDeviceTarget() == true -> uses pinned rack 5.
        REQUIRE(gui.shell().open("device.fx"));
        CHECK(part.useDeviceTarget());
        REQUIRE(part.resolveMatrixTarget(trackScope, 2, 0, outRack, outAddr));
        CHECK(outRack == 5);

        // useDeviceTarget() on device.fx with empty caller does not overwrite pinned rack for Track scope.
        REQUIRE(part.useDeviceTarget(gui::screens::DeviceScope::Track, 9, 1, 0, {}));
        CHECK(gui.shell().state().deviceMatrixRack == 5);
        CHECK(part.deviceCaller == "device.fx");

        // useDeviceTarget() with explicit "device.matrix" caller pins rack.
        REQUIRE(part.useDeviceTarget(gui::screens::DeviceScope::Track, 7, 1, 0, "device.matrix"));
        CHECK(gui.shell().state().deviceMatrixRack == 7);
        CHECK(part.deviceCaller == "device.matrix");

        // useDeviceTarget() on device.matrix with empty caller resolves caller and pins rack.
        REQUIRE(gui.shell().open("device.matrix"));
        REQUIRE(part.useDeviceTarget(gui::screens::DeviceScope::Track, 4, 2, 1, {}));
        CHECK(gui.shell().state().deviceMatrixRack == 4);
        CHECK(part.deviceCaller == "device.matrix");

        // useDeviceTarget() on track.menu with empty caller + Scene scope pins rack to bus.
        REQUIRE(gui.shell().open("track.menu"));
        REQUIRE(part.useDeviceTarget(gui::screens::DeviceScope::Scene, 1, 6, 0, {}));
        CHECK(gui.shell().state().deviceMatrixRack == 6);

        // OOB rejections.
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Track, -1, 0, 0));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Track, base::kRacks, 0, 0));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Track, 0, -1, 0));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Track, 0, base::kTracks, 0));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Track, 0, 0, base::kTrackChainMax));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Scene, 0, base::kRacks, 0));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Scene, 0, 0, base::kRackChainMax));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::SendA, 0, 0, base::kSendChainMax));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::SendB, 0, 0, base::kSendChainMax));
        CHECK_FALSE(part.useDeviceTarget(gui::screens::DeviceScope::Master, 0, 0, base::kMasterChainMax));
        CHECK_FALSE(part.resolveMatrixTarget(trackScope, -1, 0, outRack, outAddr));
        CHECK_FALSE(part.resolveMatrixTarget(trackScope, base::kTracks, 0, outRack, outAddr));
        CHECK_FALSE(part.resolveMatrixTarget(trackScope, 0, base::kTrackChainMax, outRack, outAddr));

        // Null host branch: useDeviceTarget() == true and resolveMatrixTarget uses sh.scene().
        app::AppContext nullCtx{};
        nullCtx.bus = &bus;
        nullCtx.host = nullptr;
        app::track::Shared nullSh{nullCtx};
        app::track::EffectsPart nullPart{nullSh};
        CHECK(nullPart.useDeviceTarget());
        REQUIRE(nullPart.resolveMatrixTarget(trackScope, 1, 0, outRack, outAddr));
        CHECK(outRack == nullSh.scene());
        CHECK(nullPart.useDeviceTarget(gui::screens::DeviceScope::Scene, 0, 3, 0, {}));
    }
}
