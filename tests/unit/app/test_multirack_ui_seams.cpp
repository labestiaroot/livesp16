// Forensic regression tests for PR-MR-05 App/UI seams:
//   - P1-1: 64-track FX chain cap toast + UiState::notice in Effects.cpp; DspBudgetGovernor >= 85% notice in
//   UiSync.cpp.
//   - P1-3: Effects.cpp fx.meter on non-focused Rack (c.b > 0) & openDeviceSlot on [SCN], Send A, Send B, Master.
//   - T4.4a: FrameArea "rack.muteOthers" UiRouter command & undo/redo.
#include "app/EngineHost.h"
#include "app/ModelParamSource.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/views/Areas.h"
#include "base/Limits.h"
#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotState.h"
#include "engine/scene/SceneImage.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/MixerView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
struct TestScreenHost final : gui::ScreenHost
{
    gui::ScreenSpec page{};
    gui::UiState ui{};
    gui::EngineFeeds feeds_{};
    gui::ParamSource* source = nullptr;
    std::string lastOpened;
    std::string lastToast;
    gui::UiCommand lastCmd{};
    int cmdCalls = 0;

    bool open(std::string_view id) override
    {
        lastOpened = std::string(id);
        return true;
    }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override { lastToast = std::string(text); }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand& c) override
    {
        lastCmd = c;
        ++cmdCalls;
        return true;
    }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source; }
    const gui::ScreenSpec& current() const override { return page; }
};
} // namespace

TEST_CASE("P1-1 (WF-MR-11): 64-chain cap triggers toast + UiState::notice in Effects.cpp and DspBudgetGovernor >= 85% "
          "notice in UiSync",
          "[app][ui][multirack][p1-1][wf-mr-11]")
{
    edit::CommandBus bus;
    for (int r = 0; r < 8; ++r)
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(domain::selectChainFxType(bus, r, {domain::ChainTarget::Track, static_cast<std::uint8_t>(t), 0},
                                              model::EffectType::Chorus));
    REQUIRE(domain::activeTrackFxChainCount(bus.project()) == base::kMaxActiveTrackChains);

    TestScreenHost host;
    host.ui.scene = 9; // Rack 8 (0-based)
    host.ui.focusedScene = 8;
    host.ui.selectedTrack = 1; // Track 0 (0-based)

    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.host = &host;
    app::UiRouter router;
    host.source = &router.values();
    app::registerTrackArea(router, ctx);

    // 1. fx.select on 129th chain (scene 8, track 0) -> rejected, toast + UiState::notice populated!
    const int packedScope = (8 << 4) | 0;
    CHECK_FALSE(router.command({"fx.select", 0, packedScope, 1}));
    CHECK_FALSE(host.lastToast.empty());
    CHECK(host.ui.notice.view() == host.lastToast);

    // 2. device.select & device.insert on 65th chain -> rejected, toast + UiState::notice populated!
    host.lastToast.clear();
    host.ui.notice.set({});
    CHECK_FALSE(router.command({"device.select", static_cast<int>(gui::screens::DeviceScope::Track), 0, 1}));
    CHECK_FALSE(host.lastToast.empty());
    CHECK(host.ui.notice.view() == host.lastToast);

    host.lastToast.clear();
    host.ui.notice.set({});
    CHECK_FALSE(router.command({"device.insert", static_cast<int>(gui::screens::DeviceScope::Track), 0, 1}));
    CHECK_FALSE(host.lastToast.empty());
    CHECK(host.ui.notice.view() == host.lastToast);

    // 3. DspBudgetGovernor >= 85% notice trigger & hysteresis clear in UiSync::fillUiState().
    gui::UiState ui{};
    engine::UiFeed feed{};
    app::UiSyncCache cache{};
    feed.dspLoad = 0.85f;
    feed.dspHigh = true;
    app::fillUiState(ui, bus.project(), &feed, nullptr, &cache, 1);
    CHECK(ui.dspBudgetWarned);
    CHECK(ui.pendingNoticeToast);
    CHECK_FALSE(ui.notice.view().empty());

    // Hysteresis: still warned at 0.75 while dspHigh is false (between 0.70 and 0.80).
    feed.dspLoad = 0.75f;
    feed.dspHigh = false;
    app::fillUiState(ui, bus.project(), &feed, nullptr, &cache, 1);
    CHECK(ui.dspBudgetWarned);

    // Clears cleanly below 70%.
    feed.dspLoad = 0.69f;
    app::fillUiState(ui, bus.project(), &feed, nullptr, &cache, 1);
    CHECK_FALSE(ui.dspBudgetWarned);
    CHECK(ui.notice.view().empty());
}

