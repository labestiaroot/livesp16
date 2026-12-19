// PR-C1 forensic QA (tests-only): executable coverage of the surface half of the GUI/Surface hygiene commit.
//   1. KeyChords::findChord() specificity (DD-P1-13 / BL-W9-03): the row with the highest popcount(held) wins,
//      independent of table order; ties keep table order.
//   2. InputRouter SCENE / PATTERN hold watchdog (BL-11): auto-release after kHoldWatchdogMs without a release.
//   3. Global Rack View SLICE / SCALE precedence (SSOT-P1-W9A): pads address explicit Rack = pad and the LEDs stay
//      1:1 with that action (no dead SLICE/SCALE chrome).
#include "surface/InputRouter.h"

#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "surface/KeyChords.h"
#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
using domain::PadMode;

namespace
{
// ---------------------------------------------------------------------------------------------------------------
// Harness: the real Performer/engine over a fake shell (same shape as tests/unit/surface/test_input_router.cpp).
// ---------------------------------------------------------------------------------------------------------------
struct FakeShell final : surface::ShellPort
{
    std::vector<hal::ControlEvent> forwarded;
    std::vector<surface::Destination> opened;
    std::vector<int> hits, openedScenesInMixerOrView, openedSeqScenes;
    std::vector<std::pair<int, int>> openedTrackViews, openedTrackPatEditors;
    std::vector<std::tuple<int, int, int>> openedTrackPatterns;
    int backs = 0, selected = 0, bar = 0;
    int focusSceneIdx = -1;
    int sceneViewOpens = 0, togglePatternEdits = 0;
    bool inScene = false, inTrack = false, inMix = false;

    void forward(const hal::ControlEvent& e, double) override { forwarded.push_back(e); }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    void trackHit(int t, double) override { hits.push_back(t); }
    bool showing(surface::Destination) const override { return false; }
    void open(surface::Destination d) override { opened.push_back(d); }
    void back() override { ++backs; }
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
        openedTrackViews.emplace_back(s, t);
    }
    void openSequenceForScene(int s) override { openedSeqScenes.push_back(s); }
    void openPatternEditorForTrack(int s, int t) override { openedTrackPatEditors.emplace_back(s, t); }
    void openTrackPattern(int s, int t, int p) override { openedTrackPatterns.emplace_back(s, t, p); }
    void toggleContextualPatternEditor() override { ++togglePatternEdits; }
};

void runBlocks(engine::Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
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
    std::unique_ptr<engine::Engine> engine = [] {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig {});
        return e;
    }();
    engine::bridge::EngineBridge bridge {*engine};
    edit::CommandBus bus;
    domain::Performer perf {bus, &bridge};
    FakeShell shell;
    surface::InputRouter router {perf, shell};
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
    // (rack, track) of the Pad-sourced On events the engine applied in one block.
    std::vector<std::pair<int, int>> playedOn()
    {
        runBlocks(*engine, 1);
        std::vector<std::pair<int, int>> out;
        for (const auto& n : engine->router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
                out.emplace_back(n.rack, n.track);
        return out;
    }
};

// The matching rules of KeyChords.cpp, restated so the specificity property is checked independently of table order.
bool chordTargets(const surface::Chord& ch, Control c) noexcept
{
    switch (ch.target)
    {
    case surface::Target::Control: return ch.control == c;
    case surface::Target::AnyPad: return hal::isPad(c);
    case surface::Target::AnyKnob: return hal::isKnob(c);
    }
    return false;
}

bool chordWhen(surface::When w, const surface::ChordContext& ctx) noexcept
{
    switch (w)
    {
    case surface::When::Always: return true;
    case surface::When::ScaleLit: return ctx.mode == PadMode::Scale;
    case surface::When::SliceLit: return ctx.mode == PadMode::Slice;
    case surface::When::MuteMode: return ctx.mode == PadMode::Mute;
    case surface::When::NotMuteMode: return ctx.mode != PadMode::Mute;
    case surface::When::RecFree: return (ctx.captures & surface::kCaptureRec) == 0;
    }
    return false;
}

bool chordMatches(const surface::Chord& ch, Control c, const surface::ChordContext& ctx) noexcept
{
    return (ctx.held & ch.held) == ch.held && chordTargets(ch, c) && chordWhen(ch.when, ctx);
}
} // namespace

