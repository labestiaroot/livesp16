// PR-B4B forensic tests:
//   1. SystemArea::systemInfoView() ("system.info" / viewmodel::kSystemInfoView)
//   2. Engine::publishFeed() telemetry (activeChains, activeVoices, dspLoad) -> SystemInfoTelemetry::dspLoadPct
//   3. FrameArea "mixer.clearMuteSolo" atomic clearing, Undo/Redo, toast, and clean no-op
//   4. EffectsPart::openDeviceSlot() -> unified "device.fx" across all 5 scopes (Track, Scene/Rack, SendA, SendB,
//   Master)
//   5. SurfaceHost::Destination::SceneManager -> "home"
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/UiState.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "hal/Controls.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace
{
class RecordingHost final : public gui::ScreenHost
{
public:
    explicit RecordingHost(gui::ParamSource& s) : source_(s) {}
    bool open(std::string_view id) override
    {
        opened.emplace_back(id);
        page_.id = opened.back();
        return true;
    }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand& c) override
    {
        commands.push_back(c);
        return false;
    }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return source_; }
    const gui::ScreenSpec& current() const override { return page_; }

    gui::UiState ui{};
    std::vector<std::string> opened;
    std::vector<std::string> toasts;
    std::vector<gui::UiCommand> commands;

private:
    gui::ParamSource& source_;
    gui::EngineFeeds feeds_;
    gui::ScreenSpec page_{};
};

void pumpEngine(app::EngineHost& host, int blocks)
{
    std::vector<std::vector<float>> outs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        outPtrs[static_cast<std::size_t>(c)] = outs[static_cast<std::size_t>(c)].data();
    std::vector<float> silence(engine::kBlockFrames, 0.0f);
    std::array<const float*, engine::Engine::kInputs> inPtrs{};
    for (auto& p : inPtrs)
        p = silence.data();

    engine::AudioIO io{};
    io.in = inPtrs.data();
    io.numIn = engine::Engine::kInputs;
    io.out = outPtrs.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;

    for (int i = 0; i < blocks; ++i)
    {
        {
            base::rt::ScopedRealtimeThread rt;
            host.engine().process(io);
        }
        host.collect();
    }
}
} // namespace

TEST_CASE("PR-B4B: SystemArea system.info view defaults cleanly without engine or platform", "[app][system][b4b][info]")
{
    STATIC_REQUIRE(viewmodel::kSystemInfoView == "system.info");

    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    app::registerSystemArea(router, ctx);

    const auto* raw = router.view(viewmodel::kSystemInfoView);
    REQUIRE(raw != nullptr);
    const auto* info = static_cast<const viewmodel::SystemInfoTelemetry*>(raw);
    CHECK(info->activeVoices == 0);
    CHECK(info->maxVoices == static_cast<std::uint16_t>(base::kGlobalVoices));
    CHECK(info->activeChains == 0);
    CHECK(info->maxChains == static_cast<std::uint16_t>(base::kMaxActiveTrackChains));
    CHECK(info->dspLoadPct == 0.0f);
    CHECK(info->internalFreeBytes == 0);
    CHECK(info->internalTotalBytes == 0);
    CHECK_FALSE(info->usbMounted);
    CHECK(info->usbFreeBytes == 0);
    CHECK(info->usbTotalBytes == 0);
#if defined(__linux__)
    CHECK(info->ramTotalBytes > 0);
    CHECK(info->ramFreeBytes <= info->ramTotalBytes);
#endif
}

