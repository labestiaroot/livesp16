// PR-B3B Pass 2 QA: End-to-end app/domain integration tests for Two-Layer MIDI (SystemSettings, SettingsValues,
// ProjectSettingsStore, MidiHost -> EngineBridge -> MidiStage, SystemArea scoped reset), Sends Pre/Post & AFS UI/App
// seams (FrameMixerAndTransport, FrameAfsAndRack, FrameState, EffectsMatrix), and domain::assignProphet6Exclusive.
#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/threads/ThreadMap.h"
#include "domain/FxEdits.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "engine/midi_rt/MidiStage.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/MixerView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/midi/LoopbackMidi.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <limits>
#include <memory>
#include <vector>

namespace
{
namespace sys = domain::system;

class EmptyMidiSystem final : public hal::MidiSystem
{
public:
    std::vector<hal::MidiPortInfo> list() override { return {}; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string& id) override
    {
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("none", id);
    }
    std::uint64_t changeCount() noexcept override { return 0; }
};

class MinimalScreenHost final : public gui::ScreenHost
{
public:
    using gui::ScreenHost::showToast;
    gui::UiState ui{};
    gui::ParamSource* source = nullptr;
    gui::ScreenSpec spec_{};
    gui::EngineFeeds feeds_{};
    bool open(std::string_view) override { return true; }
    void back() override {}
    void home() override {}
    void selectTrack(int t) override { ui.selectedTrack = t; }
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view) override {}
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source; }
    const gui::ScreenSpec& current() const override { return spec_; }
};
} // namespace

TEST_CASE("b3b app: domain::system Two-Layer MIDI accessors, clamping, scoped reset & undo/redo",
          "[app][domain][midi][b3b]")
{
    edit::CommandBus bus;
    const auto& p = bus.project();

    // MapMode
    CHECK(sys::midiMapMode(p, false) == 0u);
    CHECK(sys::setMidiMapMode(bus, false, 1u));
    CHECK(sys::midiMapMode(p, false) == 1u);
    CHECK_FALSE(sys::setMidiMapMode(bus, false, 1u));
    CHECK(bus.undo());
    CHECK(sys::midiMapMode(p, false) == 0u);

    // RackChannel clamping & coalescing
    CHECK(sys::setMidiRackChannel(bus, true, 3, 12));
    CHECK(sys::setMidiRackChannel(bus, true, 3, 15));
    CHECK(sys::midiRackChannel(p, true, 3) == 15u);
    CHECK(sys::setMidiRackChannel(bus, true, 3, 99));
    CHECK(sys::midiRackChannel(p, true, 3) == 16u);
    CHECK(sys::setMidiRackChannel(bus, true, 3, -4));
    CHECK(sys::midiRackChannel(p, true, 3) == 0u);
    CHECK(bus.undo());
    CHECK(sys::midiRackChannel(p, true, 3) == 4u); // coalesced back to default Rack 3 -> CH 4 in one undo step

    // RackTrackChannel (Rack 0 mirrors legacy channels[16]; Rack > 0 independent)
    CHECK(sys::setMidiRackTrackChannel(bus, false, 0, 2, 11));
    CHECK(p.midi.input.channels[2] == 11);
    CHECK(sys::setMidiRackTrackChannel(bus, false, 5, 2, 9));
    CHECK(p.midi.input.channels[2] == 11);
    CHECK(sys::midiRackTrackChannel(p, false, 5, 2) == 9u);

    // Scoped resets: rack < 0 resets BY RACK only; rack >= 0 resets that rack only.
    CHECK(sys::setMidiRackChannel(bus, false, 2, 14));
    CHECK(sys::resetMidiChannels(bus, false, -1));
    CHECK(p.midi.input.rackChannels == model::kDefaultRackChannels);
    CHECK(sys::midiRackTrackChannel(p, false, 5, 2) == 9u);
    CHECK_FALSE(sys::resetMidiChannels(bus, false, -1));

    CHECK(sys::resetMidiChannels(bus, false, 5));
    CHECK(sys::midiRackTrackChannel(p, false, 5, 2) == 3u);
    CHECK(p.midi.input.channels[2] == 11); // Rack 0 untouched
    CHECK_FALSE(sys::resetMidiChannels(bus, false, 5));

    // Full reset resets legacy + BY RACK + BY TRACK for one direction only.
    CHECK(sys::setMidiRackChannel(bus, false, 1, 13));
    CHECK(sys::setMidiRackChannel(bus, true, 1, 14));
    CHECK(sys::resetMidiChannels(bus, false));
    CHECK(p.midi.input.channels == model::kDefaultChannels);
    CHECK(p.midi.input.rackChannels == model::kDefaultRackChannels);
    CHECK(p.midi.input.rackTrackChannels == model::kDefaultRackTrackChannels);
    CHECK(sys::midiRackChannel(p, true, 1) == 14u); // output untouched

    // ProjectSetting string-key API across all 6 new keys.
    CHECK(sys::isProjectSetting("midi.in.mapMode"));
    CHECK(sys::isProjectSetting("midi.out.mapMode"));
    CHECK(sys::isProjectSetting("midi.in.rackChannel"));
    CHECK(sys::isProjectSetting("midi.out.rackChannel"));
    CHECK(sys::isProjectSetting("midi.in.rackTrackChannel"));
    CHECK(sys::isProjectSetting("midi.out.rackTrackChannel"));
    CHECK(sys::setProjectSetting(bus, "midi.out.rackTrackChannel", 2u * base::kTracks + 7u, 13.0f));
    CHECK(sys::projectSetting(p, "midi.out.rackTrackChannel", 2u * base::kTracks + 7u).value() == 13.0f);
    CHECK(sys::setProjectSetting(bus, "midi.in.rackChannel", 4u, 0.0f));
    CHECK(sys::projectSetting(p, "midi.in.rackChannel", 4u).value() == 0.0f);
}

