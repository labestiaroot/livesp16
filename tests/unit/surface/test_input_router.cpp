// surface::InputRouter with PadModes, StepKeys, KeyChords and the encoder acceleration, over a real engine and a fake
// shell: what each control does in each mode, what reaches the shell, and the chords of plan §12.3 / A p.89.
// Covers PAD-001/004/006/007, SCN-011/020/021/027, SEQ-040, UI-104, A p.23, p.89.
#include "surface/InputRouter.h"

#include "base/rt/RealtimeContract.h"
#include "domain/PadTriggers.h"
#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
using domain::PadMode;
using surface::Destination;

namespace
{
struct FakeShell final : surface::ShellPort
{
    std::vector<hal::ControlEvent> forwarded;
    std::vector<Destination> opened;
    int backs = 0, ejects = 0, bootmenuExits = 0, selected = 0;
    std::uint32_t capture = 0;
    long long steps = 0;
    Destination showingNow = Destination::SetSlice;
    bool showingAny = false;
    std::vector<int> hits;

    void forward(const hal::ControlEvent& e, double) override { forwarded.push_back(e); }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int bar = 0;
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    int entry = 0;
    int stepEntry() const override { return entry; }
    void trackHit(int t, double) override { hits.push_back(t); }
    bool showing(Destination d) const override { return showingAny && showingNow == d; }
    void open(Destination d) override
    {
        opened.push_back(d);
        showingAny = true;
        showingNow = d;
    }
    void back() override
    {
        ++backs;
        showingAny = false;
    }
    std::uint32_t captures() const override { return capture; }
    long long knobSteps(int) const override { return steps; }
    bool lockable = true;
    bool knobLockable(int) const override { return lockable; }
    void safeEject() override { ++ejects; }
    void exitToBootmenu() override { ++bootmenuExits; }
    bool inScene = false, inTrack = false, inMix = false;
    int focusSceneIdx = -1;
    int scopeMode = 0;
    int sceneViewOpens = 0, togglePatternEdits = 0, mixerToggles = 0, scopeCycles = 0;
    std::vector<int> openedScenesInMixerOrView;
    std::vector<std::pair<int, int>> openedTrackViews;
    std::vector<int> openedSeqScenes;
    std::vector<std::pair<int, int>> openedTrackPatEditors;
    std::vector<std::tuple<int, int, int>> openedTrackPatterns;

    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    bool inMixer() const override { return inMix; }
    void openSceneView() override
    {
        ++sceneViewOpens;
        inScene = true;
    }
    void openSceneInMixerOrSceneView(int s) override
    {
        focusSceneIdx = s;
        openedScenesInMixerOrView.push_back(s);
        if (! inMix)
            inScene = true;
    }
    void openTrackView(int s, int t) override
    {
        focusSceneIdx = s;
        selected = t;
        inScene = false;
        inTrack = true;
        openedTrackViews.emplace_back(s, t);
    }
    void openSequenceForScene(int s) override
    {
        focusSceneIdx = s;
        openedSeqScenes.push_back(s);
    }
    void openPatternEditorForTrack(int s, int t) override
    {
        focusSceneIdx = s;
        selected = t;
        openedTrackPatEditors.emplace_back(s, t);
    }
    void openTrackPattern(int s, int t, int p) override
    {
        focusSceneIdx = s;
        selected = t;
        openedTrackPatterns.emplace_back(s, t, p);
    }
    void toggleContextualPatternEditor() override { ++togglePatternEdits; }
    int patternScope() const override { return scopeMode; }
    void cyclePatternScope() override
    {
        scopeMode = (scopeMode + 1) % 3;
        ++scopeCycles;
    }
    void openMixerOrToggleLayer() override { ++mixerToggles; }

    bool forwardedControl(Control c) const
    {
        for (const auto& e : forwarded)
            if (e.control == c)
                return true;
        return false;
    }
};

void runBlocks(engine::Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

struct Rig
{
    std::unique_ptr<engine::Engine> engine = []
    {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig{});
        return e;
    }();
    engine::bridge::EngineBridge bridge{*engine};
    edit::CommandBus bus;
    domain::Performer perf{bus, &bridge};
    FakeShell shell;
    surface::InputRouter router{perf, shell};
    double now = 1000.0;

    void ev(Kind k, Control c, int value = 100, std::uint8_t source = hal::kSourceKeyboard)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = source;
        router.handle(e, now);
    }
    void press(Control c, int v = 100) { ev(Kind::Press, c, v); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void tap(Control c, int v = 100)
    {
        press(c, v);
        release(c);
    }
    // The On notes the engine applied in one block.
    std::vector<int> playedTracks()
    {
        runBlocks(*engine, 1);
        std::vector<int> out;
        for (const auto& n : engine->router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
                out.push_back(n.track);
        return out;
    }
    const model::Track& track(int s, int t) const
    {
        return bus.project().scenes[static_cast<std::size_t>(s)].tracks[static_cast<std::size_t>(t)];
    }
    const model::Track& track(int t) const { return track(0, t); }
    const model::RackBus& rackBus(int s) const { return bus.project().scenes[static_cast<std::size_t>(s)].bus; }
};
} // namespace

TEST_CASE("key chords: the first matching row in its context")
{
    using surface::ChordAction;
    using surface::ChordContext;
    const auto find = [](Control c, std::uint8_t held, PadMode m = PadMode::Play, std::uint32_t cap = 0)
    {
        ChordContext ctx;
        ctx.held = held;
        ctx.mode = m;
        ctx.captures = cap;
        const auto* ch = surface::findChord(c, ctx);
        return ch != nullptr ? static_cast<int>(ch->action) : -1;
    };
    CHECK(find(Control::Scene, surface::kHeldShift) == int(ChordAction::SceneManager));
    CHECK(find(Control::Scene, surface::kHeldNone) == -1);
    CHECK(find(Control::PadModeScale, surface::kHeldShift) == -1); // SHIFT + an unlit SCALE: the mode key
    CHECK(find(Control::PadModeScale, surface::kHeldShift, PadMode::Scale) == int(ChordAction::SetScale));
    CHECK(find(Control::PadModeSlice, surface::kHeldShift, PadMode::Slice) == int(ChordAction::SetSlice));
    CHECK(find(Control::PadModeTrack, surface::kHeldShift) == int(ChordAction::LiveSampling));
    CHECK(find(Control::Rec, surface::kHeldShift) == int(ChordAction::UndoRecordingPass));
    CHECK(find(Control::Rec, surface::kHeldShift, PadMode::Play, surface::kCaptureRec) == -1);
    CHECK(find(Control::Pad3, surface::kHeldShift) == int(ChordAction::PauseTrack));
    CHECK(find(Control::Pad3, surface::kHeldShift, PadMode::Mute) == int(ChordAction::MuteOthers));
    CHECK(find(Control::Pad3, surface::kHeldMute) == int(ChordAction::Solo));
    CHECK(find(Control::Pad3, surface::kHeldMute | surface::kHeldShift) == int(ChordAction::MuteOthers));
    CHECK(find(Control::Pad3, surface::kHeldPattern) == -1);
    CHECK(find(Control::Pad3, surface::kHeldPattern | surface::kHeldShift) == int(ChordAction::ClearTriggers));
    CHECK(find(Control::Pad3, surface::kHeldNone) == -1);
    CHECK(find(Control::Pattern, surface::kHeldShift) == int(ChordAction::PatternLength));
    CHECK(find(Control::Back, surface::kHeldShift) == int(ChordAction::Undo));
    CHECK(find(Control::Home, surface::kHeldShift) == int(ChordAction::RedoOrUtility));
    CHECK(find(Control::UsbStop, surface::kHeldShift) == int(ChordAction::ExitToBootmenu));
    CHECK(find(Control::UsbStop, surface::kHeldNone) == int(ChordAction::SafeEject));
    for (const auto& ch : surface::kChords)
        CHECK_FALSE(ch.source.empty()); // every row names its source
}

TEST_CASE("PLAY mode: a pad plays and selects its track; releases always reach the engine")
{
    Rig r;
    r.press(Control::Pad5, 90);
    CHECK(r.shell.selected == 4);
    CHECK(r.playedTracks() == std::vector<int>{4});
    CHECK(r.shell.hits == std::vector<int>{4});
    r.release(Control::Pad5);
    CHECK(r.bridge.dropped() == 0);
    CHECK(r.shell.forwarded.empty()); // the pads are the surface's
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().selected == 4);
}

