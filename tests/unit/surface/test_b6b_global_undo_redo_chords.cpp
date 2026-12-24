// PR-B6B Pass 2 (Forensic QA): Global screen-agnostic Undo/Redo chords (SHIFT+BACK, SHIFT+HOME tap
// vs 600 ms hold -> UTILITY), live-take / open CommandGroup guard, and cross-rack 16x16 Undo/Redo
// syncing model and engine cleanly without corrupting unrelated racks.
#include "surface/InputRouter.h"
#include "surface/ShellPort.h"

#include "base/rt/RealtimeContract.h"
#include "domain/EngineSync.h"
#include "edit/Command.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "hal/Input.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
using namespace surface;

namespace
{
class EmptyLabelCommand final : public edit::Command
{
public:
    explicit EmptyLabelCommand(int nextVal) : edit::Command(edit::CommandKind::Other), next_(nextVal) {}
    std::string_view label() const override { return ""; }
    void apply(model::Project& p) override { p.settings.currentPattern = next_; }
    std::unique_ptr<edit::Command> inverse(const model::Project& before) const override
    {
        return std::make_unique<EmptyLabelCommand>(before.settings.currentPattern);
    }
    void collectChanges(edit::ChangeSet&) const override {}
    std::size_t sizeBytes() const override { return sizeof(*this); }

private:
    int next_;
};

struct ChordShell final : ShellPort
{
    int selected = 0;
    int bar = 0;
    int focusSceneIdx = -1;
    std::uint32_t capture = kCaptureNone;
    bool inScene = false;
    bool inTrack = false;
    bool globalMixer = false;
    Destination showingNow = Destination::SetSlice;
    bool showingAny = false;
    int backs = 0;
    int mixerToggles = 0;
    int utilityOpens = 0;
    std::vector<hal::ControlEvent> forwarded;
    std::vector<std::string> toasts;

