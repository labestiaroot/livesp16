// PR-B3D Pass 2 Forensic App Integration Suite (app::app — tests_app):
//   - Lfo.cpp Auto-Discover: discovers send.amountB, all 3 active built-in FX slots (FX1/FX2/FX3) while hiding
//     empty EffectType::Off slots, marks removed targets stale, and (when CLAP fixtures are built) discovers live
//     CLAP instrument + CLAP FX3 parameters while hiding read-only params.
//   - Touch-to-Learn through real GuiHost + ModelParamSource: arming learn mode on a target slot, ignoring lfo.*
//     and non-kLfoTarget params, intercepting catalogue / FxKeys (FX1 & FX3) / CLAP keys without mutating the
//     touched parameter, disarming learn mode, emitting the confirmation toast, and disarming via LeaveGuard.
//   - FrameXyFx integration: xyfx.setTargetRack updates model, XyFxView, EngineBridge, clamping, no-op, undo,
//     and rendered TARGET: MASTER / R01..R16 header.
//   - Motion & SystemArea Two-Layer integration: motion.setLayer updates active layer, clamping, live Rack/Send
//     destinations (including active FX knobs), rendered headers, and TouchStripView layer tagging across
//     Track/Rack/Send catalogue and CLAP extraTargets.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/CommandIds.h"
#include "gui/core/UiState.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/clap/DsoRegistry.h"
#include "viewmodel/XyFxView.h"

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "unit/plugin/PluginTestUtil.h"
#endif

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace
{
bool hasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    return false;
}

bool hasTargetKey(const gui::screens::LfoTargetsView& v, std::string_view key, std::string_view group = {})
{
    for (const auto& t : v.targets)
        if (t.key == key && (group.empty() || t.group == group))
            return true;
    return false;
}

bool hasTargetGroup(const gui::screens::LfoTargetsView& v, std::string_view group)
{
    for (const auto& t : v.targets)
        if (t.group == group)
            return true;
    return false;
}

int findTargetIndex(const gui::screens::LfoTargetsView& v, std::string_view key)
{
    for (std::size_t i = 0; i < v.targets.size(); ++i)
        if (v.targets[i].key == key)
            return static_cast<int>(i);
    return -1;
}

bool hasMotionKey(const gui::screens::MotionView& v, std::string_view key, bool expectedLockable,
                  std::string_view labelContains = {})
{
    for (const auto& s : v.slots)
        if (s.key == key && s.lockable == expectedLockable &&
            (labelContains.empty() || s.label.find(labelContains) != std::string_view::npos))
            return true;
    return false;
}

const gui::screens::LfoTargetsView& lfoView(app::GuiHost& gui)
{
    const auto* v = static_cast<const gui::screens::LfoTargetsView*>(gui.router().view("lfo.targets"));
    REQUIRE(v != nullptr);
    return *v;
}

const gui::screens::MotionView& motionView(app::GuiHost& gui)
{
    const auto* v = static_cast<const gui::screens::MotionView*>(gui.router().view("motion"));
    REQUIRE(v != nullptr);
    return *v;
}

const viewmodel::XyFxView& xyView(app::GuiHost& gui)
{
    const auto* v = static_cast<const viewmodel::XyFxView*>(gui.router().view("xyfx"));
    REQUIRE(v != nullptr);
    return *v;
}

const gui::screens::touchstrip::TouchStripView& stripView(app::GuiHost& gui)
{
    const auto* v = static_cast<const gui::screens::touchstrip::TouchStripView*>(
        gui.router().view(gui::screens::touchstrip::kTouchStripView));
    REQUIRE(v != nullptr);
    return *v;
}

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
struct TempDirGuard
{
    std::filesystem::path dir;
    explicit TempDirGuard(std::filesystem::path p) : dir(std::move(p))
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempDirGuard()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};
#endif
} // namespace