// ---------------------------------------------------------------------------------------------------------------
// 1. KeyChords specificity (DD-P1-13 / BL-W9-03).
// ---------------------------------------------------------------------------------------------------------------
TEST_CASE("pr_c1: findChord always returns the most specific matching row for every control/context",
          "[pr_c1][surface][chords][specificity]")
{
    constexpr std::uint8_t kHelds[] = {0, surface::kHeldShift, surface::kHeldPattern, surface::kHeldMute,
                                       surface::kHeldShift | surface::kHeldPattern,
                                       surface::kHeldShift | surface::kHeldMute,
                                       surface::kHeldPattern | surface::kHeldMute,
                                       surface::kHeldShift | surface::kHeldPattern | surface::kHeldMute};
    constexpr PadMode kModes[] = {PadMode::Play, PadMode::Track, PadMode::Mute, PadMode::Slice, PadMode::Scale};
    constexpr std::uint32_t kCaptures[] = {0, surface::kCaptureRec};

    for (int ci = 0; ci < static_cast<int>(Control::Count); ++ci)
    {
        const auto c = static_cast<Control>(ci);
        for (const auto held : kHelds)
            for (const auto mode : kModes)
                for (const auto captures : kCaptures)
                {
                    surface::ChordContext ctx;
                    ctx.held = held;
                    ctx.mode = mode;
                    ctx.captures = captures;

                    // The expected winner: highest popcount, first row in table order on a tie.
                    const surface::Chord* expected = nullptr;
                    int bestSpecificity = -1;
                    for (const auto& ch : surface::kChords)
                        if (chordMatches(ch, c, ctx) && std::popcount(ch.held) > bestSpecificity)
                        {
                            expected = &ch;
                            bestSpecificity = static_cast<int>(std::popcount(ch.held));
                        }

                    const surface::Chord* got = surface::findChord(c, ctx);
                    REQUIRE(got == expected);
                    if (got != nullptr)
                    {
                        CHECK(static_cast<int>(std::popcount(got->held)) == bestSpecificity);
                        // No matching subset row may ever outrank the returned one.
                        for (const auto& ch : surface::kChords)
                            if (chordMatches(ch, c, ctx))
                                CHECK(std::popcount(got->held) >= std::popcount(ch.held));
                    }
                }
    }
}

TEST_CASE("pr_c1: findChord specificity beats subset chords and keeps table order on a tie",
          "[pr_c1][surface][chords][specificity]")
{
    const auto find = [](Control c, std::uint8_t held, PadMode mode = PadMode::Play, std::uint32_t captures = 0) {
        surface::ChordContext ctx;
        ctx.held = held;
        ctx.mode = mode;
        ctx.captures = captures;
        return surface::findChord(c, ctx);
    };

    // MUTE | SHIFT (2 bits) beats both MUTE alone and SHIFT alone in MUTE mode.
    const auto* both = find(Control::Pad3, surface::kHeldMute | surface::kHeldShift);
    REQUIRE(both != nullptr);
    CHECK(both->action == surface::ChordAction::MuteOthers);
    CHECK(std::popcount(both->held) == 2);
    const auto* muteOnly = find(Control::Pad3, surface::kHeldMute);
    REQUIRE(muteOnly != nullptr);
    CHECK(muteOnly->action == surface::ChordAction::Solo);
    const auto* shiftMuteMode = find(Control::Pad3, surface::kHeldShift, PadMode::Mute);
    REQUIRE(shiftMuteMode != nullptr);
    CHECK(shiftMuteMode->action == surface::ChordAction::MuteOthers);

    // PATTERN | SHIFT (2 bits) beats SHIFT alone.
    const auto* patternShift = find(Control::Pad3, surface::kHeldPattern | surface::kHeldShift);
    REQUIRE(patternShift != nullptr);
    CHECK(patternShift->action == surface::ChordAction::ClearTriggers);
    CHECK(std::popcount(patternShift->held) == 2);
    const auto* shiftOnly = find(Control::Pad3, surface::kHeldShift);
    REQUIRE(shiftOnly != nullptr);
    CHECK(shiftOnly->action == surface::ChordAction::PauseTrack);

    // All three held: two 2-bit rows match; the earlier table row (MUTE|SHIFT) wins the tie.
    const auto* all =
        find(Control::Pad3, surface::kHeldMute | surface::kHeldShift | surface::kHeldPattern);
    REQUIRE(all != nullptr);
    CHECK(all->action == surface::ChordAction::MuteOthers);
    CHECK(all->held == (surface::kHeldMute | surface::kHeldShift));

    // The bare 0-bit row never shadows the 1-bit row (and is still found alone).
    const auto* shiftUsb = find(Control::UsbStop, surface::kHeldShift);
    REQUIRE(shiftUsb != nullptr);
    CHECK(shiftUsb->action == surface::ChordAction::ExitToBootmenu);
    const auto* bareUsb = find(Control::UsbStop, surface::kHeldNone);
    REQUIRE(bareUsb != nullptr);
    CHECK(bareUsb->action == surface::ChordAction::SafeEject);

    // Context gates stay intact: REC captured means no undo-recording chord; SCALE/SLICE lit means the SET chords.
    CHECK(find(Control::Rec, surface::kHeldShift, PadMode::Play, surface::kCaptureRec) == nullptr);
    REQUIRE(find(Control::Rec, surface::kHeldShift) != nullptr);
    CHECK(find(Control::Rec, surface::kHeldShift)->action == surface::ChordAction::UndoRecordingPass);
    CHECK(find(Control::PadModeScale, surface::kHeldShift) == nullptr);
    REQUIRE(find(Control::PadModeScale, surface::kHeldShift, PadMode::Scale) != nullptr);
    CHECK(find(Control::PadModeScale, surface::kHeldShift, PadMode::Scale)->action ==
          surface::ChordAction::SetScale);
    REQUIRE(find(Control::PadModeSlice, surface::kHeldShift, PadMode::Slice) != nullptr);
    CHECK(find(Control::PadModeSlice, surface::kHeldShift, PadMode::Slice)->action ==
          surface::ChordAction::SetSlice);

    // No modifier and no matching row: nothing.
    CHECK(find(Control::Pad3, surface::kHeldNone) == nullptr);
}