    void forward(const hal::ControlEvent& e, double) override { forwarded.push_back(e); }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    bool showing(Destination d) const override { return showingAny && showingNow == d; }
    void open(Destination d) override
    {
        showingAny = true;
        showingNow = d;
    }
    void back() override
    {
        ++backs;
        showingAny = false;
    }
    std::uint32_t captures() const override { return capture; }
    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    bool inMixer() const override { return globalMixer; }
    bool inGlobalMixerLayer() const override { return globalMixer; }
    void openMixerOrToggleLayer() override { ++mixerToggles; }
    void openUtility() override { ++utilityOpens; }
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
};

void runBlocks(engine::Engine& eng, int blocks, std::array<float*, engine::Engine::kOutputs>& out)
{
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io{};
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

struct ChordRig
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    ChordShell shell;
    InputRouter router{perf, shell};
    double now = 1000.0;

    void ev(Kind k, Control c, int value = 100)
    {
        hal::ControlEvent e{};
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = hal::kSourceKeyboard;
        router.handle(e, now);
    }
    void press(Control c) { ev(Kind::Press, c, 100); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void shiftBack()
    {
        press(Control::Shift);
        now += 10.0;
        press(Control::Back);
        now += 10.0;
        release(Control::Back);
        now += 10.0;
        release(Control::Shift);
        now += 10.0;
    }
};

struct EngineChordRig
{
    std::unique_ptr<engine::Engine> eng = []
    {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig{});
        return e;
    }();
    engine::bridge::EngineBridge bridge{*eng};
    domain::EngineSync sync{bridge, eng->fx()};
    edit::CommandBus bus;
    domain::Performer perf{bus, &bridge};
    ChordShell shell;
    InputRouter router{perf, shell};
    std::vector<std::vector<float>> bufs;
    std::array<float*, engine::Engine::kOutputs> out{};
    double now = 1000.0;

    EngineChordRig()
    {
        bufs.reserve(engine::Engine::kOutputs);
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
        {
            bufs.push_back(std::vector<float>(engine::kBlockFrames, 0.0f));
            out[static_cast<std::size_t>(c)] = bufs.back().data();
        }
        bus.setApplyHook([this](const edit::ChangeSet& changes, const model::Project& proj)
                         { sync.apply(changes, proj); });
        sync.installProject(bus.project(), [this] { pump(1); });
        pump(4);
    }

    void pump(int blocks) { runBlocks(*eng, blocks, out); }
    void ev(Kind k, Control c, int value = 100)
    {
        hal::ControlEvent e{};
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = hal::kSourceKeyboard;
        router.handle(e, now);
    }
    void press(Control c) { ev(Kind::Press, c, 100); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void shiftBack()
    {
        press(Control::Shift);
        now += 10.0;
        press(Control::Back);
        now += 10.0;
        release(Control::Back);
        now += 10.0;
        release(Control::Shift);
        now += 10.0;
    }
    void shiftHomeTap()
    {
        press(Control::Shift);
        now += 10.0;
        press(Control::Home);
        now += 100.0;
        router.frame(now);
        release(Control::Home);
        now += 10.0;
        release(Control::Shift);
        now += 10.0;
    }
};
} // namespace

TEST_CASE("SHIFT+BACK triggers global Undo with toast across all screens without plain back navigation",
          "[b6b][surface]")
{
    ChordRig r;

    auto hasBackPress = [](const std::vector<hal::ControlEvent>& events)
    {
        for (const auto& ev : events)
            if (ev.control == Control::Back && ev.kind == Kind::Press)
                return true;
        return false;
    };

    // Empty stack -> "Nothing to undo"
    r.shiftBack();
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Nothing to undo");
    CHECK(r.shell.backs == 0);
    CHECK_FALSE(hasBackPress(r.shell.forwarded));

    // Verify across 5 distinct screen configurations
    const std::array<std::string_view, 5> screens = {"Home", "Mixer", "Sequence", "SetSlice", "Track"};
    for (std::size_t i = 0; i < screens.size(); ++i)
    {
        r.shell.inScene = (i == 0);
        r.shell.globalMixer = (i == 1);
        r.shell.capture = (i == 2) ? (kCaptureSteps | kCaptureBars) : (i == 3 ? kCapturePads : kCaptureNone);
        r.shell.showingAny = (i == 3);
        r.shell.showingNow = Destination::SetSlice;
        r.shell.inTrack = (i == 4);
        r.shell.focusSceneIdx = (i <= 1) ? -1 : static_cast<int>(i);
        r.shell.forwarded.clear();
        r.shell.toasts.clear();

        const int step = static_cast<int>(i);
        REQUIRE(r.perf.setStepTrigger(0, 0, 0, step, true));
        const std::string expected = "Undo: " + std::string(r.perf.undoLabel());

        r.shiftBack();
        CHECK(r.perf.stepTrig(0, 0, 0, step) == 0);
        REQUIRE(r.shell.toasts.size() == 1u);
        CHECK(r.shell.toasts.back() == expected);
        CHECK(r.shell.backs == 0);
        CHECK_FALSE(hasBackPress(r.shell.forwarded));
    }

    // Empty command label -> plain "Undo"
    r.shell.toasts.clear();
    REQUIRE(r.bus.execute(std::make_unique<EmptyLabelCommand>(3)));
    r.shiftBack();
    CHECK(r.bus.project().settings.currentPattern == 0);
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Undo");

    // Active TrackLength step-key mode: SHIFT+BACK performs Undo and does NOT exit TrackLength
    r.press(Control::Shift);
    r.now += 10.0;
    r.press(Control::Pattern);
    r.now += 10.0;
    r.release(Control::Pattern);
    r.now += 10.0;
    r.press(Control::Pattern);
    r.now += 10.0;
    r.release(Control::Pattern);
    r.now += 10.0;
    r.release(Control::Shift);
    r.now += 10.0;
    REQUIRE(r.router.steps().mode() == KeyMode::TrackLength);
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 9, true));
    r.shiftBack();
    CHECK(r.router.steps().mode() == KeyMode::TrackLength);
    CHECK(r.perf.stepTrig(0, 0, 0, 9) == 0);

    // Plain BACK (no SHIFT) exits TrackLength instead of undoing
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 10, true));
    r.press(Control::Back);
    r.now += 10.0;
    r.release(Control::Back);
    CHECK(r.router.steps().mode() == KeyMode::Off);
    CHECK(r.perf.stepTrig(0, 0, 0, 10) == 1);

    // Plain BACK with KeyMode::Off forwards Control::Back to shell without undoing
    r.shell.forwarded.clear();
    r.press(Control::Back);
    r.now += 10.0;
    r.release(Control::Back);
    CHECK(r.perf.stepTrig(0, 0, 0, 10) == 1);
    REQUIRE_FALSE(r.shell.forwarded.empty());
    CHECK(r.shell.forwarded.front().control == Control::Back);
}

