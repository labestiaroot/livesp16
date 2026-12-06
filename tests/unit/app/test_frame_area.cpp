// The Frame area through app::UiRouter (no GUI, no engine): ARRANGER, SCENE MANAGER, MIXER / AFS and BPM/QUANTIZE
// commands reach the model as undoable domain edits, and their views read it back.
#include "app/EngineHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "gui/core/Feeds.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/arranger/ArrangerColumns.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/bpmquantize/BpmQuantizeView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "hal/Audio.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <vector>

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    Rig()
    {
        context.bus = &bus;
        app::registerFrameArea(router, context);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    template <class T>
    const T& view(std::string_view name)
    {
        const auto* v = static_cast<const T*>(router.view(name));
        REQUIRE(v != nullptr);
        return *v;
    }
    const model::Project& p() const { return bus.project(); }
};
} // namespace

TEST_CASE("Frame area: ARRANGER commands and view")
{
    Rig r;
    CHECK(r.view<gui::screens::ArrangerView>("arranger").rows.empty());
    REQUIRE(r.cmd("scene.queue", 2, 5)); // no engine: the selection changes at once
    CHECK(r.p().settings.currentScene == 2);
    REQUIRE(r.cmd("arranger.insertCurrent", 0));
    REQUIRE(r.cmd("arranger.append", 2, 4)); // END OF ARRANGEMENT, REPEAT turned to 4
    CHECK_FALSE(r.cmd("arranger.insertCurrent", 5)); // past the end
    REQUIRE(r.cmd("arranger.edit", 0, 3, 1255)); // BPM 125.5
    const auto& v = r.view<gui::screens::ArrangerView>("arranger");
    REQUIRE(v.rows.size() == 2);
    CHECK(v.rows[0].scene == 2);
    CHECK(v.rows[0].pattern == 5);
    CHECK(v.rows[0].bpm == 125.5f);
    CHECK(v.rows[1].repeats == 4);
    CHECK(v.rows[1].length16 == 4 * 16);
    CHECK(v.playing == -1);

    REQUIRE(r.cmd("arranger.copy", 1));
    CHECK(r.view<gui::screens::ArrangerView>("arranger").clipboardHasRow);
    REQUIRE(r.cmd("arranger.paste", 0));
    REQUIRE(r.cmd("arranger.move", 0, 2));
    REQUIRE(r.cmd("arranger.duplicate", 0));
    REQUIRE(r.cmd("arranger.delete", 0));
    CHECK(r.p().arrangement.sections.size() == 3);
    REQUIRE(r.cmd("arranger.clear"));
    CHECK(r.p().arrangement.sections.empty());
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().arrangement.sections.size() == 3);
    REQUIRE(r.cmd("edit.redo"));
    CHECK(r.p().arrangement.sections.empty());
    CHECK_FALSE(r.cmd("arranger.start", 0)); // no rows, no engine
}