TEST_CASE("P1-3: Effects.cpp fx.meter reads non-focused Rack meter and openDeviceSlot opens [SCN]/SendA/SendB/Master",
          "[app][fx][multirack][p1-3]")
{
    app::EngineHost engineHost{2, 0, 44100.0};
    edit::CommandBus bus;
    TestScreenHost host;
    host.ui.scene = 1; // Rack 0
    host.ui.focusedScene = 0;
    host.ui.selectedTrack = 1; // Track 0

    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.engine = &engineHost;
    ctx.host = &host;
    app::UiRouter router;
    host.source = &router.values();
    app::registerTrackArea(router, ctx);

    // Put Distortion on Rack 3 Track 2 (c.b = 3, c.c = 2) with Rack 3 as THRU receiving audio, while focus is Rack 0!
    auto proj = model::newProject();
    proj->scenes[3].tracks[2].type = model::TrackType::Thru;
    proj->scenes[3].tracks[2].inputSource = model::input::kCodeLine;
    proj->scenes[3].tracks[2].volume = 100;
    proj->scenes[3].tracks[2].insertFx[0].type = model::EffectType::Distortion;
    proj->scenes[3].tracks[2].insertFx[0].params[0] = 0.8;
    proj->scenes[3].tracks[2].insertFx[0].params[5] = 1.0;
    bus.replaceProject(std::move(proj));

    auto img3 = engine::scene::buildSceneImage(bus.project(), 3, engineHost.engine().fx());
    REQUIRE(engineHost.bridge().install(engine::bridge::InstallKind::Scene, 3, 0, std::move(img3)));

    // Render audio on Rack 3 Track 2 via Engine::process with non-zero line input.
    std::array<float, base::kBlockFrames> inL{}, inR{};
    inL.fill(0.4f);
    inR.fill(0.4f);
    std::array<const float*, 2> ins{inL.data(), inR.data()};
    std::vector<std::vector<float>> outs(engine::Engine::kOutputs, std::vector<float>(base::kBlockFrames, 0.0f));
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        outPtrs[static_cast<std::size_t>(c)] = outs[static_cast<std::size_t>(c)].data();
    engine::AudioIO io;
    io.in = ins.data();
    io.numIn = 2;
    io.out = outPtrs.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = base::kBlockFrames;

    // Drain SceneImage + service OnDemand Distortion on Rack 3 Track 2 before activating fx.meter.
    for (int k = 0; k < 8; ++k)
    {
        engineHost.engine().process(io);
        engineHost.collect();
    }

    // Issue fx.meter targeting slot 0, Rack 3 (c.b = 3), Track 2 (c.c = 2) while focusedRack == 0.
    REQUIRE(router.command({"fx.meter", 0, 3, 2}));
    for (int k = 0; k < 6; ++k)
    {
        engineHost.engine().process(io);
        engineHost.collect();
    }
    const int phys3 = engineHost.engine().fx().insertSlotForRack(3, 2, 0);
    REQUIRE(phys3 >= 0);
    CHECK(engineHost.engine().fx().physicalSlot(phys3).inPeak() > 0.1f);
    CHECK(engineHost.engine().fx().trackChainFor(0, 2) == -1); // Rack 0 Track 2 untouched

    const auto* live = static_cast<const gui::screens::FxLiveView*>(router.view("fx.live"));
    REQUIRE(live != nullptr);
    CHECK(live->valid);
    CHECK(live->in[0] > 0.1f);
    CHECK(live->out[0] > 0.05f);

    // Clear metering cleanly.
    REQUIRE(router.command({"fx.meter", -1, 0, 0}));
    CHECK(router.view("fx.live") == nullptr);

    // openDeviceSlot on [SCN] (Rack Bus 96..159), Send A (160..163), Send B (164..167), Master (168..173).
    const int rackBusSlot = engine::fxbank::rackSlot(4, 2); // Rack 4 unit 2 -> 96 + 16 + 2 = 114
    REQUIRE(router.command({"device.openSlot", rackBusSlot, 0, 0}));
    CHECK(host.lastOpened == "device.fx");
    {
        const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::Scene));
        CHECK(dv->rack == 4);
        CHECK(dv->bus == 4);
        CHECK(dv->unit == 2);
        CHECK(dv->globalSlot == rackBusSlot);
    }

    // Send A unit 0 -> mixer.busFx (busPage 0); Send A unit 1 -> device.fx
    REQUIRE(router.command({"device.openSlot", engine::fxbank::sendASlot(0), 0, 0}));
    CHECK(host.lastOpened == "mixer.busFx");
    CHECK(host.lastCmd.id == "mixer.busPage");
    CHECK(host.lastCmd.a == 0);
    REQUIRE(router.command({"device.openSlot", engine::fxbank::sendASlot(1), 0, 0}));
    CHECK(host.lastOpened == "device.fx");
    CHECK(static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"))->globalSlot ==
          engine::fxbank::sendASlot(1));

    // Send B unit 0 -> mixer.busFx (busPage 2); Send B unit 1 -> device.fx
    REQUIRE(router.command({"device.openSlot", engine::fxbank::sendBSlot(0), 0, 0}));
    CHECK(host.lastOpened == "mixer.busFx");
    CHECK(host.lastCmd.id == "mixer.busPage");
    CHECK(host.lastCmd.a == 2);
    REQUIRE(router.command({"device.openSlot", engine::fxbank::sendBSlot(1), 0, 0}));
    CHECK(host.lastOpened == "device.fx");
    CHECK(static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"))->globalSlot ==
          engine::fxbank::sendBSlot(1));

    // Master unit 0 -> mixer.busFx (busPage 1); Master unit 2 -> device.fx
    REQUIRE(router.command({"device.openSlot", engine::fxbank::masterSlot(0), 0, 0}));
    CHECK(host.lastOpened == "mixer.busFx");
    CHECK(host.lastCmd.id == "mixer.busPage");
    CHECK(host.lastCmd.a == 1);
    REQUIRE(router.command({"device.openSlot", engine::fxbank::masterSlot(base::kMasterChainMax - 1), 0, 0}));
    CHECK(host.lastOpened == "device.fx");
    CHECK(static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"))->globalSlot ==
          engine::fxbank::masterSlot(base::kMasterChainMax - 1));
}