TEST_CASE("PR-B4B: Engine publishFeed and system.info report real activeChains, activeVoices and dspLoadPct",
          "[app][engine][system][b4b][telemetry]")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / "b4b-system-info";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);

    auto created = hal::createPlatform({{"data_root", (dir / "root").string()}});
    REQUIRE(created.ok());
    auto platform = std::move(created.value());

    app::EngineHost engineHost{2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&engineHost](const edit::ChangeSet& cs, const model::Project& p)
                     { engineHost.sync().apply(cs, p); });

    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.engine = &engineHost;
    ctx.platform = platform.get();
    app::UiRouter router;
    app::registerSystemArea(router, ctx);

    // Baseline: empty project has 0 allocated track FX chains and 0 active voices.
    engineHost.sync().installProject(bus.project());
    pumpEngine(engineHost, 4);
    auto feed = engineHost.feed();
    CHECK(feed.activeChains == 0);
    CHECK(feed.activeVoices == 0);

    const auto* info0 = static_cast<const viewmodel::SystemInfoTelemetry*>(router.view("system.info"));
    REQUIRE(info0 != nullptr);
    CHECK(info0->activeChains == 0);
    CHECK(info0->activeVoices == 0);
    CHECK(std::isfinite(info0->dspLoadPct));
    CHECK(info0->dspLoadPct >= 0.0f);
    CHECK(info0->internalTotalBytes > 0);
    CHECK(info0->internalFreeBytes <= info0->internalTotalBytes);

    // Mount Chorus on two distinct Track FX chains -> feed.activeChains & system.info reflect 2.
    auto pWithFx = model::newProject();
    pWithFx->scenes[0].tracks[0].insertFx[0].type = model::EffectType::Chorus;
    pWithFx->scenes[0].tracks[2].insertFx[0].type = model::EffectType::Chorus;
    bus.replaceProject(std::move(pWithFx));
    pumpEngine(engineHost, 8);

    feed = engineHost.feed();
    const auto expectedChains = static_cast<std::uint16_t>(engineHost.engine().fx().allocatedChainCount());
    const auto expectedVoices = static_cast<std::uint16_t>(engineHost.engine().voicePool().activeCount());
    CHECK(expectedChains == 2);
    CHECK(feed.activeChains == expectedChains);
    CHECK(feed.activeVoices == expectedVoices);

    const auto* info1 = static_cast<const viewmodel::SystemInfoTelemetry*>(router.view(viewmodel::kSystemInfoView));
    REQUIRE(info1 != nullptr);
    CHECK(info1->activeChains == 2);
    CHECK(info1->activeVoices == expectedVoices);
    CHECK(info1->maxVoices == static_cast<std::uint16_t>(base::kGlobalVoices));
    CHECK(info1->maxChains == static_cast<std::uint16_t>(base::kMaxActiveTrackChains));
    CHECK(std::isfinite(info1->dspLoadPct));
    CHECK(info1->dspLoadPct >= 0.0f);
    CHECK(info1->dspLoadPct == Catch::Approx(std::max(0.0f, feed.dspLoad * 100.0f)).margin(1e-4f));

    // Clear both track chains back to Off -> activeChains returns to 0.
    auto pOff = std::make_unique<model::Project>(bus.project());
    pOff->scenes[0].tracks[0].insertFx[0].type = model::EffectType::Off;
    pOff->scenes[0].tracks[2].insertFx[0].type = model::EffectType::Off;
    bus.replaceProject(std::move(pOff));
    pumpEngine(engineHost, 24);

    feed = engineHost.feed();
    CHECK(engineHost.engine().fx().allocatedChainCount() == 0);
    CHECK(feed.activeChains == 0);
    const auto* info2 = static_cast<const viewmodel::SystemInfoTelemetry*>(router.view(viewmodel::kSystemInfoView));
    REQUIRE(info2 != nullptr);
    CHECK(info2->activeChains == 0);

    fs::remove_all(dir, ec);
}