TEST_CASE("TRACK mode selects and plays; MUTE mode toggles mutes; the lit key turns its mode off (UI-104)")
{
    // Focused Rack (State 1): MUTE + pad toggles Track mute in editScene.
    Rig r;
    r.shell.focusSceneIdx = 0;
    r.tap(Control::PadModeTrack);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.press(Control::Pad3);
    CHECK(r.shell.selected == 2);
    CHECK(r.playedTracks() == std::vector<int>{2}); // a fill across the tracks with the strip's REPEAT
    r.release(Control::Pad3);
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Mute);
    r.tap(Control::Pad7);
    CHECK(r.track(6).mute);
    r.tap(Control::Pad7);
    CHECK_FALSE(r.track(6).mute);
    r.press(Control::Shift);
    r.tap(Control::Pad2); // SHIFT + pad in MUTE mode: the others
    r.release(Control::Shift);
    CHECK_FALSE(r.track(1).mute);
    CHECK(r.track(0).mute);
    CHECK(r.track(15).mute);
    CHECK(r.playedTracks().empty());
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Play);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().mode == engine::notes::PadMode::Play);

    // Global Rack View (State 0: focusSceneIdx == -1 AND a Global surface — SSOT-08 isGlobalRackView, the Home
    // scene grid here): MUTE + pad toggles RackBus mute; SHIFT + pad mutes other Racks.
    Rig g;
    REQUIRE(g.shell.focusSceneIdx == -1);
    g.shell.inScene = true;
    REQUIRE(surface::isGlobalRackView(g.shell));
    g.tap(Control::PadModeMute);
    CHECK(g.router.pads().mode() == PadMode::Mute);
    g.tap(Control::Pad7);
    CHECK(g.rackBus(6).mute);
    CHECK_FALSE(g.track(6).mute);
    g.tap(Control::Pad7);
    CHECK_FALSE(g.rackBus(6).mute);
    g.press(Control::Shift);
    g.tap(Control::Pad2);
    g.release(Control::Shift);
    CHECK_FALSE(g.rackBus(1).mute);
    CHECK(g.rackBus(0).mute);
    CHECK(g.rackBus(15).mute);
    CHECK(g.playedTracks().empty());
    g.tap(Control::PadModeMute);
    CHECK(g.router.pads().mode() == PadMode::Play);
}

TEST_CASE("MUTE held: the pads toggle solos and the release restores the mode the press found")
{
    // Focused Rack (State 1): Hold MUTE + pad toggles Track solo.
    Rig r;
    r.shell.focusSceneIdx = 0;
    r.tap(Control::PadModeTrack);
    r.press(Control::PadModeMute);
    CHECK(r.router.pads().muteHeld());
    r.tap(Control::Pad4);
    CHECK(r.track(3).solo);
    CHECK(r.playedTracks().empty());
    r.release(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Track);
    // MUTE pressed and released alone: a mode key press
    r.tap(Control::PadModeMute);
    CHECK(r.router.pads().mode() == PadMode::Mute);

    // Global Rack View (State 0: focusSceneIdx == -1 AND a Global surface — SSOT-08 isGlobalRackView, the Home
    // scene grid here): Hold MUTE + pad toggles RackBus solo.
    Rig g;
    REQUIRE(g.shell.focusSceneIdx == -1);
    g.shell.inScene = true;
    REQUIRE(surface::isGlobalRackView(g.shell));
    g.tap(Control::PadModeTrack);
    g.press(Control::PadModeMute);
    CHECK(g.router.pads().muteHeld());
    g.tap(Control::Pad4);
    CHECK(g.rackBus(3).solo);
    CHECK_FALSE(g.track(3).solo);
    CHECK(g.playedTracks().empty());
    g.release(Control::PadModeMute);
    CHECK(g.router.pads().mode() == PadMode::Track);
}

TEST_CASE("SLICE is refused on a MIDI track and ends when one becomes selected (manual p.49)")
{
    Rig r;
    r.bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{2}), 2.0));
    r.shell.selected = 2;
    r.tap(Control::PadModeSlice);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.shell.selected = 0;
    r.tap(Control::PadModeSlice);
    CHECK(r.router.pads().mode() == PadMode::Slice);
    // The bridge drains live notes before messages: the pad state reaches the engine a block before the pad (the
    // frame tick posts the selection made on the screen long before a hit in practice).
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    r.press(Control::Pad9); // SLICE: the pad plays the selected track, the selection stays
    CHECK(r.shell.selected == 0);
    CHECK(r.playedTracks() == std::vector<int>{0});
    r.release(Control::Pad9);
    r.shell.selected = 2; // selected on the screen
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
}

TEST_CASE("PAD MODE SELECT RESPONSE OVER 1sec: a mode key must be held (PAD-007)")
{
    Rig r;
    surface::SurfaceOptions o;
    o.modeHoldMs = 1000;
    r.router.setOptions(o);
    r.press(Control::PadModeTrack);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.release(Control::PadModeTrack); // too short: nothing
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
    r.press(Control::PadModeTrack);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Track);
    r.release(Control::PadModeTrack);
}

TEST_CASE("transport keys drive the performer; a screen that takes REC gets it")
{
    Rig r;
    r.tap(Control::Play);
    CHECK(r.perf.transport() == domain::TransportState::Playing);
    r.tap(Control::Stop);
    CHECK(r.perf.transport() == domain::TransportState::Stopped);
    r.tap(Control::Rec);
    CHECK(r.perf.recArmed());
    r.shell.capture = surface::kCaptureRec;
    r.tap(Control::Rec);
    CHECK(r.perf.recArmed());
    CHECK(r.shell.forwardedControl(Control::Rec));
    CHECK_FALSE(r.shell.forwardedControl(Control::Play));
}

TEST_CASE("SHIFT chords open screens; SHIFT + SCENE again closes SCENE MANAGER")
{
    Rig r;
    r.press(Control::Shift);
    CHECK(r.shell.forwardedControl(Control::Shift)); // the shell's FINE
    r.tap(Control::Scene);
    REQUIRE(r.shell.opened.size() == 1);
    CHECK(r.shell.opened[0] == Destination::SceneManager);
    r.tap(Control::Scene);
    CHECK(r.shell.backs == 1);
    r.tap(Control::PadModeTrack);
    CHECK(r.shell.opened.back() == Destination::LiveSampling);
    CHECK(r.router.pads().mode() == PadMode::Play); // the chord is not a mode key press
    r.tap(Control::Home);
    CHECK_FALSE(r.shell.forwardedControl(Control::Home)); // SHIFT + HOME: RedoOrUtility
    r.release(Control::Shift);
    r.tap(Control::PadModeScale);
    r.press(Control::Shift);
    r.tap(Control::PadModeScale); // SHIFT + lit SCALE
    CHECK(r.shell.opened.back() == Destination::SetScale);
    CHECK(r.router.pads().mode() == PadMode::Scale);
    r.release(Control::Shift);
    CHECK_FALSE(r.engine->router().padState().shift);
}

TEST_CASE("SHIFT + pad pauses that track: the note goes to the engine with SHIFT held, nothing is selected")
{
    Rig r;
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->router().padState().shift);
    r.press(Control::Pad6);
    CHECK(r.shell.selected == 0);
    r.release(Control::Pad6);
    r.release(Control::Shift);
}

TEST_CASE("PATTERN v4.4: clean tap toggles editor; Hold PATTERN+STEP switches scoped pattern; SHIFT+PATTERN+PAD clears "
          "triggers")
{
    Rig r;
    // Clean tap PATTERN -> contextual pattern editor toggle (does not enter legacy KeyMode::Pattern).
    r.tap(Control::Pattern);
    CHECK(r.shell.togglePatternEdits == 1);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);

    // Hold PATTERN + STEP 4 -> scoped pattern switch (Global by default).
    r.press(Control::Pattern);
    r.tap(Control::Step4);
    r.release(Control::Pattern);
    runBlocks(*r.engine, 2);
    const auto f = r.engine->uiFeed();
    r.perf.observe(f.playing, f.scene, f.pattern, f.blocks);
    CHECK(r.perf.currentPattern() == 3);
    CHECK(r.shell.forwarded.empty()); // the step keys were PATTERN hold's
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);

    // Bare PATTERN + PAD 6 (without SHIFT) MUST NOT clear triggers; it opens SEQ for Scene 5 on release and silences
    // pads.
    r.perf.setStepTrigger(0, 3, 5, 0, true);
    r.perf.setStepTrigger(5, 3, 5, 0, true);
    REQUIRE(r.perf.stepTrig(0, 3, 5, 0) == 1);
    REQUIRE(r.perf.stepTrig(5, 3, 5, 0) == 1);
    r.press(Control::Pattern);
    r.tap(Control::Pad6);
    r.release(Control::Pattern);
    CHECK(r.perf.stepTrig(0, 3, 5, 0) == 1);
    CHECK(r.shell.openedSeqScenes == std::vector<int>{5});
    CHECK(r.playedTracks().empty());

    // SHIFT + PATTERN + PAD 6 clears triggers on focused Scene 5 cleanly without touching Scene 0 or triggering pad
    // audio.
    r.press(Control::Shift);
    r.press(Control::Pattern);
    r.tap(Control::Pad6);
    r.release(Control::Pattern);
    r.release(Control::Shift);
    CHECK(r.perf.stepTrig(5, 3, 5, 0) == 0);
    CHECK(r.perf.stepTrig(0, 3, 5, 0) == 1);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
    CHECK(r.playedTracks().empty());
}