TEST_CASE("Frame area: SCENE MANAGER commands and view")
{
    Rig r;
    auto p = model::newProject();
    p->scenes[0].patterns[0].cells[3][0].trig = model::Trig::Full;
    p->scenes[0].patterns[0].cells[3][9].trig = model::Trig::Full;
    r.bus.replaceProject(std::move(p));

    const auto& v = r.view<gui::screens::SceneManagerView>("sceneManager");
    const auto revision = v.revision;
    REQUIRE(v.scenes.size() == 16);
    CHECK(v.scenes[0].patterns[0].hasContent);
    CHECK(v.scenes[0].patterns[0].triggers[3] == ((1ull << 0) | (1ull << 9)));
    CHECK_FALSE(v.scenes[1].hasContent);

    REQUIRE(r.cmd("scene.copy", 0));
    REQUIRE(r.cmd("scene.paste", 4));
    CHECK(r.p().scenes[4].patterns[0].cells[3][9].trig == model::Trig::Full);
    CHECK_FALSE(r.cmd("pattern.paste", 1, 1)); // the clipboard holds a scene
    REQUIRE(r.cmd("pattern.copy", 0, 0));
    REQUIRE(r.cmd("pattern.paste", 1, 2));
    REQUIRE(r.cmd("pattern.swap", 1 * 16 + 2, 1 * 16 + 3));
    CHECK(r.p().scenes[1].patterns[3].cells[3][0].trig == model::Trig::Full);
    REQUIRE(r.cmd("steps.copy", 0, 3, (9 << 8) | 1));
    REQUIRE(r.cmd("steps.paste", 2 * 16, 7, 0));
    CHECK(r.p().scenes[2].patterns[0].cells[7][0].trig == model::Trig::Full);
    REQUIRE(r.cmd("steps.delete", 0, -1, (0 << 8) | 16));
    CHECK(r.p().scenes[0].patterns[0].cells[3][0].empty());
    REQUIRE(r.cmd("track.copy", 4, 3, 1));
    REQUIRE(r.cmd("track.paste", 5, 8, 1));
    CHECK(r.p().scenes[5].patterns[0].cells[8][9].trig == model::Trig::Full);
    REQUIRE(r.cmd("track.delete", 5, 8, 1));
    REQUIRE(r.cmd("scene.swap", 4, 6));
    REQUIRE(r.cmd("scene.delete", 6));
    CHECK_FALSE(r.cmd("scene.delete", 6)); // already the default

    v.setName(3, "CHORUS");
    CHECK(r.p().scenes[3].name == "CHORUS");
    const auto& after = r.view<gui::screens::SceneManagerView>("sceneManager");
    CHECK(after.revision != revision);
    CHECK(after.scenes[3].name == "CHORUS");
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().scenes[3].name.empty());
}

TEST_CASE("Frame area: MIXER, ANALOG FILTER and BPM/QUANTIZE")
{
    Rig r;
    auto p = model::newProject();
    p->sendFx.type = model::EffectType::Reverb;
    r.bus.replaceProject(std::move(p));
    const auto& m = r.view<gui::screens::MixerView>("mixer");
    CHECK(m.sendFx != "NONE");
    CHECK(m.masterFx == "NONE");
    REQUIRE(r.cmd("mixer.busPage", 1));
    CHECK(r.view<gui::screens::MixerView>("mixer").busPage == 1);

    auto& values = r.router.values();
    REQUIRE(values.spec("afs.drive") != nullptr);
    CHECK(values.get("afs.active", 0) == 0.0f);
    values.set("afs.active", 0, 1.0f);
    CHECK(r.p().settings.afs.enabled);
    values.set("afs.insertTrack", 0, 3.0f); // TRACK 3
    CHECK(r.p().settings.afs.sendTrack == 2);
    values.set("afs.insertOrder", 0, 1.0f);
    CHECK(r.p().settings.afs.routeMode == model::AfsRouteMode::Post);
    CHECK(r.p().settings.afs.sendMode == 1); // the stock send mode says POST FX too (import / export read it)
    CHECK(values.get("afs.insertOrder", 0) == 1.0f);
    CHECK(values.get("afs.processor", 0) == 0.0f); // EXTERNAL: the analog filter only
    values.set("afs.drive", 0, 300.0f); // no model field: the session keeps it
    CHECK(values.get("afs.drive", 0) == 300.0f);
    REQUIRE(r.bus.undo());
    CHECK(r.p().settings.afs.routeMode != model::AfsRouteMode::Post);

    const auto& b = r.view<gui::screens::BpmQuantizeView>("bpmQuantize");
    CHECK(b.recordQuantize == 3); // 1/16 = the default PAD QUANTIZE (STEP)
    REQUIRE(r.cmd("seq.recordQuantize", 0));
    CHECK(r.p().settings.padQuantize == model::QuantizeUnit::Off);
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").recordQuantize == 0);
    REQUIRE(r.cmd("seq.recordQuantize", 4)); // 1/8T: recorded on the 1/16 grid, shown as chosen
    CHECK(r.p().settings.padQuantize == model::QuantizeUnit::Step);
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").recordQuantize == 4);
    CHECK_FALSE(r.cmd("seq.recordQuantize", 9));
    REQUIRE(r.cmd("transport.metronome", 1));
    CHECK(r.view<gui::screens::BpmQuantizeView>("bpmQuantize").metronome);
    CHECK_FALSE(r.cmd("transport.nudge", 1)); // no engine
}