TEST_CASE("T4.4a: FrameArea rack.muteOthers mutes all other racks and toggles unmuteAll with 1-step undo/redo",
          "[app][frame][multirack][t4-4a]")
{
    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    app::registerFrameArea(router, ctx);

    // First call: rack.muteOthers(3) mutes every rack != 3 and keeps rack 3 unmuted in 1 undo step.
    REQUIRE(router.command({"rack.muteOthers", 3}));
    CHECK(bus.history().undoDepth() == 1);
    for (int r = 0; r < base::kRacks; ++r)
        CHECK(bus.project().scenes[static_cast<std::size_t>(r)].bus.mute == (r != 3));

    // Second call with all others already muted: unmutes all racks!
    REQUIRE(router.command({"rack.muteOthers", 3}));
    CHECK(bus.history().undoDepth() == 2);
    for (int r = 0; r < base::kRacks; ++r)
        CHECK_FALSE(bus.project().scenes[static_cast<std::size_t>(r)].bus.mute);

    // Undo / redo symmetry.
    REQUIRE(bus.undo());
    for (int r = 0; r < base::kRacks; ++r)
        CHECK(bus.project().scenes[static_cast<std::size_t>(r)].bus.mute == (r != 3));
    REQUIRE(bus.undo());
    for (int r = 0; r < base::kRacks; ++r)
        CHECK_FALSE(bus.project().scenes[static_cast<std::size_t>(r)].bus.mute);
    REQUIRE(bus.redo());
    for (int r = 0; r < base::kRacks; ++r)
        CHECK(bus.project().scenes[static_cast<std::size_t>(r)].bus.mute == (r != 3));
}