TEST_CASE("PR-B4B: mixer.clearMuteSolo clears active rack tracks and all rack buses atomically with Undo/Redo",
          "[app][mixer][b4b][clear-mute-solo]")
{
    edit::CommandBus bus;
    app::UiRouter router;
    RecordingHost host(router.values());
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.host = &host;
    app::registerFrameArea(router, ctx);

    // Clean state: no-op, no undo step, no toast.
    CHECK_FALSE(router.command({"mixer.clearMuteSolo"}));
    CHECK(bus.history().undoDepth() == 0);
    CHECK(host.toasts.empty());

    // An inactive rack's track muted is cleared too (P2-27: symmetric cross-rack track clear).
    auto p = model::newProject();
    p->settings.currentScene = 2;
    p->scenes[0].tracks[1].mute = true; // inactive rack track
    host.ui.scene = 3;                  // FrameState::current() follows host.ui.scene (1-based -> rack 2)
    bus.replaceProject(std::move(p));
    REQUIRE(router.command({"mixer.clearMuteSolo"}));
    CHECK(bus.history().undoDepth() == 1);
    REQUIRE(host.toasts.size() == 1);
    CHECK(host.toasts.back() == "MUTE / SOLO CLEARED");
    CHECK_FALSE(bus.project().scenes[0].tracks[1].mute);

    // Dirty tracks across racks (mute + solo) and multiple rack buses (mute + solo) across racks.
    auto pDirty = std::make_unique<model::Project>(bus.project());
    pDirty->scenes[0].tracks[1].mute = true; // inactive rack track
    pDirty->scenes[2].tracks[0].mute = true;
    pDirty->scenes[2].tracks[3].solo = true;
    pDirty->scenes[2].tracks[5].mute = true;
    pDirty->scenes[2].tracks[5].solo = true;
    pDirty->scenes[1].bus.mute = true;
    pDirty->scenes[2].bus.solo = true;
    pDirty->scenes[7].bus.mute = true;
    pDirty->scenes[7].bus.solo = true;
    bus.replaceProject(std::move(pDirty));

    const auto depthBefore = bus.history().undoDepth();
    REQUIRE(router.command({"mixer.clearMuteSolo"}));
    CHECK(bus.history().undoDepth() == depthBefore + 1);
    REQUIRE(host.toasts.size() == 2);
    CHECK(host.toasts.back() == "MUTE / SOLO CLEARED");

    // Tracks and rack buses are cleared symmetrically across all racks.
    CHECK_FALSE(bus.project().scenes[0].tracks[1].mute);
    CHECK_FALSE(bus.project().scenes[2].tracks[0].mute);
    CHECK_FALSE(bus.project().scenes[2].tracks[3].solo);
    CHECK_FALSE(bus.project().scenes[2].tracks[5].mute);
    CHECK_FALSE(bus.project().scenes[2].tracks[5].solo);
    CHECK_FALSE(bus.project().scenes[1].bus.mute);
    CHECK_FALSE(bus.project().scenes[2].bus.solo);
    CHECK_FALSE(bus.project().scenes[7].bus.mute);
    CHECK_FALSE(bus.project().scenes[7].bus.solo);

    // Calling again immediately is a no-op with no extra undo step or toast.
    CHECK_FALSE(router.command({"mixer.clearMuteSolo"}));
    CHECK(bus.history().undoDepth() == depthBefore + 1);
    CHECK(host.toasts.size() == 2);

    // Single Undo restores every cleared track and rack bus flag atomically.
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[2].tracks[0].mute);
    CHECK(bus.project().scenes[2].tracks[3].solo);
    CHECK(bus.project().scenes[2].tracks[5].mute);
    CHECK(bus.project().scenes[2].tracks[5].solo);
    CHECK(bus.project().scenes[1].bus.mute);
    CHECK(bus.project().scenes[2].bus.solo);
    CHECK(bus.project().scenes[7].bus.mute);
    CHECK(bus.project().scenes[7].bus.solo);
    CHECK(bus.project().scenes[0].tracks[1].mute);

    // Single Redo clears them all again.
    REQUIRE(bus.redo());
    CHECK_FALSE(bus.project().scenes[2].tracks[0].mute);
    CHECK_FALSE(bus.project().scenes[2].tracks[3].solo);
    CHECK_FALSE(bus.project().scenes[2].tracks[5].mute);
    CHECK_FALSE(bus.project().scenes[2].tracks[5].solo);
    CHECK_FALSE(bus.project().scenes[1].bus.mute);
    CHECK_FALSE(bus.project().scenes[2].bus.solo);
    CHECK_FALSE(bus.project().scenes[7].bus.mute);
    CHECK_FALSE(bus.project().scenes[7].bus.solo);
    CHECK_FALSE(bus.project().scenes[0].tracks[1].mute);
}