TEST_CASE("b3b app: SettingsValues, ProjectSettingsStore, MidiHost diff-apply & SystemArea scoped reset",
          "[app][midi][b3b]")
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    settings.attachProject(&bus);

    // Extended keys resolved via SettingsValues -> ProjectSettingsStore.
    REQUIRE(settings.spec("midi.in.mapMode") != nullptr);
    REQUIRE(settings.spec("midi.out.rackChannel") != nullptr);
    REQUIRE(settings.spec("midi.in.rackTrackChannel") != nullptr);

    settings.set("midi.in.mapMode", 0, 1.0f);
    settings.set("midi.out.mapMode", 0, 1.0f);
    settings.set("midi.in.rackChannel", 3, 12.0f);
    settings.set("midi.out.rackChannel", 3, 14.0f);
    settings.set("midi.in.rackTrackChannel", static_cast<std::uint16_t>(2 * base::kTracks + 5), 11.0f);
    settings.set("midi.out.rackTrackChannel", static_cast<std::uint16_t>(2 * base::kTracks + 5), 0.0f);
    // Non-finite input must be ignored cleanly without mutating state.
    settings.set("midi.in.rackChannel", 3, std::numeric_limits<float>::quiet_NaN());
    CHECK(settings.get("midi.in.rackChannel", 3) == Catch::Approx(12.0f));
    CHECK(settings.get("midi.out.rackTrackChannel", static_cast<std::uint16_t>(2 * base::kTracks + 5)) ==
          Catch::Approx(0.0f));

    // MidiHost derives wanted() and pushes diffs into Engine::midi() through EngineBridge.
    EmptyMidiSystem midiSys;
    app::EngineHost engineHost{2, 0, 44100.0};
    base::threads::ThreadMap map;
    app::MidiHost midiHost(midiSys, engineHost, map, settings, &bus);
    const auto cfg = midiHost.wanted();
    CHECK(cfg.inMapMode == 1u);
    CHECK(cfg.outMapMode == 1u);
    CHECK(cfg.inRackChannel[3] == 12u);
    CHECK(cfg.outRackChannel[3] == 14u);
    CHECK(cfg.inRackTrackChannel[2][5] == 11u);
    CHECK(cfg.outRackTrackChannel[2][5] == 0u);

    midiHost.frame(16.0);
    engineHost.engine().processBlock();
    engineHost.engine().processBlock();
    CHECK(engineHost.engine().midi().mapMode(false) == 1u);
    CHECK(engineHost.engine().midi().mapMode(true) == 1u);
    CHECK(engineHost.engine().midi().inRackChannel(3) == 12);
    CHECK(engineHost.engine().midi().outRackChannel(3) == 14);
    CHECK(engineHost.engine().midi().inRackTrackChannel(2, 5) == 11);
    CHECK(engineHost.engine().midi().outRackTrackChannel(2, 5) == 0);

    // SystemArea midi.resetChannels scoped (b=1, c=-1 or c=2) and full (b=0).
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.settings = &settings;
    app::UiRouter router;
    app::registerSystemArea(router, ctx);

    CHECK(router.command({"midi.resetChannels", 0, 1, -1})); // reset IN BY RACK
    CHECK(bus.project().midi.input.rackChannels == model::kDefaultRackChannels);
    CHECK(sys::midiRackTrackChannel(bus.project(), false, 2, 5) == 11u); // BY TRACK untouched

    CHECK(router.command({"midi.resetChannels", 0, 1, 2})); // reset IN BY TRACK Rack 2
    CHECK(sys::midiRackTrackChannel(bus.project(), false, 2, 5) == 6u);
    CHECK(sys::midiRackChannel(bus.project(), true, 3) == 14u); // OUT untouched

    CHECK(router.command({"midi.resetChannels", 1, 0, 0})); // full OUT reset
    CHECK(bus.project().midi.output.rackChannels == model::kDefaultRackChannels);
    CHECK(bus.project().midi.output.rackTrackChannels == model::kDefaultRackTrackChannels);
}

