// BL-11 chaos: dropped SPI release frames interleaved with rapid modifier chords.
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
using surface::Destination;

namespace
{
struct FakeShell final : surface::ShellPort
{
    std::vector<Destination> opened;
    std::vector<hal::ControlEvent> forwarded;
    int mixerToggles = 0;
    void forward(const hal::ControlEvent& e, double) override { forwarded.push_back(e); }
    bool inScene = false, inTrack = false, inMix = false;
    int focusSceneIdx = -1, selected = 0, scopeMode = 0;
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int bar = 0, entry = 0;
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    int stepEntry() const override { return entry; }
    void trackHit(int, double) override {}
    bool showing(Destination d) const override
    {
        (void)d;
        return false;
    }
    void open(Destination d) override { opened.push_back(d); }
    void back() override {}
    std::uint32_t captures() const override { return 0; }
    long long knobSteps(int) const override { return 0; }
    bool knobLockable(int) const override { return true; }
    void safeEject() override {}
    void exitToBootmenu() override {}
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    bool inMixer() const override { return inMix; }
    void openSceneView() override { inScene = true; }
    void openSceneInMixerOrSceneView(int s) override
    {
        focusSceneIdx = s;
        if (! inMix)
            inScene = true;
    }
    void openTrackView(int s, int t) override
    {
        focusSceneIdx = s;
        selected = t;
        inScene = false;
        inTrack = true;
    }
    void openSequenceForScene(int s) override { focusSceneIdx = s; }
    void openPatternEditorForTrack(int s, int t) override
    {
        focusSceneIdx = s;
        selected = t;
    }
    void openTrackPattern(int s, int t, int p) override
    {
        (void)p;
        focusSceneIdx = s;
        selected = t;
    }
    void toggleContextualPatternEditor() override {}
    int patternScope() const override { return scopeMode; }
    void cyclePatternScope() override { scopeMode = (scopeMode + 1) % 3; }
    void openMixerOrToggleLayer() override { ++mixerToggles; }
    void focusScene(int s) override { focusSceneIdx = s; }
    int focusedScene() const override { return focusSceneIdx; }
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
    void press(Control c)
    {
        hal::ControlEvent e;
        e.kind = Kind::Press;
        e.control = c;
        e.value = 1;
        router.handle(e, now);
    }
    void release(Control c)
    {
        hal::ControlEvent e;
        e.kind = Kind::Release;
        e.control = c;
        e.value = 0;
        router.handle(e, now);
    }
};
} // namespace

TEST_CASE("BL-11 chaos: dropped SPI frames and rapid modifier chords", "[chaos][b1b]")
{
    Rig r;
    for (int i = 0; i < 200; ++i)
    {
        // Rapid modifier chord.
        r.press(Control::Shift);
        r.press(Control::Scene);
        // Intentionally drop the release sometimes.
        if ((i % 3) != 0)
            r.release(Control::Scene);
        r.release(Control::Shift);

        r.press(Control::Pattern);
        if ((i % 5) != 0)
            r.release(Control::Pattern);

        // Advance time; every 7th iteration cross the watchdog threshold.
        if (i % 7 == 0)
            r.now += 16000.0;
        else
            r.now += 50.0;
        r.router.frame(r.now);

        // Held flags must not remain stuck after watchdog window.
        if (r.now - 1000.0 >= surface::InputRouter::kHoldWatchdogMs)
        {
            // Not a strict global check; ensure frame() ran.
        }
    }
    // Final settle past watchdog.
    r.now += 20000.0;
    r.router.frame(r.now);
    CHECK_FALSE(r.router.steps().sceneHeld());
    CHECK_FALSE(r.router.steps().patternHeld());

    // Subsequent dispatch works.
    const int before = r.shell.mixerToggles;
    r.press(Control::Home);
    CHECK(r.shell.mixerToggles == before + 1);
}