TEST_CASE("WF-MR-13: FrameArea rack.sendB / rack.setSendB, send.amountB, project.sendBVolume & UiSync state sync",
          "[app][ui][multirack][sendb]")
{
    app::EngineHost engineHost{2, 0, 44100.0};
    edit::CommandBus bus;
    domain::EngineSync sync(engineHost.bridge(), engineHost.engine().fx());
    bus.setApplyHook([&](const edit::ChangeSet& cs, const model::Project& p) { sync.apply(cs, p); });

    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.engine = &engineHost;
    app::UiRouter router;
    app::registerAreas(router, ctx);

    app::ModelParamSource values(bus);
    values.setFallback(&router.values());

    // 1. FrameArea RackValues "rack.sendB" spec, get/set, clamping & Model/UiSync propagation.
    const auto* spec = values.spec("rack.sendB");
    REQUIRE(spec != nullptr);
    CHECK(spec->minValue == 0.0f);
    CHECK(spec->maxValue == 127.0f);

    const std::uint16_t rack3Scope = gui::UiState::packTrackScope(3, 0);
    values.set("rack.sendB", rack3Scope, 88.0f);
    CHECK(bus.project().scenes[3].bus.sendB == 88);
    CHECK(values.get("rack.sendB", rack3Scope) == Catch::Approx(88.0f));

    values.set("rack.sendB", rack3Scope, 200.0f);
    CHECK(bus.project().scenes[3].bus.sendB == 127);
    values.set("rack.sendB", rack3Scope, -15.0f);
    CHECK(bus.project().scenes[3].bus.sendB == 0);

    // 2. FrameArea "rack.setSendB" command + undo/redo + UiSync::fillUiState syncs ui.racks[r].sendB.
    REQUIRE(router.command({"rack.setSendB", 5, 93}));
    CHECK(bus.project().scenes[5].bus.sendB == 93);
    REQUIRE(router.command({"rack.setSendB", 5, 300}));
    CHECK(bus.project().scenes[5].bus.sendB == 127);
    REQUIRE(bus.undo());
    // Coalesce::Yes on adjacent rack.setSendB commands collapses onto one undoable step restoring prior state.
    CHECK(bus.project().scenes[5].bus.sendB == 0);
    REQUIRE(bus.redo());
    CHECK(bus.project().scenes[5].bus.sendB == 127);
    REQUIRE(router.command({"rack.setSendB", 5, 79}));

    gui::UiState ui{};
    app::UiSyncCache cache{};
    app::fillUiState(ui, bus.project(), nullptr, nullptr, &cache, 1);
    CHECK(ui.racks[5].sendB == 79);

    // 3. Catalogue Send B parameters ("send.amountB" and "project.sendBVolume") via ModelParamSource + EngineSync.
    const std::uint16_t rack2Track4Scope = gui::UiState::packTrackScope(2, 4);
    REQUIRE(values.spec("send.amountB") != nullptr);
    values.set("send.amountB", rack2Track4Scope, 71.0f);
    CHECK(bus.project().scenes[2].tracks[4].send.amountB == 71);
    CHECK(values.get("send.amountB", rack2Track4Scope) == Catch::Approx(71.0f));

    REQUIRE(values.spec("project.sendBVolume") != nullptr);
    values.set("project.sendBVolume", 0, 84.0f);
    CHECK(bus.project().settings.sendBReturnVolume == 84);
    CHECK(values.get("project.sendBVolume", 0) == Catch::Approx(84.0f));

    // Pump audio block to verify EngineSync forwarded project.sendBVolume cleanly.
    std::array<float, base::kBlockFrames> inL{}, inR{};
    std::array<const float*, 2> ins{inL.data(), inR.data()};
    std::vector<std::vector<float>> outs(engine::Engine::kOutputs, std::vector<float>(base::kBlockFrames, 0.0f));
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        outPtrs[static_cast<std::size_t>(c)] = outs[static_cast<std::size_t>(c)].data();
    engine::AudioIO io{ins.data(), 2, outPtrs.data(), engine::Engine::kOutputs, base::kBlockFrames};
    engineHost.engine().process(io);
    engineHost.collect();
    CHECK(sync.stats().failed == 0);
}