TEST_CASE("b3d app: Lfo auto-discover exposes send.amountB and active FX1/FX3 while hiding Off FX2",
          "[app][lfo][autodiscover][b3d]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};

    // Initially all 3 insert slots are Off: send.amountB present, no FX1/FX2/FX3 targets.
    const auto& v0 = lfoView(gui);
    CHECK(hasTargetKey(v0, "send.amountB", "MIXER"));
    CHECK_FALSE(hasTargetGroup(v0, "FX1"));
    CHECK_FALSE(hasTargetGroup(v0, "FX2"));
    CHECK_FALSE(hasTargetGroup(v0, "FX3"));

    // Load FX1 (Compressor) and FX3 (MultiModeFilter), leave FX2 explicitly Off.
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::Compressor));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 2}, model::EffectType::MultiModeFilter));

    const auto& v1 = lfoView(gui);
    CHECK(hasTargetKey(v1, "send.amountB", "MIXER"));
    CHECK(hasTargetKey(v1, "fx1.p1", "FX1"));
    CHECK_FALSE(hasTargetGroup(v1, "FX2"));
    CHECK(hasTargetKey(v1, "fx3.p1", "FX3"));

    // Load FX2 (Compressor), assign FX2 P1 to T2, then clear FX2 -> T2 becomes stale with fallback label.
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 1}, model::EffectType::Compressor));
    const int fx2Idx = findTargetIndex(lfoView(gui), "fx2.p1");
    REQUIRE(fx2Idx > 0);
    REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 1, fx2Idx}));
    REQUIRE(gui.router().command({gui::cmd::kLfoSetTargetDepth, 0, 1, -75}));
    {
        const auto& vLoaded = lfoView(gui);
        CHECK(vLoaded.slots[1].active);
        CHECK_FALSE(vLoaded.slots[1].stale);
        CHECK(vLoaded.slots[1].depth == -75);
    }

    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 1}, model::EffectType::Off));
    {
        const auto& vRemoved = lfoView(gui);
        CHECK_FALSE(hasTargetGroup(vRemoved, "FX2"));
        CHECK(vRemoved.slots[1].active);
        CHECK(vRemoved.slots[1].stale);
        CHECK(vRemoved.slots[1].label == "FX2 P1");
    }

    // Clearing slot T2 resets it cleanly.
    REQUIRE(gui.router().command({gui::cmd::kLfoClearTarget, 0, 1, 0}));
    CHECK_FALSE(lfoView(gui).slots[1].active);
    CHECK(bus.project().scenes[0].tracks[0].lfo.targets[1].destination.empty());
}