TEST_CASE("SHIFT+BACK and SHIFT+HOME respect !bus_.inGroup() live-take guard", "[b6b][surface]")
{
    ChordRig r;
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 0, true));
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 1, true));
    REQUIRE(r.perf.undo()); // redo stack holds step 1

    // Open live-take CommandGroup
    r.bus.beginGroup("RECORD");
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 2, true));
    REQUIRE(r.bus.inGroup());

    r.shell.toasts.clear();
    r.shiftBack();
    CHECK(r.bus.inGroup());
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 1);
    CHECK(r.perf.stepTrig(0, 0, 0, 2) == 1);
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Nothing to undo");

    // SHIFT+HOME short tap is also suppressed while inGroup()
    r.shell.toasts.clear();
    r.press(Control::Shift);
    r.now += 10.0;
    r.press(Control::Home);
    r.now += 100.0;
    r.router.frame(r.now);
    r.release(Control::Home);
    r.now += 10.0;
    r.release(Control::Shift);
    CHECK(r.bus.inGroup());
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 0);
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Nothing to redo");

    // Closing the group re-enables SHIFT+BACK and reverts the full RECORD pass atomically
    r.bus.endGroup();
    r.shell.toasts.clear();
    r.shiftBack();
    CHECK(r.perf.stepTrig(0, 0, 0, 2) == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 1);
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Undo: RECORD");
}

TEST_CASE("SHIFT+HOME short tap triggers Redo (599 ms boundary) and hold >= 600 ms opens UTILITY suppressing Redo",
          "[b6b][surface]")
{
    ChordRig r;

    // Empty redo stack -> "Nothing to redo"
    r.shell.capture = kCaptureSteps | kCaptureBars;
    r.press(Control::Shift);
    r.now += 10.0;
    r.press(Control::Home);
    r.now += 100.0;
    r.router.frame(r.now);
    r.release(Control::Home);
    r.now += 10.0;
    r.release(Control::Shift);
    r.now += 10.0;
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Nothing to redo");
    CHECK(r.shell.utilityOpens == 0);
    CHECK(r.shell.mixerToggles == 0);

    // Prepare undoable + redoable mutation
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 3, true));
    const std::string expectedLabel = std::string(r.perf.undoLabel());
    REQUIRE(r.perf.undo());
    REQUIRE(r.perf.stepTrig(0, 0, 0, 3) == 0);

    // Boundary 599 ms: does NOT open UTILITY, triggers Redo on release
    r.shell.toasts.clear();
    r.now = 1000.0;
    r.press(Control::Shift);
    r.press(Control::Home); // shiftHomePressMs_ = 1000.0
    r.now = 1599.0;         // dt = 599.0 < 600.0
    r.router.frame(r.now);
    CHECK(r.shell.utilityOpens == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 3) == 0);
    r.release(Control::Home);
    r.release(Control::Shift);
    CHECK(r.shell.utilityOpens == 0);
    CHECK(r.shell.mixerToggles == 0);
    CHECK(r.perf.stepTrig(0, 0, 0, 3) == 1);
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Redo: " + expectedLabel);

    // Boundary 600 ms: opens UTILITY once and suppresses Redo on subsequent release
    REQUIRE(r.perf.undo());
    REQUIRE(r.perf.stepTrig(0, 0, 0, 3) == 0);
    r.shell.toasts.clear();
    r.now = 2000.0;
    r.press(Control::Shift);
    r.press(Control::Home); // shiftHomePressMs_ = 2000.0
    r.now = 2599.0;
    r.router.frame(r.now);
    CHECK(r.shell.utilityOpens == 0);
    r.now = 2600.0; // exact threshold
    r.router.frame(r.now);
    CHECK(r.shell.utilityOpens == 1);
    r.now = 2800.0; // repeated frame must not re-fire
    r.router.frame(r.now);
    CHECK(r.shell.utilityOpens == 1);
    r.release(Control::Home);
    r.release(Control::Shift);
    CHECK(r.perf.stepTrig(0, 0, 0, 3) == 0);
    CHECK(r.shell.toasts.empty());

    // Empty redo label -> plain "Redo"
    REQUIRE(r.bus.execute(std::make_unique<EmptyLabelCommand>(5)));
    REQUIRE(r.perf.undo());
    r.shell.toasts.clear();
    r.now = 3000.0;
    r.press(Control::Shift);
    r.press(Control::Home);
    r.now = 3100.0;
    r.release(Control::Shift); // releasing SHIFT before HOME still completes the short-tap redo
    r.release(Control::Home);
    CHECK(r.bus.project().settings.currentPattern == 5);
    REQUIRE(r.shell.toasts.size() == 1u);
    CHECK(r.shell.toasts.back() == "Redo");

    // Plain HOME (no SHIFT) opens Mixer / toggles layer and never triggers Redo or UTILITY
    r.shell.toasts.clear();
    r.press(Control::Home);
    r.release(Control::Home);
    CHECK(r.shell.mixerToggles == 1);
    CHECK(r.shell.utilityOpens == 1);
    CHECK(r.shell.toasts.empty());
}