TEST_CASE("SCENE v4.4: clean tap opens/resets SceneView; Hold SCENE+PAD jumps silently; Hold SCENE+STEP launches scene")
{
    Rig r;
    // Clean tap SCENE opens SceneView.
    r.tap(Control::Scene);
    CHECK(r.shell.sceneViewOpens == 1);
    CHECK(r.shell.inScene);

    // Hold SCENE + STEP 3 launches scene 2 without leaving screen or forwarding step key.
    r.press(Control::Scene);
    r.tap(Control::Step3);
    r.release(Control::Scene);
    CHECK(r.perf.pendingScene() == 2);
    CHECK(r.shell.forwarded.empty());
    CHECK(r.shell.openedTrackViews.empty());

    // Hold SCENE + PAD 3 -> release focuses scene 2 silently.
    r.press(Control::Scene);
    r.tap(Control::Pad3);
    CHECK(r.perf.padsSilent());
    CHECK(r.playedTracks().empty());
    r.release(Control::Scene);
    CHECK(r.shell.openedScenesInMixerOrView == std::vector<int>{2});

    // Clean tap SCENE while focused in SceneView State 1 resets to State 0 (focusedScene == -1).
    r.tap(Control::Scene);
    CHECK(r.shell.focusSceneIdx == -1);

    // Hold SCENE + PAD 3 -> PAD 5 without releasing jumps directly to TrackView (2, 4).
    r.press(Control::Scene);
    r.tap(Control::Pad3);
    r.tap(Control::Pad5);
    r.release(Control::Scene);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.openedTrackViews == std::vector<std::pair<int, int>>{{2, 4}});
}

TEST_CASE("SHIFT + PATTERN: pattern-length mode on the step and BAR keys (SCN-011)")
{
    Rig r;
    r.press(Control::Shift);
    r.tap(Control::Pattern);
    r.release(Control::Shift);
    CHECK(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Bar2);
    CHECK(r.perf.patternLength(0, 0) == 32);
    r.tap(Control::Step4); // the last bar of 2: 16 + 4
    CHECK(r.perf.patternLength(0, 0) == 20);
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == surface::KeyMode::Off);
}

TEST_CASE("step entry: a press sets an empty step, a release clears a set one unless hold + turn locked it")
{
    Rig r;
    r.shell.selected = 2;
    r.press(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1); // on the press: it plays this pass
    r.release(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1);
    CHECK(r.shell.forwardedControl(Control::Step5)); // the shell sees it too (UID-166)
    r.press(Control::Step5);
    r.ev(Kind::Turn, Control::Knob1, 1);
    r.release(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 1); // hold + turn: a lock, the trigger stays
    r.tap(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 2, 4) == 0);
    r.shell.entry = 1; // TRIGGER TYPE HALF
    r.tap(Control::Step6);
    CHECK(r.perf.stepTrig(0, 0, 2, 5) == 2);
    r.shell.capture = surface::kCaptureSteps;
    r.tap(Control::Step7);
    CHECK(r.perf.stepTrig(0, 0, 2, 6) == 0);
    r.shell.capture = 0;
    r.tap(Control::Step16); // beyond the shown bar's length: nothing
    r.tap(Control::Bar2);   // the pattern has one bar: the shown bar stays 1
    CHECK(r.router.steps().shownBar() == 1);
}

TEST_CASE("step keys: held PATTERN wins over a screen that takes them; the BAR keys set the shell's bar")
{
    Rig r;
    r.shell.capture = surface::kCaptureSteps | surface::kCaptureBars; // SEQUENCE
    r.perf.setStepTrigger(0, 4, 0, 0, true);
    r.press(Control::Pattern);
    r.tap(Control::Step5);
    CHECK(r.perf.pendingPattern() == 4);
    CHECK_FALSE(r.shell.forwardedControl(Control::Step5));
    r.release(Control::Pattern);
    r.tap(Control::Step6); // PATTERN released: the screen's again
    CHECK(r.shell.forwardedControl(Control::Step6));
    r.shell.capture = 0;
    r.perf.setPatternLength(0, 4, 32);
    r.tap(Control::Bar2);
    CHECK(r.shell.bar == 1);
    r.tap(Control::Step3); // bar 2, step 3 of active pattern 4
    CHECK(r.perf.stepTrig(0, 4, 0, 18) == 1);
}

TEST_CASE("encoders: the panel's fast turns accelerate, capped by the column; other sources never")
{
    Rig r;
    r.shell.steps = 1000;
    int total = 0;
    for (int i = 0; i < 40; ++i)
    {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = Control::Knob2;
        e.value = 1;
        e.source = hal::kSourcePanel;
        e.timeNs = static_cast<std::int64_t>(i) * 10'000'000; // 10 ms per detent
        r.router.handle(e, r.now);
        total += r.shell.forwarded.back().value;
    }
    CHECK(total > 40);
    r.shell.forwarded.clear();
    for (int i = 0; i < 40; ++i)
        r.ev(Kind::Turn, Control::Knob2, 1, hal::kSourceKeyboard);
    for (const auto& e : r.shell.forwarded)
        CHECK(e.value == 1);
    r.shell.steps = 0; // an enum column
    r.shell.forwarded.clear();
    for (int i = 0; i < 40; ++i)
    {
        hal::ControlEvent e;
        e.kind = Kind::Turn;
        e.control = Control::Knob3;
        e.value = 1;
        e.source = hal::kSourcePanel;
        e.timeNs = static_cast<std::int64_t>(i) * 10'000'000;
        r.router.handle(e, r.now);
    }
    for (const auto& e : r.shell.forwarded)
        CHECK(e.value == 1);
}

TEST_CASE("USB STOP held 2 s asks for the safe eject once; the other keys go to the shell")
{
    Rig r;
    r.press(Control::UsbStop);
    r.now += 1000;
    r.router.frame(r.now);
    CHECK(r.shell.ejects == 0);
    r.now += 1000;
    r.router.frame(r.now);
    r.router.frame(r.now + 500);
    CHECK(r.shell.ejects == 1);
    r.release(Control::UsbStop);
    r.tap(Control::Back);
    r.tap(Control::SelectorPush);
    CHECK(r.shell.forwardedControl(Control::Back));
    CHECK(r.shell.forwardedControl(Control::SelectorPush));
}

TEST_CASE("ext keys: undo / redo, TAP, NUDGE")
{
    Rig r;
    r.perf.toggleMute(0, 0);
    r.tap(Control::ExtUndo);
    CHECK_FALSE(r.track(0).mute);
    r.tap(Control::ExtRedo);
    CHECK(r.track(0).mute);
    r.tap(Control::ExtTap);
    r.now += 600;
    r.tap(Control::ExtTap);
    CHECK(r.bus.project().settings.tempo == Catch::Approx(100.0));
    r.press(Control::ExtNudgeUp);
    CHECK(r.perf.nudging() == 1);
    r.release(Control::ExtNudgeUp);
    CHECK(r.perf.nudging() == 0);
}

TEST_CASE("direct pads: the fast path sounds the pad, the surface only selects; PATTERN held or a capturing screen "
          "silence the engine's pads")
{
    Rig r;
    domain::PadTriggers triggers(r.bridge);
    r.router.setDirectPads(true);
    // A panel pad: the reader thread's hit first, then the event through the UI loop.
    const auto pad = [&](int n, bool down)
    {
        if (down)
            triggers.padHit(base::PadIndex::fromNumber(n), 100, 0);
        else
            triggers.padRelease(base::PadIndex::fromNumber(n), 0);
        r.ev(down ? Kind::Press : Kind::Release, hal::pad(n), down ? 100 : 0, hal::kSourcePanel);
    };
    pad(5, true);
    CHECK(r.playedTracks() == std::vector<int>{4}); // once: the surface posted nothing of its own
    CHECK(r.shell.selected == 4);
    CHECK(r.shell.hits == std::vector<int>{4}); // the HOME flash still comes from the surface
    pad(5, false);
    CHECK(r.playedTracks().empty());

    r.press(Control::Pattern);
    runBlocks(*r.engine, 1); // the silence reaches the engine before the next pad
    CHECK(r.perf.padsSilent());
    CHECK(r.perf.padMode() == PadMode::Play);
    pad(2, true);
    CHECK(r.playedTracks().empty());
    pad(2, false);
    r.release(Control::Pattern);
    CHECK_FALSE(r.perf.padsSilent());

    r.shell.capture = surface::kCapturePads;
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);
    pad(3, true);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.forwardedControl(Control::Pad3)); // the screen's
    pad(3, false);
    r.shell.capture = 0;
    r.router.frame(r.now);
    runBlocks(*r.engine, 1);

    // A MIDI controller's pad never takes the fast path: the surface posts its note.
    r.ev(Kind::Press, Control::Pad7, 100, hal::kSourceMidi);
    CHECK(r.playedTracks() == std::vector<int>{6});
    r.ev(Kind::Release, Control::Pad7, 0, hal::kSourceMidi);

    r.router.setDirectPads(false);
    r.press(Control::Pad8);
    CHECK(r.playedTracks() == std::vector<int>{7});
    r.release(Control::Pad8);
}