TEST_CASE("Frame area: ANALOG FILTER settings reach the engine's slot (scene images), DRIVE and MEASURE too")
{
    app::EngineHost host(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    app::AppContext context;
    context.bus = &bus;
    context.engine = &host;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& values = router.values();
    auto& slot = host.engine().analogFilter();
    const auto blocks = [&host](int n) {
        for (int i = 0; i < n; ++i)
            host.engine().processBlock();
    };
    blocks(2);
    CHECK_FALSE(slot.active());

    values.set("afs.active", 0, 1.0f);
    blocks(8); // the image arrives at a block start, then the 128-sample dip
    CHECK(slot.active());
    CHECK(slot.route() == engine::afs::Route::Master);
    values.set("afs.insertTrack", 0, 5.0f); // TRACK 5
    values.set("afs.insertOrder", 0, 1.0f);
    blocks(8);
    CHECK(slot.route() == engine::afs::Route::TrackPostFx);
    CHECK(slot.track() == 4);
    REQUIRE(bus.undo()); // undo reaches the engine the same way
    blocks(8);
    CHECK(slot.route() == engine::afs::Route::TrackPreFx);

    // No loop on this device (2 outputs, no inputs): MEASURE fails, LOOP says so.
    CHECK(values.get("afs.loop", 0) == 0.0f);
    values.set("afs.ping", 0, 1.0f);
    blocks(2);
    CHECK(host.engine().analogFilter().measuredLatency() == -1);
    CHECK(values.get("afs.latency", 0) == 0.0f); // the feed is published by process(), not by processBlock()
}

TEST_CASE("EngineHost: on a computer, AFS SEND / AFS RETURN put the analog filter loop on the interface's pairs")
{
    constexpr int kOut = 8, kIn = 4, kFrames = 256;
    app::EngineHost host(kOut, kIn, 44100.0);
    host.engine().analogFilter().setConfig({.active = true, .track = -1}); // MASTER through the loop
    std::vector<std::vector<float>> outs(kOut, std::vector<float>(kFrames)), ins(kIn, std::vector<float>(kFrames));
    for (auto& c : ins[2]) // pair 2 = device inputs 3/4: the filter's return
        c = 0.25f;
    for (auto& c : ins[3])
        c = 0.25f;
    std::vector<float*> outPtr;
    std::vector<const float*> inPtr;
    for (auto& o : outs)
        outPtr.push_back(o.data());
    for (auto& i : ins)
        inPtr.push_back(i.data());
    hal::AudioIO io;
    io.outputs = outPtr;
    io.inputs = inPtr;
    io.frames = kFrames;
    const auto periods = [&](int n) {
        for (int k = 0; k < n; ++k)
            host.process(io);
    };
    periods(8);
    CHECK_FALSE(host.feed().afsLoop); // OFF / OFF: no loop, the master passes
    CHECK(outs[0].back() == 0.0f);

    host.setLoopPairs(4, 2); // AFS SEND 7/8 (instead of ASSIGN 7/8), AFS RETURN 3/4
    periods(8);
    CHECK(host.feed().afsLoop);
    CHECK(host.feed().afsLooping);
    CHECK(outs[0].back() == 0.25f); // MAIN = the return
    CHECK(outs[6].back() == 0.0f);  // the send: the (silent) master
    host.setLoopPairs(5, 2);         // a pair the device does not have: no loop
    periods(8);
    CHECK_FALSE(host.feed().afsLoop);
}

namespace
{
class FakeAnalogLoop final : public hal::AnalogLoop
{
public:
    void selectLoop() override { ++selectLoopCalls; }
    void setLimiter(bool on) override { limiterCalls.push_back(on); }
    void setHighpassCv(std::uint16_t value12bit) override { lastHpCv = value12bit; }

    int selectLoopCalls = 0;
    std::vector<bool> limiterCalls;
    std::uint16_t lastHpCv = 0;
};
} // namespace

TEST_CASE("Frame area: audio.hwLimiter (IC5202) propagates true/false to hal::AnalogLoop::setLimiter")
{
    app::EngineHost host(2, 0, 44100.0);
    app::SettingsValues settings;
    edit::CommandBus bus;
    FakeAnalogLoop analogLoop;
    app::AppContext context;
    context.bus = &bus;
    context.engine = &host;
    context.settings = &settings;
    context.analogLoop = &analogLoop;
    app::UiRouter router;
    app::registerFrameArea(router, context);

    REQUIRE(settings.spec(domain::system::kHwLimiterKey) != nullptr);
    CHECK(settings.get(domain::system::kHwLimiterKey, 0) == 1.0f);

    router.frame(0.0);
    CHECK(analogLoop.selectLoopCalls == 1);
    REQUIRE(analogLoop.limiterCalls == std::vector<bool> {true});

    // Unchanged setting does not re-send setLimiter.
    router.frame(16.0);
    CHECK(analogLoop.selectLoopCalls == 1);
    CHECK(analogLoop.limiterCalls.size() == 1);

    settings.set(domain::system::kHwLimiterKey, 0, 0.0f);
    router.frame(32.0);
    REQUIRE(analogLoop.limiterCalls == std::vector<bool> {true, false});

    settings.set(domain::system::kHwLimiterKey, 0, 1.0f);
    router.frame(48.0);
    REQUIRE(analogLoop.limiterCalls == std::vector<bool> {true, false, true});

    // transport.nudge and transport.nudgeReset dispatch through FrameArea when engine is present.
    CHECK(router.command({"transport.nudge", 1}));
    CHECK(router.command({"transport.nudgeReset", 0}));
    host.engine().processBlock();
    CHECK(host.engine().midi().nudgeOffset() == 0.0);
}

namespace
{
class RecordingHost final : public gui::ScreenHost
{
public:
    explicit RecordingHost(gui::ParamSource& s) : source_(s) {}
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return source_; }
    const gui::ScreenSpec& current() const override { return page_; }

    gui::UiState ui {};
    std::vector<std::string> toasts;

private:
    gui::ParamSource& source_;
    gui::EngineFeeds feeds_;
    gui::ScreenSpec page_ {};
};
} // namespace