TEST_CASE("PR-B4B: openDeviceSlot always routes to device.fx across Track, Scene/Rack, SendA, SendB and Master",
          "[app][fx][b4b][device-fx]")
{
    edit::CommandBus bus;
    app::UiRouter router;
    RecordingHost host(router.values());
    host.ui.scene = 2;         // 1-based -> rack 1
    host.ui.focusedScene = 1;  // rack 1
    host.ui.selectedTrack = 3; // 1-based -> track 2

    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.host = &host;
    app::registerTrackArea(router, ctx);

    struct Case
    {
        gui::screens::DeviceScope scope;
        int unit;
        int expectedBusPage; // -1 = unchanged (don't check)
        int expectedGlobal;
    };
    const std::vector<Case> cases{
        {gui::screens::DeviceScope::Track, 0, -1, engine::fxbank::insertSlot(2, 0)},
        {gui::screens::DeviceScope::Track, 1, -1, engine::fxbank::insertSlot(2, 1)},
        {gui::screens::DeviceScope::Scene, 0, -1, engine::fxbank::rackSlot(1, 0)},
        {gui::screens::DeviceScope::Scene, 1, -1, engine::fxbank::rackSlot(1, 1)},
        {gui::screens::DeviceScope::SendA, 0, 0, engine::fxbank::sendASlot(0)},
        {gui::screens::DeviceScope::SendA, 1, 0, engine::fxbank::sendASlot(1)},
        {gui::screens::DeviceScope::SendB, 0, 2, engine::fxbank::sendBSlot(0)},
        {gui::screens::DeviceScope::SendB, 1, 2, engine::fxbank::sendBSlot(1)},
        {gui::screens::DeviceScope::Master, 0, 1, engine::fxbank::masterSlot(0)},
        {gui::screens::DeviceScope::Master, base::kMasterChainMax - 1, 1,
         engine::fxbank::masterSlot(base::kMasterChainMax - 1)},
    };

    for (const auto& tc : cases)
    {
        CAPTURE(static_cast<int>(tc.scope), tc.unit);
        host.opened.clear();
        host.commands.clear();
        REQUIRE(router.command({"device.openSlot", static_cast<int>(tc.scope), tc.unit, 0}));
        REQUIRE(host.opened.size() == 1);
        CHECK(host.opened[0] == "device.fx");
        CHECK(host.commands.empty());

        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(tc.scope));
        CHECK(dv->unit == tc.unit);
        CHECK(dv->globalSlot == tc.expectedGlobal);
        if (tc.expectedBusPage >= 0)
        {
            const auto* fv = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
            REQUIRE(fv != nullptr);
            CHECK(fv->busPage == tc.expectedBusPage);
        }
    }

    // Invalid unit index / negative scope are rejected without opening a screen.
    host.opened.clear();
    CHECK_FALSE(router.command({"device.openSlot", -1, 0, 0}));
    CHECK_FALSE(router.command({"device.openSlot", static_cast<int>(gui::screens::DeviceScope::SendA), 99, 0}));
    CHECK(host.opened.empty());
}

TEST_CASE("PR-B4B: SurfaceHost maps Destination::SceneManager (SHIFT + SCENE) to home", "[app][surface][b4b]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    double now = 1000.0;
    const auto send = [&](hal::ControlEvent::Kind kind, hal::Control control, int value)
    {
        hal::ControlEvent ev{};
        ev.kind = kind;
        ev.control = control;
        ev.value = static_cast<std::int16_t>(value);
        ev.source = hal::kSourceKeyboard;
        gui.control(ev, now);
        now += 10.0;
    };

    gui.surface().frame(now, nullptr);
    REQUIRE(gui.shell().current().id == "home");

    // Navigate away first so SHIFT + SCENE proves it routes directly to "home", never "sceneManager".
    REQUIRE(gui.shell().open("mixer"));
    REQUIRE(gui.shell().current().id == "mixer");

    send(hal::ControlEvent::Kind::Press, hal::Control::Shift, 127);
    send(hal::ControlEvent::Kind::Press, hal::Control::Scene, 127);
    send(hal::ControlEvent::Kind::Release, hal::Control::Scene, 0);
    send(hal::ControlEvent::Kind::Release, hal::Control::Shift, 0);

    CHECK(gui.shell().current().id == "home");
    CHECK_FALSE(gui.shell().current().id == "sceneManager");
}