// ---------------------------------------------------------------------------------------------------------------
// 2. Hold watchdog (BL-11).
// ---------------------------------------------------------------------------------------------------------------
TEST_CASE("pr_c1: SCENE hold watchdog auto-releases at kHoldWatchdogMs without a release (BL-11)",
          "[pr_c1][surface][watchdog][scene]")
{
    CHECK(surface::InputRouter::kHoldWatchdogMs == 15000.0);

    SECTION("exact 15 s boundary; a late release runs no scene action")
    {
        Rig r;
        r.press(Control::Scene);
        REQUIRE(r.router.steps().sceneHeld());
        r.now += surface::InputRouter::kHoldWatchdogMs - 1.0;
        r.router.frame(r.now);
        CHECK(r.router.steps().sceneHeld());
        r.now += 1.0;
        r.router.frame(r.now);
        CHECK_FALSE(r.router.steps().sceneHeld());

        r.release(Control::Scene); // no pending jump / SceneView open any more
        CHECK(r.shell.sceneViewOpens == 0);
        CHECK(r.shell.openedScenesInMixerOrView.empty());

        r.tap(Control::Scene); // a fresh tap still works
        CHECK(r.shell.sceneViewOpens == 1);
    }

    SECTION("pad activity refreshes the deadline")
    {
        Rig r;
        r.press(Control::Scene);
        r.now += 10000.0;
        r.router.frame(r.now);
        CHECK(r.router.steps().sceneHeld());
        r.tap(Control::Pad3);
        r.now += 10000.0; // 20 s after the press, 10 s after the pad
        r.router.frame(r.now);
        CHECK(r.router.steps().sceneHeld());
        r.now += 5000.0;
        r.router.frame(r.now);
        CHECK_FALSE(r.router.steps().sceneHeld());
        r.release(Control::Scene);
    }

    SECTION("a release just before the deadline keeps the normal tap action")
    {
        Rig r;
        r.press(Control::Scene);
        r.now += 14999.0;
        r.router.frame(r.now);
        r.release(Control::Scene);
        CHECK(r.shell.sceneViewOpens == 1);
    }
}

TEST_CASE("pr_c1: PATTERN hold watchdog clears the hold, cascade and pad silencing (BL-11)",
          "[pr_c1][surface][watchdog][pattern]")
{
    Rig r;
    r.press(Control::Pattern);
    REQUIRE(r.router.steps().patternHeld());
    REQUIRE(r.perf.padsSilent());
    r.tap(Control::Pad3); // cascade stage 1: would open SEQ for Scene 2 on release

    r.now += surface::InputRouter::kHoldWatchdogMs - 1.0;
    r.router.frame(r.now);
    CHECK(r.router.steps().patternHeld());
    CHECK(r.perf.padsSilent());

    r.now += 1.0;
    r.router.frame(r.now);
    CHECK_FALSE(r.router.steps().patternHeld());
    CHECK_FALSE(r.perf.padsSilent());

    r.release(Control::Pattern);
    CHECK(r.shell.openedSeqScenes.empty());
    CHECK(r.shell.togglePatternEdits == 0);
}