TEST_CASE("b3d app: Touch-to-Learn intercepts discoverable params, ignores lfo.*/non-target, disarms & toasts",
          "[app][lfo][learn][b3d]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    const std::uint16_t scope = gui.shell().state().trackScope(1);
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::Compressor));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 2}, model::EffectType::MultiModeFilter));

    REQUIRE(gui.shell().open("track.lfo"));
    gui::DrawList dl;
    double nowMs = 1000.0;
    gui.shell().frame(dl, nowMs);

    // Arm learn on T2 (slot 1).
    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 1, 1}));
    {
        const auto& v = lfoView(gui);
        CHECK(v.learnActive);
        CHECK(v.learnSlot == 1);
        CHECK(v.slots[1].learnArmed);
        CHECK_FALSE(v.slots[0].learnArmed);
    }

    // Touching lfo.speed or non-kLfoTarget track.mute is NOT intercepted; model mutates & learn stays armed.
    gui.shell().values().set("lfo.speed", scope, 55.0f);
    gui.shell().values().set("track.mute", scope, 1.0f);
    CHECK(bus.project().scenes[0].tracks[0].lfo.speed == Catch::Approx(55.0f));
    CHECK(bus.project().scenes[0].tracks[0].mute);
    CHECK(lfoView(gui).learnActive);

    // Touching send.amountB intercepts into T2 without mutating send.amountB, disarms, and shows toast.
    const int beforeSendB = bus.project().scenes[0].tracks[0].send.amountB;
    gui.shell().values().set("send.amountB", scope, 99.0f);
    CHECK(bus.project().scenes[0].tracks[0].send.amountB == beforeSendB);
    {
        const auto& slot = bus.project().scenes[0].tracks[0].lfo.targets[1];
        CHECK(slot.destination == "send.amountB");
        CHECK(slot.depth == 63);
        CHECK(slot.fxUnit == 0);
        CHECK(slot.clapParamId == 0u);
    }
    CHECK_FALSE(lfoView(gui).learnActive);
    dl.clear();
    gui.shell().frame(dl, nowMs += 100.0);
    CHECK(hasText(dl, "LFO T2 -> SEND B"));

    // After disarm, modifying send.amountB mutates the model normally.
    gui.shell().values().set("send.amountB", scope, 42.0f);
    CHECK(bus.project().scenes[0].tracks[0].send.amountB == 42);

    // Arm learn on T3 (slot 2) and touch FX3 knob key ("trk2.filter.cutoff") -> resolves to fx3.p1, fxUnit 2.
    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 1}));
    gui.shell().values().set("trk2.filter.cutoff", scope, 0.75f);
    {
        const auto& slot = bus.project().scenes[0].tracks[0].lfo.targets[2];
        CHECK(slot.destination == "fx3.p1");
        CHECK(slot.fxUnit == 2);
        CHECK(slot.clapParamId == 0u);
    }
    CHECK_FALSE(lfoView(gui).learnActive);

    // Arm learn on T4 (slot 3) and verify CLAP key canonicalization + LeaveGuard disarm.
    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 3, 1}));
    gui.shell().values().set("clap.fx.2.42", scope, 0.5f);
    {
        const auto& slot = bus.project().scenes[0].tracks[0].lfo.targets[3];
        CHECK(slot.destination == "clap.fx:2:42");
        CHECK(slot.fxUnit == 2);
        CHECK(slot.clapParamId == 42u);
    }
    CHECK_FALSE(lfoView(gui).learnActive);

    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 3, 1}));
    CHECK(lfoView(gui).learnActive);
    // Toggle off on same slot with c = -1 disarms cleanly.
    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 3, -1}));
    CHECK_FALSE(lfoView(gui).learnActive);

    // Re-arm and leave track.lfo -> LeaveGuard disarms learn mode.
    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 0, 1}));
    CHECK(lfoView(gui).learnActive);
    gui.shell().back();
    CHECK_FALSE(lfoView(gui).learnActive);
}

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
TEST_CASE("b3d app: Lfo auto-discover & TouchStripView layers with live CLAP instrument and FX plugins",
          "[app][lfo][touchstrip][clap][b3d]")
{
    namespace fs = std::filesystem;
    const TempDirGuard temp(fs::path(base::os::tempDirectory()) /
                            ("b3d-lfo-clap-" + std::to_string(base::os::processId())));
    const fs::path clapDir = temp.dir / "clap";
    const fs::path bundle = temp.dir / "Song.sixteen";
    fs::create_directories(clapDir);
    fs::create_directories(bundle);
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "effect.clap");

    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine{2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& pr) { engine.sync().apply(c, pr); });
    engine.sync().installProject(bus.project());

    app::PluginHost::Options opts;
    plugintest::setProbe(opts.scan, CLAP_PROBE_TOOL);
    opts.scan.workDir = temp.dir.string();
    opts.searchPaths = {clapDir.string()};
    opts.background = false;
    opts.autosaveMs = 1u << 30;
    opts.sessionFolder = (temp.dir / "session").string();
    auto plugins =
        std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, bus, [&bundle] { return bundle; }, opts);

    // Mount CLAP instrument on Track 0 and CLAP FX on Track FX3, Rack 0 FX1, and Send B FX1.
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                 base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}),
                                                 static_cast<double>(model::TrackType::Plugin)));
    REQUIRE(domain::plugins::setTrackPlugin(bus, 0, 0, "test.synth.clap", "Behaviour Synth"));
    REQUIRE(domain::selectChainFxPlugin(bus, 0, {domain::ChainTarget::Track, 0, 2}, "test.stereo", "Stereo gain", ""));
    REQUIRE(domain::selectChainFxPlugin(bus, 0, {domain::ChainTarget::Rack, 0, 0}, "test.stereo", "Stereo gain", ""));
    REQUIRE(domain::selectChainFxPlugin(bus, 0, {domain::ChainTarget::Send, 1, 0}, "test.stereo", "Stereo gain", ""));

    std::uint32_t nowMs = 0;
    for (int k = 0; k < 8; ++k)
    {
        for (int b = 0; b < 4; ++b)
            engine.engine().processBlock();
        plugins->frame(nowMs += 16, 0, 0);
    }
    REQUIRE(plugins->tracks().live(0, 0));
    REQUIRE(plugins->fx().live(0, engine::fxbank::insertSlot(0, 2)));
    REQUIRE(plugins->fx().live(0, engine::fxbank::rackSlot(0, 0)));
    REQUIRE(plugins->fx().live(0, engine::fxbank::sendBSlot(0)));

    app::AppContext ctx;
    ctx.plugins = plugins.get();
    app::GuiHost gui{bus, &engine, "", {}, ctx};

    // LFO auto-discover finds CLAP INST Gain (1) & Restart (2), hides read-only Velocity (5), finds FX3 Gain (42).
    const auto& lv = lfoView(gui);
    CHECK(hasTargetKey(lv, "clap.inst:1", "INST"));
    CHECK(hasTargetKey(lv, "clap.inst:2", "INST"));
    CHECK_FALSE(hasTargetKey(lv, "clap.inst:5"));
    CHECK(hasTargetKey(lv, "clap.fx:2:42", "FX3"));
    CHECK_FALSE(hasTargetGroup(lv, "FX2"));

    // Assign CLAP FX3 target via lfo.setTarget and verify metadata.
    const int fx3ClapIdx = findTargetIndex(lv, "clap.fx:2:42");
    REQUIRE(fx3ClapIdx > 0);
    REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 0, fx3ClapIdx}));
    const auto& slot0 = bus.project().scenes[0].tracks[0].lfo.targets[0];
    CHECK(slot0.destination == "clap.fx:2:42");
    CHECK(slot0.fxUnit == 2);
    CHECK(slot0.clapParamId == 42u);

    // Touch-to-Learn intercepts clap.track.1 into canonical clap.inst:1.
    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 1, 1}));
    gui.shell().values().set("clap.track.1", gui.shell().state().trackScope(1), 1.25f);
    const auto& slot1 = bus.project().scenes[0].tracks[0].lfo.targets[1];
    CHECK(slot1.destination == "clap.inst:1");
    CHECK(slot1.clapParamId == 1u);
    CHECK_FALSE(lfoView(gui).learnActive);

    // SystemArea TouchStripView tags CLAP extraTargets with exact layers 0/1/2.
    const auto& sv = stripView(gui);
    const std::string trackFxKey = "clap.fx." + std::to_string(engine::fxbank::insertSlot(0, 2)) + ".42";
    const std::string rackFxKey = "clap.fx." + std::to_string(engine::fxbank::rackSlot(0, 0)) + ".42";
    const std::string sendBFxKey = "clap.fx." + std::to_string(engine::fxbank::sendBSlot(0)) + ".42";
    int trackLayer = -1, instLayer = -1, rackLayer = -1, sendLayer = -1;
    for (const auto& t : sv.extraTargets)
    {
        if (t.key == "clap.track.1")
            instLayer = t.layer;
        else if (t.key == trackFxKey)
            trackLayer = t.layer;
        else if (t.key == rackFxKey)
            rackLayer = t.layer;
        else if (t.key == sendBFxKey)
            sendLayer = t.layer;
    }
    CHECK(instLayer == 0);
    CHECK(trackLayer == 0);
    CHECK(rackLayer == 1);
    CHECK(sendLayer == 2);
}
#endif