TEST_CASE("touch strip: MODE cycles and cancels HOLD, the strip reaches the engine's ribbon, HOLD keeps the LEDs "
          "(RIB-001/005/006)")
{
    Rig r;
    const auto strip = [&](Kind k, int position) { r.ev(k, Control::Strip, position, hal::kSourceKeyboard); };
    strip(Kind::Touch, 100);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().contact());
    CHECK(r.engine->ribbon().position() == 100);
    CHECK(r.perf.stripLeds() == r.engine->ribbon().ledMask()); // the lamps and the engine agree
    CHECK(r.perf.stripLeds() == 0x7F);                         // PITCH: up to the touched segment
    strip(Kind::Value, 20);
    strip(Kind::Release, 0);
    runBlocks(*r.engine, 1);
    CHECK_FALSE(r.engine->ribbon().contact());
    CHECK(r.perf.stripPosition() == -1); // no HOLD: springs back, LEDs off
    CHECK(r.perf.stripLeds() == 0);

    r.tap(Control::StripHold);
    strip(Kind::Touch, 40);
    strip(Kind::Release, 0);
    runBlocks(*r.engine, 1);
    CHECK(r.engine->ribbon().hold());
    CHECK(r.perf.stripPosition() == 40); // HOLD keeps the value
    CHECK(r.perf.stripLeds() == r.engine->ribbon().ledMask());

    r.tap(Control::StripMode);
    runBlocks(*r.engine, 1);
    CHECK(r.perf.stripMode() == 1);
    CHECK(r.engine->ribbon().mode() == engine::mod::RibbonMode::Repeat);
    CHECK_FALSE(r.perf.stripHold()); // MODE cancels HOLD
    CHECK_FALSE(r.engine->ribbon().hold());
    for (int k = 0; k < 3; ++k)
        r.tap(Control::StripMode);
    CHECK(r.perf.stripMode() == 0); // USER2 → PITCH

    surface::LampFrame f{};
    strip(Kind::Touch, 127);
    r.router.lamps(f, surface::LampFeed{}, r.now);
    CHECK(f[Control::StripModePitch].mode == surface::LampMode::On);
    CHECK(f[Control::StripModeRepeat].mode == surface::LampMode::Off);
    CHECK(f[Control::StripLed8].mode == surface::LampMode::On);
    strip(Kind::Release, 0);
    CHECK(r.shell.forwarded.empty()); // the strip is the surface's

    r.ev(Kind::Value, Control::MainVolume, 700);
    r.ev(Kind::Value, Control::MainVolume, 2000); // clamped
    CHECK(r.bridge.dropped() == 0);
    CHECK_FALSE(r.shell.forwardedControl(Control::MainVolume));
}

TEST_CASE("analog filter: ACTIVE and the pots go to the app's handler, not the shell; the lamps follow the feed")
{
    Rig r;
    std::vector<hal::ControlEvent> seen;
    r.router.analogFilter = [&seen](const hal::ControlEvent& e) { seen.push_back(e); };
    r.tap(Control::AfsActive);
    r.ev(Kind::Value, Control::AfsDrive, 512);
    r.ev(Kind::Value, Control::AfsHpCutoff, 40);
    REQUIRE(seen.size() == 4); // ACTIVE press + release, DRIVE, HP CUTOFF
    CHECK(seen[0].control == Control::AfsActive);
    CHECK(seen[0].kind == Kind::Press);
    CHECK(seen[2].control == Control::AfsDrive);
    CHECK(seen[2].value == 512);
    CHECK_FALSE(r.shell.forwardedControl(Control::AfsActive));
    CHECK_FALSE(r.shell.forwardedControl(Control::AfsDrive));

    surface::LampFrame f{};
    r.router.lamps(f, surface::LampFeed{}, r.now);
    CHECK(f[Control::AfsActive].mode == surface::LampMode::Off);
    CHECK(f[Control::AfsOver].mode == surface::LampMode::Off);
    surface::LampFeed feed;
    feed.afsActive = true;
    feed.afsOver = true;
    r.router.lamps(f, feed, r.now);
    CHECK(f[Control::AfsActive].mode == surface::LampMode::On);
    CHECK(f[Control::AfsOver].mode == surface::LampMode::On);
}

TEST_CASE("SHIFT + USB STOP held 1.5 s calls exitToBootmenu once without safeEject; early release cancels")
{
    Rig r;
    // Releasing USB STOP before 1500 ms cancels without triggering exitToBootmenu or safeEject.
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::Shift);

    // Releasing SHIFT before 1500 ms also cancels without triggering exitToBootmenu or safeEject.
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::Shift);
    r.now += 500;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);

    // Holding SHIFT + USB STOP for >= 1500 ms calls exitToBootmenu() exactly once and never safeEject().
    r.press(Control::Shift);
    r.press(Control::UsbStop);
    r.now += 1400;
    r.router.frame(r.now);
    CHECK(r.shell.bootmenuExits == 0);
    r.now += 100;
    r.router.frame(r.now);
    r.router.frame(r.now + 500);
    CHECK(r.shell.bootmenuExits == 1);
    CHECK(r.shell.ejects == 0);
    r.release(Control::UsbStop);
    r.release(Control::Shift);
}

TEST_CASE("SLICE pad mode: sets selectedSlice/activeSlice and drives StepKeys to toggleSliceStep")
{
    Rig r;
    r.tap(Control::PadModeSlice);
    REQUIRE(r.router.pads().mode() == PadMode::Slice);
    CHECK(r.router.pads().selectedSlice() == 0);
    CHECK(r.router.pads().activeSlice() == 0);

    // Pressing pad 4 selects slice 3; holding pad 4 keeps activeSlice() == 3 while pressing Step5 sets trig + slice 3.
    r.press(Control::Pad4);
    CHECK(r.router.pads().selectedSlice() == 3);
    CHECK(r.router.pads().activeSlice() == 3);
    r.tap(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 0, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 0, 4) == 3);
    r.release(Control::Pad4);
    CHECK(r.router.pads().selectedSlice() == 3);
    CHECK(r.router.pads().activeSlice() == 3);

    // Pressing another pad (Pad9 -> slice 8) and tapping Step5 updates LockSlot::Slice to 8 without clearing trig.
    r.tap(Control::Pad9);
    CHECK(r.router.pads().selectedSlice() == 8);
    CHECK(r.router.pads().activeSlice() == 8);
    r.tap(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 0, 4) == 1);
    CHECK(r.perf.stepSlice(0, 0, 0, 4) == 8);

    // Tapping Step5 again with the same active slice clears trig & slice lock.
    r.tap(Control::Step5);
    CHECK(r.perf.stepTrig(0, 0, 0, 4) == 0);
    CHECK(r.perf.stepSlice(0, 0, 0, 4) == -1);

    // AREA window offset maps pad 2 to slice 17 when 32 slices exist.
    REQUIRE(domain::slice::setCount(r.bus, 0, 0, 32));
    REQUIRE(domain::slice::setArea(r.bus, 0, 0, 1, 32000));
    r.tap(Control::Pad2);
    CHECK(r.router.pads().selectedSlice() == 17);
    CHECK(r.router.pads().activeSlice() == 17);
    r.tap(Control::Step1);
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 1);
    CHECK(r.perf.stepSlice(0, 0, 0, 0) == 17);

    // Note track cannot enter SLICE mode.
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{1}),
                                                   static_cast<double>(model::TrackType::Midi)));
    r.shell.selectTrack(1);
    r.router.frame(r.now);
    CHECK(r.router.pads().mode() == PadMode::Play);
    CHECK(r.router.pads().selectedSlice() == -1);
    CHECK(r.router.pads().activeSlice() == -1);
}