TEST_CASE("Frame area: unsavedTake guard blocks track/scene copy and shows toast")
{
    Rig r;
    RecordingHost host(r.router.values());
    r.context.host = &host;
    r.router = app::UiRouter();
    app::registerFrameArea(r.router, r.context);

    auto p = model::newProject();
    p->scenes[0].name = "LIVE";
    p->scenes[0].tracks[2].volume = 81;
    p->scenes[0].tracks[3].volume = 72;
    p->scenes[0].patterns[0].cells[2][0].trig = model::Trig::Full;
    p->scenes[2].tracks[4].volume = 66;
    r.bus.replaceProject(std::move(p));

    host.ui.scene = 1; // 1-based -> scene index 0
    host.ui.tracks[2].unsavedTake = true;

    CHECK_FALSE(r.cmd("track.copy", 0, 2, 1));
    CHECK_FALSE(r.cmd("track.copyTo", 0 * base::kTracks + 2, 1 * base::kTracks + 5, 1));
    CHECK_FALSE(r.cmd("track.copyToScenes", 0 * base::kTracks + 2, 1 << 3, 1));
    CHECK_FALSE(r.cmd("scene.copy", 0));
    CHECK_FALSE(r.cmd("scene.copyTo", 0, 1));
    REQUIRE(host.toasts.size() == 5);
    for (const auto& t : host.toasts)
        CHECK(t == "Save temporary take before copying");
    CHECK(r.p().scenes[1].tracks[5].volume == 100);
    CHECK(r.p().scenes[3].tracks[2].volume == 100);
    CHECK(r.p().scenes[1].name.empty());

    // An unsavedTake on scene 1 does NOT block copying another scene (scene 3) or another track on scene 1.
    host.toasts.clear();
    REQUIRE(r.cmd("track.copyTo", 0 * base::kTracks + 3, 1 * base::kTracks + 3, 0));
    REQUIRE(r.cmd("scene.copy", 2));
    CHECK(r.p().scenes[2].tracks[4].volume == 66);
    CHECK(host.toasts.size() == 1);
    CHECK(host.toasts[0] == "Copied R01>T04 -> R02>T04");
}