TEST_CASE("b3d app: FrameXyFx, Motion & SystemArea Two-Layer integration", "[app][xyfx][motion][touchstrip][b3d]")
{
    edit::CommandBus bus;
    app::EngineHost engine{2, 0, 44100.0};
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& pr) { engine.sync().apply(c, pr); });
    engine.sync().installProject(bus.project());
    app::GuiHost gui{bus, &engine, ""};

    gui::DrawList dl;
    double nowMs = 2000.0;

    // --- FrameXyFx target rack routing + rendered header + clamping + undo ---
    REQUIRE(gui.shell().open("xyfx"));
    gui.shell().frame(dl, nowMs);
    CHECK(bus.project().xyFx.targetRack == -1);
    CHECK(xyView(gui).targetRack == -1);
    CHECK(hasText(dl, "TARGET: MASTER"));

    REQUIRE(gui.router().command({gui::cmd::kXyFxSetTargetRack, 4, 0, 0}));
    CHECK_FALSE(gui.router().command({gui::cmd::kXyFxSetTargetRack, 4, 0, 0})); // unchanged no-op
    CHECK(bus.project().xyFx.targetRack == 4);
    CHECK(xyView(gui).targetRack == 4);
    dl.clear();
    gui.shell().frame(dl, nowMs += 100.0);
    CHECK(hasText(dl, "TARGET: R05"));

    REQUIRE(gui.router().command({gui::cmd::kXyFxSetTargetRack, 99, 0, 0}));
    CHECK(bus.project().xyFx.targetRack == base::kRacks - 1);
    dl.clear();
    gui.shell().frame(dl, nowMs += 100.0);
    CHECK(hasText(dl, "TARGET: R16"));

    REQUIRE(gui.router().command({gui::cmd::kXyFxSetTargetRack, -9, 0, 0}));
    CHECK(bus.project().xyFx.targetRack == -1);
    REQUIRE(bus.undo());
    CHECK(bus.project().xyFx.targetRack == base::kRacks - 1);

    // --- Motion Two-Layer switching + active Rack/Send FX discovery + rendered headers ---
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Rack, 0, 0}, model::EffectType::Compressor));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Send, 0, 0}, model::EffectType::SendDelay));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Send, 1, 0}, model::EffectType::Reverb));

    REQUIRE(gui.shell().open("track.motion"));
    dl.clear();
    gui.shell().frame(dl, nowMs += 100.0);
    CHECK(motionView(gui).layer == 0);
    CHECK(hasText(dl, "R01 T01 MOT"));

    REQUIRE(gui.router().command({gui::cmd::kMotionSetLayer, 1, 0, 0}));
    {
        const auto& mv = motionView(gui);
        CHECK(mv.layer == 1);
        CHECK(hasMotionKey(mv, "rack.volume", false));
        CHECK(hasMotionKey(mv, "rack.pan", false));
        CHECK(hasMotionKey(mv, "rack.send", false));
        CHECK(hasMotionKey(mv, "rack.sendB", false));
        CHECK(hasMotionKey(mv, "rack.fx1.p1", false, "RFX1:"));
    }
    dl.clear();
    gui.shell().frame(dl, nowMs += 100.0);
    CHECK(hasText(dl, "R01 MOT"));

    REQUIRE(gui.router().command({gui::cmd::kMotionSetLayer, 2, 0, 0}));
    {
        const auto& mv = motionView(gui);
        CHECK(mv.layer == 2);
        CHECK(hasMotionKey(mv, "project.sendVolume", false));
        CHECK(hasMotionKey(mv, "project.sendBVolume", false));
        CHECK(hasMotionKey(mv, "sendA.fx1.p1", false, "SA1:"));
        CHECK(hasMotionKey(mv, "sendB.fx1.p1", false, "SB1:"));
    }
    dl.clear();
    gui.shell().frame(dl, nowMs += 100.0);
    CHECK(hasText(dl, "SND MOT"));

    // Clamping boundaries on motion.setLayer.
    REQUIRE(gui.router().command({gui::cmd::kMotionSetLayer, 99, 0, 0}));
    CHECK(motionView(gui).layer == 2);
    REQUIRE(gui.router().command({gui::cmd::kMotionSetLayer, -4, 0, 0}));
    CHECK(motionView(gui).layer == 0);

    // --- SystemArea TouchStripView catalogue layer tagging ---
    const auto& sv = stripView(gui);
    bool foundTrack = false, foundRack = false, foundSend = false, foundMidi = false;
    for (const auto& t : sv.targets)
    {
        if (t.key == "send.amountB")
            foundTrack = (t.layer == 0);
        else if (t.key == "rack.volume")
            foundRack = (t.layer == 1);
        else if (t.key == "project.sendBVolume")
            foundSend = (t.layer == 2);
    }
    for (const auto& t : sv.extraTargets)
        if (t.key == "midi.cc.74")
            foundMidi = (t.layer == 0);
    CHECK(foundTrack);
    CHECK(foundRack);
    CHECK(foundSend);
    CHECK(foundMidi);
}