TEST_CASE("StepKeys: multi-step 16-bit heldMask, lockable vs non-lockable knob, and swept step-entry",
          "[surface][steps]")
{
    Rig r;
    // Pre-populate triggers on steps 1, 5, 9.
    r.tap(Control::Step1);
    r.tap(Control::Step5);
    r.tap(Control::Step9);
    REQUIRE(r.perf.stepTrig(0, 0, 0, 0) == 1);
    REQUIRE(r.perf.stepTrig(0, 0, 0, 4) == 1);
    REQUIRE(r.perf.stepTrig(0, 0, 0, 8) == 1);

    // Hold steps 1, 5, 9 simultaneously and turn a lockable knob -> all 3 lock and survive arbitrary release order.
    r.press(Control::Step1);
    r.press(Control::Step5);
    r.press(Control::Step9);
    CHECK(r.router.steps().heldMask() == ((1u << 0) | (1u << 4) | (1u << 8)));
    r.shell.lockable = true;
    r.ev(Kind::Turn, Control::Knob1, 1);
    r.release(Control::Step9);
    r.release(Control::Step1);
    r.release(Control::Step5);
    CHECK(r.router.steps().heldMask() == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 1);
    CHECK(r.perf.stepTrig(0, 0, 0, 4) == 1);
    CHECK(r.perf.stepTrig(0, 0, 0, 8) == 1);

    // Hold steps 1, 5, 9 again and turn a NON-lockable knob -> release toggles all 3 off cleanly.
    r.press(Control::Step1);
    r.press(Control::Step5);
    r.press(Control::Step9);
    r.shell.lockable = false;
    r.ev(Kind::Turn, Control::Knob1, 1);
    r.release(Control::Step9);
    r.release(Control::Step5);
    r.release(Control::Step1);
    CHECK(r.router.steps().heldMask() == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 4) == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 8) == 0);

    // Swept step-entry (press 1, press 2, release 1, release 2) toggles independently.
    r.press(Control::Step1);
    r.press(Control::Step2);
    CHECK(r.router.steps().heldMask() == ((1u << 0) | (1u << 1)));
    r.release(Control::Step1);
    r.release(Control::Step2);
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 1);
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 1);

    r.press(Control::Step1);
    r.press(Control::Step2);
    r.release(Control::Step1);
    r.release(Control::Step2);
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 0);
}

TEST_CASE("PadModes SLICE: 16-bit heldSliceMask tracks simultaneous slice pads and clears on mode exit",
          "[surface][slice]")
{
    Rig r;
    r.tap(Control::PadModeSlice);
    REQUIRE(r.router.pads().mode() == PadMode::Slice);

    r.press(Control::Pad2);
    CHECK(r.router.pads().heldSliceMask() == (1u << 1));
    CHECK(r.router.pads().activeSlice() == 1);

    r.press(Control::Pad7);
    CHECK(r.router.pads().heldSliceMask() == ((1u << 1) | (1u << 6)));
    CHECK(r.router.pads().activeSlice() == 6);

    // Releasing pad 7 falls back cleanly to held pad 2 instead of -1.
    r.release(Control::Pad7);
    CHECK(r.router.pads().heldSliceMask() == (1u << 1));
    CHECK(r.router.pads().activeSlice() == 1);

    r.release(Control::Pad2);
    CHECK(r.router.pads().heldSliceMask() == 0);

    // Switching away from SLICE while a slice pad is held clears heldSliceMask.
    r.press(Control::Pad4);
    CHECK(r.router.pads().heldSliceMask() == (1u << 3));
    r.tap(Control::PadModeSlice);
    CHECK(r.router.pads().mode() == PadMode::Play);
    CHECK(r.router.pads().heldSliceMask() == 0);
}

TEST_CASE("InputRouter: Kind::Pressure forwards to Performer unless Pattern held or pads captured",
          "[surface][pressure]")
{
    Rig r;
    r.ev(Kind::Pressure, Control::Pad3, 77);
    runBlocks(*r.engine, 1);
    bool seen = false;
    for (const auto& n : r.engine->router().blockEvents())
        if (n.kind == engine::notes::NoteKind::Pressure && n.track == 2)
        {
            CHECK(n.value == Catch::Approx(77.0f / 127.0f));
            seen = true;
        }
    CHECK(seen);

    // While PATTERN is held, pad pressure is suppressed.
    r.press(Control::Pattern);
    r.ev(Kind::Pressure, Control::Pad3, 99);
    runBlocks(*r.engine, 1);
    for (const auto& n : r.engine->router().blockEvents())
        CHECK(n.kind != engine::notes::NoteKind::Pressure);
    r.release(Control::Pattern);

    // When a screen captures pads, Kind::Pressure routes to shell_.forward.
    r.shell.capture = surface::kCapturePads;
    r.shell.forwarded.clear();
    r.ev(Kind::Pressure, Control::Pad3, 55);
    REQUIRE(r.shell.forwarded.size() == 1);
    CHECK(r.shell.forwarded[0].kind == Kind::Pressure);
    CHECK(r.shell.forwarded[0].value == 55);
}

TEST_CASE("InputRouter: Selector acceleration respects accelerateSelector, panel source, and SHIFT 1x override",
          "[surface][selector]")
{
    Rig r;
    const auto sendSelector = [&](int count, std::uint8_t src, std::int64_t stepNs)
    {
        r.shell.forwarded.clear();
        int total = 0;
        for (int i = 0; i < count; ++i)
        {
            hal::ControlEvent e;
            e.kind = Kind::Turn;
            e.control = Control::Selector;
            e.value = 1;
            e.source = src;
            e.timeNs = static_cast<std::int64_t>(i + 1) * stepNs;
            r.router.handle(e, r.now);
            total += r.shell.forwarded.back().value;
        }
        return total;
    };

    // Default (accelerateSelector = false) stays strict 1x even on rapid panel turns.
    CHECK(sendSelector(30, hal::kSourcePanel, 10'000'000) == 30);

    surface::SurfaceOptions opt;
    opt.accelerateSelector = true;
    r.router.setOptions(opt);

    // Rapid panel turns accelerate > 1x.
    CHECK(sendSelector(30, hal::kSourcePanel, 10'000'000) > 30);

    // Non-panel source stays 1x.
    CHECK(sendSelector(20, hal::kSourceKeyboard, 10'000'000) == 20);

    // SHIFT held forces strict 1x and resets selectorAccel_.
    r.press(Control::Shift);
    CHECK(sendSelector(30, hal::kSourcePanel, 10'000'000) == 30);
    r.release(Control::Shift);

    hal::ControlEvent afterShift;
    afterShift.kind = Kind::Turn;
    afterShift.control = Control::Selector;
    afterShift.value = 1;
    afterShift.source = hal::kSourcePanel;
    afterShift.timeNs = 400'000'000;
    r.shell.forwarded.clear();
    r.router.handle(afterShift, r.now);
    REQUIRE(r.shell.forwarded.size() == 1);
    CHECK(r.shell.forwarded[0].value == 1);
}