TEST_CASE("b3b app: FrameArea Sends Pre/Post, AFS owner normalization, assignProphet6Exclusive & EffectsMatrix",
          "[app][domain][afs][b3b]")
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    settings.attachProject(&bus);
    MinimalScreenHost host;
    host.ui.focusedScene = 2;
    host.ui.scene = 3;
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.settings = &settings;
    ctx.host = &host;
    app::UiRouter router;
    host.source = &router.values();
    app::registerFrameArea(router, ctx);
    app::registerTrackArea(router, ctx);

    // Rack Pre/Post commands & RackValues ParamSource.
    CHECK(router.command({"rack.setSendAPreFader", 2, 1}));
    CHECK(router.command({"rack.setSendBPreFader", 2, 1}));
    CHECK(bus.project().scenes[2].bus.sendAPreFader);
    CHECK(bus.project().scenes[2].bus.sendBPreFader);
    CHECK(router.command({"rack.toggleSendAPreFader", 2}));
    CHECK(router.command({"rack.toggleSendBPreFader", 2}));
    CHECK_FALSE(bus.project().scenes[2].bus.sendAPreFader);
    CHECK_FALSE(bus.project().scenes[2].bus.sendBPreFader);
    REQUIRE(router.values().spec("rack.sendAPreFader") != nullptr);
    REQUIRE(router.values().spec("rack.sendBPreFader") != nullptr);
    router.values().set("rack.sendAPreFader", gui::UiState::packTrackScope(2, 0), 1.0f);
    CHECK(router.values().get("rack.sendAPreFader", gui::UiState::packTrackScope(2, 0)) == Catch::Approx(1.0f));
    CHECK(bus.project().scenes[2].bus.sendAPreFader);

    // FrameState::mixerView() propagates Track & Rack Pre/Post flags.
    REQUIRE(router.command({"rack.setSendBPreFader", 4, 1}));
    const auto* mv = static_cast<const gui::screens::MixerView*>(router.view(params::RouteId::Mixer));
    REQUIRE(mv != nullptr);
    CHECK(mv->rackSendAPre[2]);
    CHECK(mv->rackSendBPre[4]);

    // AfsValues: Master ignores insertOrder; Rack/Track accept Pre/Post and keep targetRack/sendTrack normalized.
    router.values().set("afs.targetKind", 0, 0.0f); // Master
    router.values().set("afs.insertOrder", 0, 1.0f);
    CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Master);

    router.values().set("afs.targetKind", 0, 1.0f); // Rack
    router.values().set("afs.targetRack", 0, 7.0f);
    router.values().set("afs.insertOrder", 0, 0.0f);
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(bus.project().settings.afs.targetRack == 7);
    CHECK(bus.project().settings.afs.sendTrack == -1);
    CHECK(bus.project().settings.afs.sendMode == 0);
    CHECK(bus.project().settings.afs.routeMode == model::AfsRouteMode::Pre);

    // afs.moveOwner normalizes Master (clears rack/track) and Track.
    CHECK(router.command({"afs.moveOwner", 0, 5, 9}));
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(bus.project().settings.afs.targetRack == 0);
    CHECK(bus.project().settings.afs.sendTrack == -1);

    // domain::assignProphet6Exclusive rejects out-of-range scene/busIndex, accepts valid Track/Rack & syncs sendMode.
    CHECK_FALSE(
        domain::assignProphet6Exclusive(bus, 19, {domain::ChainTarget::Track, 1, 0}, model::AfsRouteMode::Post));
    CHECK_FALSE(
        domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Track, 99, 0}, model::AfsRouteMode::Post));
    CHECK_FALSE(domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Rack, 99, 0}, model::AfsRouteMode::Pre));
    CHECK(domain::assignProphet6Exclusive(bus, base::kRacks - 1, {domain::ChainTarget::Track, base::kTracks - 1, 0},
                                          model::AfsRouteMode::Post));
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Track);
    CHECK(bus.project().settings.afs.targetRack == base::kRacks - 1);
    CHECK(bus.project().settings.afs.sendTrack == base::kTracks - 1);
    CHECK(bus.project().settings.afs.sendMode == 1);
    CHECK(domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Rack, base::kRacks - 1, 0},
                                          model::AfsRouteMode::Pre));
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(bus.project().settings.afs.targetRack == base::kRacks - 1);
    CHECK(bus.project().settings.afs.sendTrack == -1);
    CHECK(bus.project().settings.afs.sendMode == 0);

    // EffectsMatrix::fillDeviceMatrix() reflects sendAOutput, sendBOutput, hasUsbOutputs==false (no extAudio), AFS.
    CHECK(router.command({"device.matrix.setOutput", 2, 0, static_cast<int>(model::OutputAssign::Out34)}));
    CHECK(router.command({"device.matrix.setOutput", 2, 1, static_cast<int>(model::OutputAssign::Out78)}));
    const auto* dm = static_cast<const gui::screens::DeviceMatrixView*>(router.view(params::RouteId::DeviceMatrix));
    REQUIRE(dm != nullptr);
    CHECK_FALSE(dm->hasUsbOutputs);
    CHECK(dm->sendAOutput == static_cast<std::uint8_t>(model::OutputAssign::Out34));
    CHECK(dm->sendBOutput == static_cast<std::uint8_t>(model::OutputAssign::Out78));
    CHECK(dm->afs.targetKind == static_cast<std::uint8_t>(model::AfsTargetKind::Rack));
    CHECK(dm->afs.rack == base::kRacks - 1);
    CHECK(dm->afs.track == -1);
}