TEST_CASE("Cross-rack 16x16 SHIFT+BACK and SHIFT+HOME undo/redo revert and reapply atomically in model and engine",
          "[b6b][surface]")
{
    EngineChordRig r;

    // Baseline state on Rack A (Rack 0)
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 0, true));
    REQUIRE(r.perf.setTrackLoop(0, 0, 0, 0, 16));
    r.pump(4);
    REQUIRE_FALSE(r.eng->mixer().rackBus(0).mute);
    REQUIRE_FALSE(r.eng->mixer().strip(0, 0).mute);

    // Focus Rack B (Rack 5), mutate Rack B via an atomic multi-rack commit and a single edit
    r.shell.focusScene(5);
    std::array<std::uint16_t, base::kRacks> trackMask{};
    trackMask[5] = 1u << 3;
    trackMask[15] = 1u << 7;
    REQUIRE(r.perf.applyCommittedMuteLatch((1u << 5) | (1u << 15), trackMask));
    r.pump(4);
    REQUIRE(r.eng->mixer().rackBus(5).mute);
    REQUIRE(r.eng->mixer().rackBus(15).mute);
    REQUIRE(r.eng->mixer().strip(5, 3).mute);
    REQUIRE(r.eng->mixer().strip(15, 7).mute);
    REQUIRE((r.eng->emitRacksMask() & (1u << 5)) == 0u);
    REQUIRE((r.eng->emitRacksMask() & (1u << 15)) == 0u);

    // Switch focus back to Rack A (Rack 0) and press SHIFT+BACK -> reverts Rack 5 & 15 atomically, leaves Rack 0 intact
    r.shell.focusScene(0);
    r.shiftBack();
    r.pump(4);
    CHECK_FALSE(r.perf.rackBus(5, 5).mute);
    CHECK_FALSE(r.perf.rackBus(15, 15).mute);
    CHECK_FALSE(r.perf.track(5, 3).muted);
    CHECK_FALSE(r.perf.track(15, 7).muted);
    CHECK_FALSE(r.eng->mixer().rackBus(5).mute);
    CHECK_FALSE(r.eng->mixer().rackBus(15).mute);
    CHECK_FALSE(r.eng->mixer().strip(5, 3).mute);
    CHECK_FALSE(r.eng->mixer().strip(15, 7).mute);
    CHECK((r.eng->emitRacksMask() & (1u << 5)) != 0u);
    CHECK((r.eng->emitRacksMask() & (1u << 15)) != 0u);
    CHECK(r.shell.toasts.back() == "Undo: MUTE LATCH");
    // Rack A untouched
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 1);
    CHECK_FALSE(r.eng->mixer().rackBus(0).mute);
    CHECK_FALSE(r.eng->mixer().strip(0, 0).mute);

    // Press SHIFT+HOME tap while still focused on Rack A -> reapplies Rack 5 & 15 atomically, leaves Rack A intact
    r.shiftHomeTap();
    r.pump(4);
    CHECK(r.perf.rackBus(5, 5).mute);
    CHECK(r.perf.rackBus(15, 15).mute);
    CHECK(r.perf.track(5, 3).muted);
    CHECK(r.perf.track(15, 7).muted);
    CHECK(r.eng->mixer().rackBus(5).mute);
    CHECK(r.eng->mixer().rackBus(15).mute);
    CHECK(r.eng->mixer().strip(5, 3).mute);
    CHECK(r.eng->mixer().strip(15, 7).mute);
    CHECK((r.eng->emitRacksMask() & (1u << 5)) == 0u);
    CHECK((r.eng->emitRacksMask() & (1u << 15)) == 0u);
    CHECK(r.shell.toasts.back() == "Redo: MUTE LATCH");
    // Rack A still untouched
    CHECK(r.perf.stepTrig(0, 0, 0, 0) == 1);
    CHECK_FALSE(r.eng->mixer().rackBus(0).mute);
    CHECK_FALSE(r.eng->mixer().strip(0, 0).mute);
}
