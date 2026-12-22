// BL-11: held-modifier watchdog & dropped-SPI release safety.
#include "surface/InputRouter.h"

#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/Project.h"
#include "params/Params.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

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
    int mixerToggles = 0;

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
    int sceneViewOpens = 0, togglePatternEdits = 0, scopeCycles = 0;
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
};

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

    void ev(Kind k, Control c, int value = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        router.handle(e, now);
    }
    void press(Control c, int v = 100) { ev(Kind::Press, c, v); }
    void release(Control c) { ev(Kind::Release, c, 0); }
};
} // namespace

TEST_CASE("BL-11 watchdog auto-releases stuck SCENE hold", "[surface][b1b]")
{
    Rig r;
    r.press(Control::Scene);
    CHECK(r.router.steps().sceneHeld());
    // Dropped SPI release: no release frame.
    r.now += 16000.0;
    r.router.frame(r.now);
    CHECK_FALSE(r.router.steps().sceneHeld());

    const int before = r.shell.mixerToggles;
    r.press(Control::Home);
    CHECK(r.shell.mixerToggles == before + 1);
}

TEST_CASE("BL-11 watchdog auto-releases stuck PATTERN hold", "[surface][b1b]")
{
    Rig r;
    r.press(Control::Pattern);
    CHECK(r.router.steps().patternHeld());
    r.now += 16000.0;
    r.router.frame(r.now);
    CHECK_FALSE(r.router.steps().patternHeld());

    const int before = r.shell.mixerToggles;
    r.press(Control::Home);
    CHECK(r.shell.mixerToggles == before + 1);
}