// ---------------------------------------------------------------------------------------------------------------
// 3. Global Rack View SLICE / SCALE precedence and LED alignment (SSOT-P1-W9A).
// ---------------------------------------------------------------------------------------------------------------
TEST_CASE("pr_c1: Global Rack View SLICE/SCALE pads address Rack = pad and the LEDs stay 1:1",
          "[pr_c1][surface][global][slice][scale]")
{
    using PadLamps = std::array<surface::LampState, 16 + 4>; // 16 pads + the 4 pad-mode keys
    const auto capture = [](Rig& rig) {
        surface::LampFrame f {};
        rig.router.lamps(f, surface::LampFeed {}, rig.now);
        PadLamps out {};
        for (int i = 0; i < 16; ++i)
            out[static_cast<std::size_t>(i)] = f[hal::pad(i + 1)];
        out[16] = f[Control::PadModeTrack];
        out[17] = f[Control::PadModeMute];
        out[18] = f[Control::PadModeSlice];
        out[19] = f[Control::PadModeScale];
        return out;
    };

    Rig g;
    g.shell.inMix = true; // a Global surface that is not SceneView, so pads reach PadModes
    g.shell.focusSceneIdx = -1;
    REQUIRE(surface::isGlobalRackView(g.shell));

    const PadLamps play = capture(g);
    CHECK(play[18].mode == surface::LampMode::Off);
    CHECK(play[19].mode == surface::LampMode::Off);

    // SLICE in Global Rack View: the surface keeps SLICE, the engine's pads are forced to PLAY, and the LEDs are the
    // plain rack/scene lamps of PLAY (the suppressed SLICE key included).
    g.tap(Control::PadModeSlice);
    REQUIRE(g.router.pads().mode() == PadMode::Slice);
    g.router.frame(g.now);
    CHECK(g.perf.padMode() == PadMode::Play);
    const PadLamps slice = capture(g);
    CHECK(slice == play);

    g.press(Control::Pad5);
    CHECK(g.shell.selected == 4);
    CHECK(g.playedOn() == std::vector<std::pair<int, int>> {{4, 4}}); // explicit Rack = pad
    g.release(Control::Pad5);
    g.tap(Control::PadModeSlice);
    REQUIRE(g.router.pads().mode() == PadMode::Play);

    // SCALE in Global Rack View: same precedence, same rack addressing, same LEDs.
    g.tap(Control::PadModeScale);
    REQUIRE(g.router.pads().mode() == PadMode::Scale);
    g.router.frame(g.now);
    CHECK(g.perf.padMode() == PadMode::Play);
    const PadLamps scale = capture(g);
    CHECK(scale == play);

    g.press(Control::Pad9);
    CHECK(g.shell.selected == 8);
    CHECK(g.playedOn() == std::vector<std::pair<int, int>> {{8, 8}});
    g.release(Control::Pad9);
    g.tap(Control::PadModeScale);
    REQUIRE(g.router.pads().mode() == PadMode::Play);

    // A muted Rack's pad is dark in Global SLICE exactly as in Global PLAY: the lamp follows the Rack action.
    g.perf.toggleRackMute(7, 7);
    g.tap(Control::PadModeSlice);
    surface::LampFrame mutedSlice {};
    g.router.lamps(mutedSlice, surface::LampFeed {}, g.now);
    g.tap(Control::PadModeSlice);
    surface::LampFrame mutedPlay {};
    g.router.lamps(mutedPlay, surface::LampFeed {}, g.now);
    CHECK(mutedSlice[hal::pad(8)].mode == surface::LampMode::Off);
    CHECK(mutedSlice[hal::pad(8)] == mutedPlay[hal::pad(8)]);

    // Focused Rack (focusedScene >= 0): SLICE is a real slice mode, its key lights, and pads stay on the focused Rack.
    Rig f;
    f.shell.inMix = true;
    f.shell.focusSceneIdx = 0;
    REQUIRE_FALSE(surface::isGlobalRackView(f.shell));
    f.tap(Control::PadModeSlice);
    REQUIRE(f.router.pads().mode() == PadMode::Slice);
    f.router.frame(f.now);
    CHECK(f.perf.padMode() == PadMode::Slice);
    surface::LampFrame focused {};
    f.router.lamps(focused, surface::LampFeed {}, f.now);
    CHECK(focused[Control::PadModeSlice].mode == surface::LampMode::On);
    f.press(Control::Pad5);
    CHECK(f.shell.selected == 0); // focused SLICE keeps the selected track (no Rack = pad select)
    CHECK(f.playedOn() == std::vector<std::pair<int, int>> {{0, 0}}); // focused Rack 0, selected track 0
    f.release(Control::Pad5);
}