TEST_CASE("TWL-03 3-Modifier Matrix: PATTERN 3-step cascade, 3-scope switch, SCENE in Mixer, TRACK silent select, HOME",
          "[surface][twl03]")
{
    Rig r;

    // 1. Hold PATTERN 3-step cascade:
    //    - 1 pad -> release: opens SEQ for Scene S (silent).
    r.press(Control::Pattern);
    CHECK(r.perf.padsSilent());
    r.tap(Control::Pad3);
    CHECK(r.playedTracks().empty());
    r.release(Control::Pattern);
    CHECK_FALSE(r.perf.padsSilent());
    CHECK(r.shell.openedSeqScenes == std::vector<int>{2});

    //    - 2 pads -> release: opens Pattern Editor for (S, T) (silent).
    r.press(Control::Pattern);
    r.tap(Control::Pad3);
    r.tap(Control::Pad5);
    CHECK(r.playedTracks().empty());
    r.release(Control::Pattern);
    CHECK(r.shell.openedTrackPatEditors == std::vector<std::pair<int, int>>{{2, 4}});

    //    - 3 pads (without releasing PATTERN): immediate 3D teleport (R_S > T_T > P_P) + Track pattern switch.
    r.press(Control::Pattern);
    r.tap(Control::Pad2); // Scene 1
    r.tap(Control::Pad4); // Track 3
    r.tap(Control::Pad7); // Pattern 6
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.openedTrackPatterns == std::vector<std::tuple<int, int, int>>{{1, 3, 6}});
    runBlocks(*r.engine, 2);
    CHECK(r.engine->switcher().activePatternFor(1, 3) == 6);
    CHECK(r.engine->switcher().activePatternFor(1, 0) == 0); // sibling track untouched
    r.release(Control::Pattern);

    // 2. Hold PATTERN + STEP 1..16 across 3 scopes (Global, Scene, Track) -> EngineBridge -> ScenePatternSwitcher.
    //    - Scope Scene (SceneView State 1 focusedScene = 4): switches all 16 tracks of Scene 4 only.
    r.shell.inScene = true;
    r.shell.focusSceneIdx = 4;
    r.press(Control::Pattern);
    r.tap(Control::Step9); // Pattern 8
    r.release(Control::Pattern);
    runBlocks(*r.engine, 2);
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(r.engine->switcher().activePatternFor(4, t) == 8);
    CHECK(r.engine->switcher().activePatternFor(0, 0) == 0);

    //    - Scope Track (TrackView selectedTrack = 2, focusedScene = 4): switches only (4, 2).
    r.shell.inScene = false;
    r.shell.inTrack = true;
    r.shell.selected = 2;
    r.press(Control::Pattern);
    r.tap(Control::Step11); // Pattern 10
    r.release(Control::Pattern);
    runBlocks(*r.engine, 2);
    CHECK(r.engine->switcher().activePatternFor(4, 2) == 10);
    CHECK(r.engine->switcher().activePatternFor(4, 3) == 8);

    // 3. Hold SCENE + PAD S inside MixerScreen v2 stays in Mixer and updates focusedScene.
    r.shell.inTrack = false;
    r.shell.inMix = true;
    r.press(Control::Scene);
    r.tap(Control::Pad6);
    r.release(Control::Scene);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.inMix);
    CHECK(r.shell.focusSceneIdx == 5);

    // 4. SceneView v2 Pad UX:
    //    - PAD tap -> silent track focus (padsSilent() == true, 0 triggers, stays in home, focusedScene unchanged)
    //    - HOLD SHIFT + PAD -> auditions track on editScene even with directPads or Slice/Scale mode active
    //    - Outside SceneView, HOLD SHIFT + PAD remains PauseTrack
    //    - HOLD TRACK + PAD -> silent select + opens track.menu (openTrackView(editScene, pad))
    //    - Mute guard blocks TrackView navigation
    r.shell.inMix = false;
    r.shell.inScene = true;
    r.shell.focusSceneIdx = -1;
    r.shell.selected = 0;
    r.shell.openedTrackViews.clear();
    r.router.frame(r.now);
    CHECK(r.perf.padsSilent());
    r.tap(Control::Pad2); // silent track focus (pad 1)
    CHECK(r.shell.selected == 1);
    CHECK(r.shell.focusSceneIdx == -1);
    CHECK(r.shell.inScene);
    CHECK_FALSE(r.shell.inTrack);
    CHECK(r.shell.openedTrackViews.empty());
    CHECK(r.playedTracks().empty());

    // HOLD SHIFT + PAD in SceneView auditions even when Slice/Scale was active and directPads is enabled.
    r.shell.focusSceneIdx = 1;
    r.tap(Control::PadModeScale);
    REQUIRE(r.router.pads().mode() == PadMode::Scale);
    r.router.setDirectPads(true);
    r.press(Control::Shift);
    CHECK_FALSE(r.perf.padsSilent());
    CHECK(r.perf.padMode() == PadMode::Play);
    r.tap(Control::Pad6);
    CHECK(r.shell.selected == 5);
    CHECK(r.shell.inScene);
    CHECK(r.shell.openedTrackViews.empty());
    r.release(Control::Shift);
    CHECK(r.perf.padMode() == PadMode::Scale);
    r.router.setDirectPads(false);

    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    r.tap(Control::Pad8); // auditions track 7 in SceneView
    CHECK(r.shell.selected == 7);
    CHECK(r.playedTracks() == std::vector<int>{7});
    r.release(Control::Shift);
    r.tap(Control::PadModeScale); // back to Play

    // Outside SceneView, HOLD SHIFT + PAD remains PauseTrack (does not select or trigger NoteSource::Pad on track 3).
    r.shell.inScene = false;
    r.shell.inTrack = true;
    r.shell.selected = 0;
    r.router.frame(r.now);
    r.press(Control::Shift);
    runBlocks(*r.engine, 1);
    CHECK(r.router.shift());
    r.tap(Control::Pad4);
    CHECK(r.shell.selected == 0);
    CHECK(r.playedTracks().empty());
    r.release(Control::Shift);

    // Back in SceneView: HOLD TRACK + PAD opens TrackView (editScene = 1, pad = 7) silently.
    r.shell.inTrack = false;
    r.shell.inScene = true;
    r.shell.focusSceneIdx = 1;
    r.press(Control::PadModeTrack);
    CHECK(r.perf.padsSilent());
    r.tap(Control::Pad8);
    r.release(Control::PadModeTrack);
    CHECK(r.playedTracks().empty());
    CHECK(r.shell.openedTrackViews == std::vector<std::pair<int, int>>{{1, 7}});
    CHECK(r.shell.inTrack);

    // PadMode::Mute in SceneView mutes focused Scene 1 without muting Scene 0 or entering TrackView.
    r.shell.inTrack = false;
    r.shell.inScene = true;
    r.shell.focusSceneIdx = 1;
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad4);
    CHECK(r.track(1, 3).mute);
    CHECK_FALSE(r.track(0, 3).mute);
    CHECK(r.shell.inScene);
    CHECK(r.shell.openedTrackViews.size() == 1);
    r.tap(Control::PadModeMute);

    // 5. Hold TRACK + PAD M = Silent Track Select (0 pad trigger events on audio engine).
    r.shell.inScene = false;
    r.shell.selected = 0;
    r.press(Control::PadModeTrack);
    CHECK(r.router.pads().trackHeld());
    CHECK(r.perf.padsSilent());
    r.tap(Control::Pad9);
    CHECK(r.shell.selected == 8);
    CHECK(r.playedTracks().empty());
    r.release(Control::PadModeTrack);
    CHECK_FALSE(r.perf.padsSilent());

    // 6. Clean Tap HOME (without SHIFT) invokes openMixerOrToggleLayer().
    r.tap(Control::Home);
    CHECK(r.shell.mixerToggles == 1);
}

TEST_CASE("BUG1+A1: Scene N focused while Scene J playing routes PadModes, StepKeys, and ClearTriggers to Scene N",
          "[surface][bug1][a1]")
{
    Rig r;
    // Engine/Performer playing Scene J = 0 while Shell focuses Scene N = 3.
    REQUIRE(r.perf.currentScene() == 0);
    r.shell.inScene = true;
    r.shell.focusSceneIdx = 3;

    // 1. PadModes: PadMode::Mute toggleMute, Mute+Pad toggleSolo, Shift+Mute+Pad muteOthers edit Scene 3 only.
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad4); // toggleMute(3, 3)
    CHECK(r.track(3, 3).mute);
    CHECK_FALSE(r.track(0, 3).mute);
    r.tap(Control::PadModeMute);

    r.press(Control::PadModeMute);
    r.tap(Control::Pad5); // toggleSolo(3, 4)
    r.release(Control::PadModeMute);
    CHECK(r.track(3, 4).solo);
    CHECK_FALSE(r.track(0, 4).solo);

    r.press(Control::Shift);
    r.press(Control::PadModeMute);
    r.tap(Control::Pad2); // muteOthers(3, 1)
    r.release(Control::PadModeMute);
    r.release(Control::Shift);
    CHECK_FALSE(r.track(3, 1).mute);
    CHECK(r.track(3, 0).mute);
    CHECK(r.track(3, 2).mute);
    for (int t = 0; t < base::kTracks; ++t)
        CHECK_FALSE(r.track(0, t).mute);

    // 2. PadModes::Slice queries & step toggling use focused Scene 3's slice count and pattern, leaving Scene 0
    // untouched.
    r.shell.inScene = false;
    r.shell.inTrack = true;
    r.shell.selected = 0;
    REQUIRE(domain::slice::setCount(r.bus, 0, 0, 2)); // Scene 0 Track 0 has only 2 slices
    REQUIRE(domain::slice::setCount(r.bus, 3, 0, 8)); // Scene 3 Track 0 has 8 slices
    r.tap(Control::PadModeSlice);
    REQUIRE(r.router.pads().mode() == PadMode::Slice);
    r.tap(Control::Pad6); // slice 5 (valid in Scene 3, out-of-range in Scene 0)
    CHECK(r.router.pads().selectedSlice() == 5);
    CHECK(r.router.pads().activeSlice() == 5);
    r.tap(Control::Step3);
    CHECK(r.perf.stepTrig(3, 0, 0, 2) == 1);
    CHECK(r.perf.stepSlice(3, 0, 0, 2) == 5);
    CHECK(r.perf.stepTrig(0, 0, 0, 2) == 0);
    CHECK(r.perf.stepSlice(0, 0, 0, 2) == -1);
    r.tap(Control::PadModeSlice);

    // 3. StepKeys in KeyMode::Off toggles Scene 3 triggers only, and SHIFT+PATTERN sets Scene 3 pattern length.
    r.shell.selected = 1;
    r.tap(Control::Step7);
    CHECK(r.perf.stepTrig(3, 0, 1, 6) == 1);
    CHECK(r.perf.stepTrig(0, 0, 1, 6) == 0);

    r.press(Control::Shift);
    r.tap(Control::Pattern);
    r.release(Control::Shift);
    REQUIRE(r.router.steps().mode() == surface::KeyMode::Length);
    r.tap(Control::Bar2);
    CHECK(r.perf.patternLength(3, 0) == 32);
    CHECK(r.perf.patternLength(0, 0) == 16);
    r.tap(Control::Pattern);

    // 4. InputRouter SHIFT+PATTERN+PAD ClearTriggers clears Scene 3 and leaves Scene 0 untouched.
    r.perf.setStepTrigger(0, 0, 4, 1, true);
    r.perf.setStepTrigger(3, 0, 4, 1, true);
    r.press(Control::Shift);
    r.press(Control::Pattern);
    r.tap(Control::Pad5);
    r.release(Control::Pattern);
    r.release(Control::Shift);
    CHECK(r.perf.stepTrig(3, 0, 4, 1) == 0);
    CHECK(r.perf.stepTrig(0, 0, 4, 1) == 1);
}