TEST_CASE("Frame area: track.copyTo, track.copyToScenes, scene.copyTo and track.paste AFS notice toasts")
{
    Rig r;
    RecordingHost host(r.router.values());
    r.context.host = &host;
    r.router = app::UiRouter();
    app::registerFrameArea(r.router, r.context);

    auto p = model::newProject();
    p->scenes[0].name = "A";
    p->scenes[0].tracks[2].volume = 79;
    p->scenes[0].tracks[4].volume = 61;
    p->scenes[0].patterns[0].cells[2][0].trig = model::Trig::Full;
    p->settings.afs = model::AfsSettings {true, model::AfsRouteMode::Pre, 0, 2, model::AfsTargetKind::Track, 0, {}};
    p->scenes[3].tracks[2].volume = 55;
    r.bus.replaceProject(std::move(p));

    // track.copyTo where source owns AFS -> toast carries "(AFS bypassed)" and preserves source AFS.
    REQUIRE(r.cmd("track.copyTo", 0 * base::kTracks + 2, 2 * base::kTracks + 4, 1));
    CHECK(host.toasts.back() == "Copied R01>T03 -> R03>T05 (AFS bypassed)");
    CHECK(r.p().scenes[2].tracks[4].volume == 79);
    CHECK(r.p().settings.afs.sendTrack == 2); // source AFS preserved

    // Invalid track.copyTo bounds / same slot
    CHECK_FALSE(r.cmd("track.copyTo", -1, 5, 1));
    CHECK_FALSE(r.cmd("track.copyTo", 0, base::kScenes * base::kTracks, 1));
    CHECK_FALSE(r.cmd("track.copyTo", 5, 5, 1));

    // track.copyToScenes: singular and plural + AFS notice + source bit stripped
    CHECK_FALSE(r.cmd("track.copyToScenes", 0 * base::kTracks + 2, 1 << 0, 1)); // only source bit -> empty targetMask
    CHECK_FALSE(r.cmd("track.copyToScenes", 0 * base::kTracks + 2, 0, 1));
    REQUIRE(r.cmd("track.copyToScenes", 0 * base::kTracks + 2, (1 << 0) | (1 << 4), 1));
    CHECK(host.toasts.back() == "Copied R01>T03 to 1 scene (AFS bypassed)");
    REQUIRE(r.cmd("track.copyToScenes", 0 * base::kTracks + 2, (1 << 5) | (1 << 6), 1));
    CHECK(host.toasts.back() == "Copied R01>T03 to 2 scenes (AFS bypassed)");

    // Non-AFS source into target scenes without AFS -> clean plural toast without AFS notice.
    REQUIRE(r.cmd("track.copyToScenes", 0 * base::kTracks + 4, (1 << 7) | (1 << 8), 0));
    CHECK(host.toasts.back() == "Copied R01>T05 to 2 scenes");
    // Paste non-AFS clipboard track onto AFS-owning S0 T2 -> "AFS bypassed on destination track"!
    REQUIRE(r.cmd("track.copy", 0, 3, 1));
    REQUIRE(r.cmd("track.paste", 0, 2, 1));
    CHECK(host.toasts.back() == "AFS bypassed on destination track");
    CHECK_FALSE(r.p().settings.afs.enabled);

    // scene.copyTo toast and refusals
    CHECK_FALSE(r.cmd("scene.copyTo", 0, 0));
    CHECK_FALSE(r.cmd("scene.copyTo", -1, 1));
    CHECK_FALSE(r.cmd("scene.copyTo", 0, base::kScenes));
    REQUIRE(r.cmd("scene.copyTo", 0, 10));
    CHECK(host.toasts.back() == "Copied SCENE 01 -> SCENE 11");
    CHECK(r.p().scenes[10].name == "A");
}