TEST_CASE("WF-MR-14: MixerScreen (FX B / SND B / SNB / busPage=2) & EffectScreens (SEND B FX slots 164..167)",
          "[app][ui][multirack][sendb]")
{
    app::EngineHost engineHost{2, 0, 44100.0};
    edit::CommandBus bus;
    domain::EngineSync sync(engineHost.bridge(), engineHost.engine().fx());
    bus.setApplyHook([&](const edit::ChangeSet& cs, const model::Project& p) { sync.apply(cs, p); });

    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Send, 0, 0}, model::EffectType::SendDelay));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Send, 1, 0}, model::EffectType::Chorus));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Send, 1, 1}, model::EffectType::Reverb));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Master, 0, 0}, model::EffectType::Distortion));

    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.engine = &engineHost;
    app::UiRouter router;
    app::ModelParamSource values(bus);
    values.setFallback(&router.values());

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    std::vector<gui::UiCommand> emittedCmds;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.commands = [&](const gui::UiCommand& c)
    {
        emittedCmds.push_back(c);
        return router.command(c);
    };
    cfg.views = [&](std::string_view name) { return router.view(name); };

    auto shell = std::make_unique<gui::Shell>(std::move(cfg));
    ctx.host = shell.get();
    app::registerAreas(router, ctx);

    values.set("rack.sendB", gui::UiState::packTrackScope(0, 0), 96.0f);
    values.set("send.amountB", gui::UiState::packTrackScope(0, 0), 64.0f);
    values.set("project.sendBVolume", 0, 84.0f);

    app::UiSyncCache cache{};
    app::fillUiState(shell->state(), bus.project(), nullptr, nullptr, &cache, 1);
    CHECK(shell->state().racks[0].sendB == 96);

    const auto drawTexts = [](const gui::DrawList& dl)
    {
        std::vector<std::string> out;
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(cmd));
        return out;
    };
    const auto hasText = [](const std::vector<std::string>& texts, std::string_view target)
    { return std::find(texts.begin(), texts.end(), target) != texts.end(); };

    gui::DrawList dl;
    double nowMs = 1000.0;
    const auto renderFrames = [&](int count = 2)
    {
        for (int i = 0; i < count; ++i)
        {
            nowMs += 100.0;
            dl.clear();
            shell->frame(dl, nowMs);
        }
        return drawTexts(dl);
    };

    // 1. Open MIXER and verify PR-D2 D-07 Send B UI elements (pure SND A / SND B / MST footers, zero FX B chip,
    //    and BUS FX (4) header button).
    REQUIRE(shell->open("mixer"));
    const auto mixerTexts = renderFrames();
    CHECK(hasText(mixerTexts, "SND A"));
    CHECK(hasText(mixerTexts, "SND B"));
    CHECK(hasText(mixerTexts, "MST"));
    CHECK(hasText(mixerTexts, "BUS FX (4)"));
    CHECK_FALSE(hasText(mixerTexts, "FX B"));

    // 2. Tap BUS FX header button ({1000, 128, 128, 40} -> center 1064, 148) -> opens device.matrix on Global Buses tab
    // (2).
    emittedCmds.clear();
    hal::ControlEvent tap{};
    tap.kind = hal::ControlEvent::Kind::Touch;
    tap.control = hal::Control::Screen;
    tap.x = static_cast<std::int16_t>(std::lround(1064.0f / gui::touch::kToCanvas));
    tap.y = static_cast<std::int16_t>(std::lround(148.0f / gui::touch::kToCanvas));
    tap.value = gui::touch::kDown;
    shell->dispatch(tap, nowMs);
    tap.value = gui::touch::kUp;
    shell->dispatch(tap, nowMs);

    CHECK(shell->current().id == "device.matrix");
    CHECK(shell->state().deviceMatrixTab == 2);
    const auto matrixTexts = renderFrames();
    CHECK(hasText(matrixTexts, "GLOBAL BUSES"));
    CHECK(hasText(matrixTexts, "CHORUS"));

    const auto* mv = static_cast<const gui::screens::MixerView*>(router.view("mixer"));
    REQUIRE(mv != nullptr);
    CHECK(mv->sendBFx == "CHORUS");
    CHECK(mv->sendBDevices == 2);

    // 3. Open legacy mixer.busFx on busPage=2 -> EffectScreens::busSendB() draws SEND B FX & SEND B segment, meters
    // slot 164.
    REQUIRE(router.command({"mixer.busPage", 2, 0, 0}));
    REQUIRE(shell->open("mixer.busFx"));
    const auto* mvAfter = static_cast<const gui::screens::MixerView*>(router.view("mixer"));
    REQUIRE(mvAfter != nullptr);
    CHECK(mvAfter->busPage == 2);
    const auto busFxTexts = renderFrames();
    CHECK(hasText(busFxTexts, "SEND B FX"));
    CHECK(hasText(busFxTexts, "SEND B"));
    CHECK(hasText(busFxTexts, "MASTER"));
    CHECK(hasText(busFxTexts, "CHORUS"));

    const bool meteredSendB0 =
        std::any_of(emittedCmds.begin(), emittedCmds.end(),
                    [](const gui::UiCommand& c)
                    {
                        return c.id == "fx.meter" && c.a == engine::fxbank::sendBSlot(0); // slot 164
                    });
    CHECK(meteredSendB0);

    // device.openSlot on Send B unit 0 (164) syncs FxSlotsView::busPage == 2 and opens mixer.busFx on Send B.
    REQUIRE(router.command({"device.openSlot", engine::fxbank::sendBSlot(0), 0, 0}));
    const auto* fv = static_cast<const gui::screens::FxSlotsView*>(router.view("fx.slots"));
    REQUIRE(fv != nullptr);
    CHECK(fv->busPage == 2);
    CHECK(fv->sendB.effect == "chorus");

    // 4. Open device.fx on Send B unit 1 (Reverb, max valid slot for kSendChainMax == 2).
    REQUIRE(router.command({"device.openSlot", engine::fxbank::sendBSlot(1), 0, 0}));
    CHECK(shell->current().id == "device.fx");
    const auto devTexts = renderFrames();
    CHECK(hasText(devTexts, "SEND B 2"));
    CHECK(hasText(devTexts, "REVERB"));

    const auto* dv = static_cast<const gui::screens::DeviceSlotView*>(router.view("fx.deviceSlot"));
    REQUIRE(dv != nullptr);
    CHECK(dv->scope == static_cast<int>(gui::screens::DeviceScope::SendB));
    CHECK(dv->globalSlot == engine::fxbank::sendBSlot(1));
}