TEST_CASE("A4: STEP down -> SCENE down -> STEP up clears heldMask and lastHeldStep without toggling on SCENE release",
          "[surface][steps][a4]")
{
    Rig r;
    r.shell.selected = 0;

    // Empty step: press sets trig=1; SCENE down + STEP up releases held state cleanly; SCENE release does not toggle.
    r.press(Control::Step4);
    REQUIRE(r.perf.stepTrig(0, 0, 0, 3) == 1);
    CHECK(r.router.steps().heldMask() == (1u << 3));
    CHECK(r.router.steps().heldStep() == 4);

    r.press(Control::Scene);
    r.release(Control::Step4);
    CHECK(r.router.steps().heldMask() == 0);
    CHECK(r.router.steps().heldStep() == 0);
    r.release(Control::Scene);
    CHECK(r.router.steps().heldMask() == 0);
    CHECK(r.router.steps().heldStep() == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 3) == 1);

    // Already-populated step: STEP down -> SCENE down -> STEP up -> SCENE up does not leave stuck hold or toggle off.
    r.press(Control::Step4);
    CHECK(r.router.steps().heldMask() == (1u << 3));
    CHECK(r.router.steps().heldStep() == 4);
    r.press(Control::Scene);
    r.release(Control::Step4);
    CHECK(r.router.steps().heldMask() == 0);
    CHECK(r.router.steps().heldStep() == 0);
    r.release(Control::Scene);
    CHECK(r.perf.stepTrig(0, 0, 0, 3) == 1);
}

TEST_CASE("B2: short UsbStop tap neither forwards UsbStop to ShellPort nor triggers safeEject",
          "[surface][usbstop][b2]")
{
    Rig r;
    r.press(Control::UsbStop);
    r.now += 500.0;
    r.router.frame(r.now);
    r.release(Control::UsbStop);
    r.now += 2000.0;
    r.router.frame(r.now);

    CHECK(r.shell.ejects == 0);
    CHECK_FALSE(r.shell.forwardedControl(Control::UsbStop));
}

TEST_CASE("M-MR-08: Global Selector scroll stress (24+ turns while playing) never triggers Scene switches or engine "
          "SwitchMsg",
          "[surface][multirack][mr04][m-mr-08]")
{
    Rig r;
    REQUIRE(r.shell.focusSceneIdx == -1);
    r.perf.setStepTrigger(0, 0, 0, 0, true);
    r.perf.setStepTrigger(2, 0, 1, 0, true);
    r.tap(Control::Play);
    runBlocks(*r.engine, 2);
    const auto feedBefore = r.engine->uiFeed();
    REQUIRE(feedBefore.playing);
    REQUIRE(feedBefore.scene == 0);
    REQUIRE(feedBefore.pendingScene == -1);

    const auto fwdBefore = r.shell.forwarded.size();
    for (int i = 0; i < 24; ++i)
    {
        const int delta = (i % 3 == 0) ? 1 : (i % 3 == 1 ? -1 : 3);
        const auto src = (i & 1) == 0 ? hal::kSourcePanel : hal::kSourceKeyboard;
        r.ev(Kind::Turn, Control::Selector, delta, src);
        r.now += 15.0;
    }

    CHECK(r.shell.focusSceneIdx == -1);
    CHECK(r.shell.forwarded.size() == fwdBefore + 24);
    for (std::size_t i = fwdBefore; i < r.shell.forwarded.size(); ++i)
        CHECK(r.shell.forwarded[i].control == Control::Selector);
    CHECK(r.perf.currentScene() == 0);
    CHECK(r.perf.pendingScene() == -1);
    runBlocks(*r.engine, 2);
    const auto feedAfter = r.engine->uiFeed();
    CHECK(feedAfter.playing);
    CHECK(feedAfter.scene == 0);
    CHECK(feedAfter.pendingScene == -1);
}

TEST_CASE(
    "MR-04.4: StepKeys hold+P-lock preserves trigger on release and mid-hold Rack focus change clears heldMask cleanly",
    "[surface][multirack][mr04][steps]")
{
    Rig r;
    r.shell.focusSceneIdx = 0;
    r.shell.selected = 0;
    r.shell.lockable = true;

    // 1. Hold STEP 5 (sets trigger), turn lockable knob (writes P-lock), release STEP 5 -> trigger kept, heldMask == 0.
    r.press(Control::Step5);
    REQUIRE(r.perf.stepTrig(0, 0, 0, 4) == 1);
    CHECK(r.router.steps().heldMask() == (1u << 4));
    r.ev(Kind::Turn, Control::Knob1, 2);
    r.release(Control::Step5);
    CHECK(r.router.steps().heldMask() == 0);
    CHECK(r.router.steps().heldStep() == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 4) == 1);

    // 2. Hold STEP 3 on Rack 0, switch focusSceneIdx to Rack 2 mid-hold, turn knob, release STEP 3 -> no stuck
    // heldMask,
    //    and Rack 2 gets zero leaked triggers or locks.
    r.press(Control::Step3);
    REQUIRE(r.perf.stepTrig(0, 0, 0, 2) == 1);
    CHECK(r.router.steps().heldMask() == (1u << 2));
    r.shell.focusSceneIdx = 2;
    r.ev(Kind::Turn, Control::Knob1, 1);
    CHECK(r.router.steps().heldMask() == 0);
    r.release(Control::Step3);
    CHECK(r.router.steps().heldMask() == 0);
    CHECK(r.router.steps().heldStep() == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 2) == 1);
    CHECK(r.perf.stepTrig(2, 0, 0, 2) == 0);
}

TEST_CASE("WF-MR-07: physical SP-16 panel combos (SHIFT+REC Undo, SHIFT+StripMode, SHIFT+TRACK) use reference=true "
          "controls only",
          "[surface][multirack][wf07]")
{
    for (const Control c :
         {Control::Shift, Control::Rec, Control::StripMode, Control::PadModeTrack, Control::Scene, Control::Pattern,
          Control::Selector, Control::SelectorPush, Control::Step1, Control::Pad1, Control::Knob1})
    {
        INFO(hal::nameOf(c));
        CHECK(hal::info(c).reference);
    }
    CHECK_FALSE(hal::info(Control::ExtUndo).reference);

    Rig r;
    r.shell.focusSceneIdx = 0;
    r.bus.beginGroup("RECORD");
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 1, true));
    r.bus.endGroup();
    REQUIRE(r.perf.stepTrig(0, 0, 0, 1) == 1);

    r.press(Control::Shift);
    r.tap(Control::Rec);
    r.release(Control::Shift);
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 0);

    constexpr int kScratch = static_cast<int>(model::ribbon::Mode::Scratch);
    REQUIRE(r.perf.stripMode() == 0);
    r.press(Control::Shift);
    r.tap(Control::StripMode);
    r.release(Control::Shift);
    CHECK(r.perf.stripMode() == kScratch);
    r.press(Control::Shift);
    r.tap(Control::StripMode);
    r.release(Control::Shift);
    CHECK(r.perf.stripMode() == 0);

    r.press(Control::Shift);
    r.tap(Control::PadModeTrack);
    r.release(Control::Shift);
    REQUIRE(! r.shell.opened.empty());
    CHECK(r.shell.opened.back() == Destination::LiveSampling);
}