TEST_CASE("WF-MR-08: arranger.setRackMask (R01+R03, SINGLE 0, ALL 0xFFFF) with 1-step Undo/Redo",
          "[app][multirack][wf08]")
{
    Rig r;
    REQUIRE(r.cmd("arranger.append", 0, 0));
    REQUIRE(r.cmd("arranger.append", 2, 4));
    REQUIRE(r.view<gui::screens::ArrangerView>("arranger").rows.size() == 2);

    // 1. Set R01 + R03 mask (0x0005), ALL (0xFFFF), and Single-Scene (0).
    REQUIRE(r.cmd("arranger.setRackMask", 0, 0x0005));
    CHECK(r.p().arrangement.sections[0].rackMask == 0x0005u);
    CHECK(r.view<gui::screens::ArrangerView>("arranger").rows[0].rackMask == 0x0005u);
    char buf[24] {};
    CHECK(gui::screens::formatRackMask(0x0005u, buf, sizeof buf) == "R01+R03");

    REQUIRE(r.cmd("arranger.setRackMask", 0, 0xFFFF));
    CHECK(r.p().arrangement.sections[0].rackMask == 0xFFFFu);
    CHECK(gui::screens::formatRackMask(0xFFFFu, buf, sizeof buf) == "ALL");

    REQUIRE(r.cmd("arranger.setRackMask", 0, 0));
    CHECK(r.p().arrangement.sections[0].rackMask == 0u);
    CHECK(gui::screens::formatRackMask(0u, buf, sizeof buf) == "--");

    // 2. 1-step Undo/Redo restores prior rackMask faithfully.
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().arrangement.sections[0].rackMask == 0xFFFFu);
    REQUIRE(r.cmd("edit.undo"));
    CHECK(r.p().arrangement.sections[0].rackMask == 0x0005u);
    REQUIRE(r.cmd("edit.redo"));
    CHECK(r.p().arrangement.sections[0].rackMask == 0xFFFFu);

    // 3. Out-of-range row indices are rejected cleanly.
    CHECK_FALSE(r.cmd("arranger.setRackMask", -1, 0x0001));
    CHECK_FALSE(r.cmd("arranger.setRackMask", 99, 0x0001));
}

TEST_CASE("WF-MR-09: AFS targetKind/targetRack/moveOwner transfers Master -> Rack -> Track across Racks cleanly",
          "[app][multirack][wf09]")
{
    app::EngineHost host(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&host](const edit::ChangeSet& c, const model::Project& p) { host.sync().apply(c, p); });
    FakeAnalogLoop analogLoop;
    app::AppContext context;
    context.bus = &bus;
    context.engine = &host;
    context.analogLoop = &analogLoop;
    app::UiRouter router;
    app::registerFrameArea(router, context);

    auto& values = router.values();
    auto& slot = host.engine().analogFilter();
    const auto blocks = [&host](int n) {
        for (int i = 0; i < n; ++i)
            host.engine().processBlock();
    };
    router.frame(0.0);
    CHECK(analogLoop.selectLoopCalls == 1);

    // Assign AFS to Rack 3 (index 2).
    values.set("afs.active", 0, 1.0f);
    values.set("afs.targetKind", 0, 1.0f); // Rack
    values.set("afs.targetRack", 0, 2.0f); // R03
    blocks(8);
    CHECK(bus.project().settings.afs.enabled);
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(bus.project().settings.afs.targetRack == 2);
    CHECK(slot.active());
    CHECK(slot.targetKind() == model::AfsTargetKind::Rack);
    CHECK(slot.targetRack() == 2);

    // Atomic afs.moveOwner -> Track R02>T05 (kind=2, rack=1, track1=5).
    REQUIRE(router.command({"afs.moveOwner", 2, 1, 5}));
    blocks(8);
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Track);
    CHECK(bus.project().settings.afs.targetRack == 1);
    CHECK(bus.project().settings.afs.sendTrack == 4);
    CHECK(slot.targetKind() == model::AfsTargetKind::Track);
    CHECK(slot.targetRack() == 1);
    CHECK(slot.track() == 4);

    // Undo restores Rack 3 owner without reopening analogLoop.
    REQUIRE(bus.undo());
    blocks(8);
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(bus.project().settings.afs.targetRack == 2);
    CHECK(analogLoop.selectLoopCalls == 1);
}