TEST_CASE(
    "SPEC-D2-13: Physical Bar1..Bar4 route contextually across SceneView/TrackView/Sequence and clamp to pattern bars",
    "[surface][prd2][spec-d2-13]")
{
    Rig r;
    // Set pattern length to 64 steps (4 bars).
    REQUIRE(r.perf.setPatternLength(0, 0, 64));

    // 1. In SceneView (inScene == true): Bar3 updates shownBar to 2 (0-based bar 3) AND forwards Bar3 to shell.
    r.shell.inScene = true;
    r.shell.forwarded.clear();
    r.tap(Control::Bar3);
    CHECK(r.shell.bar == 2);
    CHECK(r.shell.forwardedControl(Control::Bar3));

    // 2. In TrackView (inTrack == true): Bar2 updates shownBar to 1 AND forwards Bar2 to shell.
    r.shell.inScene = false;
    r.shell.inTrack = true;
    r.shell.forwarded.clear();
    r.tap(Control::Bar2);
    CHECK(r.shell.bar == 1);
    CHECK(r.shell.forwardedControl(Control::Bar2));

    // 3. When kCaptureBars is set (e.g. Sequence screen captures bars directly): Bar4 forwards directly to shell.
    r.shell.inTrack = false;
    r.shell.capture = surface::kCaptureBars;
    r.shell.forwarded.clear();
    r.tap(Control::Bar4);
    CHECK(r.shell.forwardedControl(Control::Bar4));

    // 4. 2-bar pattern (32 steps): pressing Bar4 without kCaptureBars clamps shownBar to Bar2 (= 1) and does not
    // advance past maxBars.
    r.shell.capture = 0;
    r.shell.inScene = true;
    REQUIRE(r.perf.setPatternLength(0, 0, 32));
    r.shell.forwarded.clear();
    r.tap(Control::Bar4);
    CHECK(r.shell.bar == 1);
    r.tap(Control::Bar1);
    CHECK(r.shell.bar == 0);
    CHECK(r.shell.forwardedControl(Control::Bar1));
}

TEST_CASE("PR-B: Global Play pad routes to rack=pad, Focused Play pad routes to editScene while P != F",
          "[surface][pr-b][pad-routing]")
{
    // Global Rack View (focusedScene < 0 AND a Global surface — SSOT-08 isGlobalRackView): explicit Rack = pad,
    // independent of a diverged focusedRack. The Mixer's Global layer is the surface here: its plain pads stay
    // Play pads (the Home grid intercepts them as the silent scene-grid select). A bare focused < 0 with no
    // Global surface is NOT Global — the pads stay on the editScene's tracks (the non-Global test case below).
    {
        Rig g;
        REQUIRE(g.shell.focusSceneIdx == -1);
        g.shell.inScene = false;
        g.shell.inTrack = false;
        g.shell.inMix = true; // the Mixer's Global layer: Global View explicitly active
        REQUIRE(surface::isGlobalRackView(g.shell));
        g.engine->router().setScene(0);
        g.engine->router().setFocusedRack(7); // diverged focus must not steer Global pads
        REQUIRE(g.engine->router().focusedRack() == 7);
        g.press(Control::Pad5);
        runBlocks(*g.engine, 1);
        bool sawGlobal = false;
        for (const auto& n : g.engine->router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
            {
                CHECK(n.track == 4);
                CHECK(n.rack == 4); // rack = pad, not focusedRack 7 nor playing scene 0
                sawGlobal = true;
            }
        CHECK(sawGlobal);
        g.release(Control::Pad5);
        runBlocks(*g.engine, 1);
    }

    // Focused View (focusedScene >= 0) while playing P != F: 1:1 on the editScene tracks.
    {
        Rig r;
        r.shell.focusSceneIdx = 3;
        r.shell.inScene = false;
        r.shell.inTrack = false;
        r.shell.inMix = false;
        r.engine->router().setScene(0);       // playing scene 0
        r.engine->router().setFocusedRack(3); // focused rack 3, diverged so setScene preserves it
        REQUIRE(r.engine->router().focusedRack() == 3);
        r.tap(Control::Play);
        REQUIRE(r.perf.transport() == domain::TransportState::Playing);
        runBlocks(*r.engine, 2);
        REQUIRE(r.engine->uiFeed().playing);
        r.press(Control::Pad5);
        runBlocks(*r.engine, 1);
        bool sawFocused = false;
        for (const auto& n : r.engine->router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
            {
                CHECK(n.track == 4);
                CHECK(n.rack == 3); // editScene rack, not playing scene 0 nor pad rack 4
                sawFocused = true;
            }
        CHECK(sawFocused);
        r.release(Control::Pad5);
    }

    // TRACK-held silent select in SceneView: Global opens (pad, pad), Focused opens (editScene, pad).
    {
        Rig g;
        g.shell.inScene = true;
        g.shell.focusSceneIdx = -1;
        g.press(Control::PadModeTrack);
        REQUIRE(g.router.pads().trackHeld());
        g.tap(Control::Pad8);
        g.release(Control::PadModeTrack);
        REQUIRE(g.shell.openedTrackViews.size() == 1);
        CHECK(g.shell.openedTrackViews[0] == std::pair<int, int>{7, 7});
        CHECK(g.playedTracks().empty());
    }
    {
        Rig r;
        r.shell.inScene = true;
        r.shell.focusSceneIdx = 1;
        r.press(Control::PadModeTrack);
        r.tap(Control::Pad8);
        r.release(Control::PadModeTrack);
        REQUIRE(r.shell.openedTrackViews.size() == 1);
        CHECK(r.shell.openedTrackViews[0] == std::pair<int, int>{1, 7});
        CHECK(r.playedTracks().empty());
    }
}

// W9 P0 (PR-SSOT-LOOP-1 / SSOT-08): a bare focusedScene < 0 on a NON-Global screen (inSceneView == false and
// inMixer == false) is not Global Rack View: MUTE / held-MUTE (SOLO) / Play pads stay 1:1 on the editScene's
// tracks — the same edit scene (the playing scene fallback) LampModel.cpp paints its track lamps on. The
// rackBus(s, s) diagonal stays reserved for an actual Global surface (the Home grid, the Mixer's Global layer).
TEST_CASE("Non-Global focusedScene < 0: MUTE/SOLO/Play pads stay on the editScene tracks (LampModel 1:1)",
          "[surface][ssot08][pad-routing]")
{
    Rig g;
    REQUIRE(g.shell.focusSceneIdx == -1);
    REQUIRE_FALSE(g.shell.inSceneView());
    REQUIRE_FALSE(g.shell.inMixer());
    REQUIRE_FALSE(surface::isGlobalRackView(g.shell));

    // MUTE + Pad7 toggles the edit scene's Track 7 mute; Rack 7's bus stays untouched.
    g.tap(Control::PadModeMute);
    REQUIRE(g.router.pads().mode() == PadMode::Mute);
    g.tap(Control::Pad7);
    CHECK(g.track(6).mute);
    CHECK_FALSE(g.rackBus(6).mute);
    g.tap(Control::Pad7);
    CHECK_FALSE(g.track(6).mute);

    // SOLO (hold MUTE) + Pad4 toggles the edit scene's Track 4 solo; Rack 4's bus stays untouched.
    g.press(Control::PadModeMute);
    REQUIRE(g.router.pads().muteHeld());
    g.tap(Control::Pad4);
    CHECK(g.track(3).solo);
    CHECK_FALSE(g.rackBus(3).solo);
    g.release(Control::PadModeMute);
    CHECK(g.router.pads().mode() == PadMode::Mute); // a pad was used: the release restores the mode the press found
    g.tap(Control::PadModeMute);                    // the lit key turns its mode off
    REQUIRE(g.router.pads().mode() == PadMode::Play);

    // Play Pad5 sounds the edit scene's Track 5: the engine's focused rack (the playing scene 0), never Rack =
    // pad — the Global rackBus diagonal does not steal a non-Global screen's pads.
    g.press(Control::Pad5);
    runBlocks(*g.engine, 1);
    bool sawEditScene = false;
    for (const auto& n : g.engine->router().blockEvents())
        if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
        {
            CHECK(n.track == 4);
            CHECK(n.rack == 0);
            sawEditScene = true;
        }
    CHECK(sawEditScene);
    g.release(Control::Pad5);
    runBlocks(*g.engine, 1);
    CHECK(g.bridge.dropped() == 0);
}
