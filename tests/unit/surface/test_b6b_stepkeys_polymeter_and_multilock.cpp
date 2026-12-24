// PR-B6B Pass 2 (Forensic QA): StepKeys polymeter TrackLength mode, LampRules::trackLengthLamps,
// out-of-loop dimming and UI-side polymetric playhead, and Multi-Step P-Lock hold tracking /
// atomic "MULTI-STEP LOCK" undo group via surface + domain::Performer + edit::CommandBus.
//
// Module boundary note: tests_surface links app::surface only (no app::gui or app::app).
// SurfaceShell::forward mirrors ModelParamSource::setLockMulti's CommandBus "MULTI-STEP LOCK"
// grouping protocol directly against edit::SetStepLock.
#include "surface/InputRouter.h"
#include "surface/LampRules.h"
#include "surface/ShellPort.h"
#include "surface/StepKeys.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "hal/Input.h"
#include "model/Project.h"
#include "model/TrackLoop.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;
using namespace surface;

namespace
{
struct SurfaceShell final : ShellPort
{
    int selected = 0;
    int bar = 0;
    int focusSceneIdx = -1;
    int scopeMode = 0;
    int entry = 0;
    int backs = 0;
    std::uint32_t capture = kCaptureNone;
    bool inScene = false;
    bool inTrack = false;
    bool lockable = true;
    std::vector<hal::ControlEvent> forwarded;
    std::vector<std::string> toasts;

    // Optional multi-step P-lock handler invoked when a forwarded knob turn arrives while steps are held.
    edit::CommandBus* bus = nullptr;
    const StepKeys* steps = nullptr;
    int lockPattern = 0;
    int lockSceneFallback = 0;
    double lockValue = 0.5;
    int multiLockGroups = 0;
    int singleLocks = 0;

    void forward(const hal::ControlEvent& e, double) override
    {
        forwarded.push_back(e);
        if (bus != nullptr && steps != nullptr && hal::isKnob(e.control) && e.kind == Kind::Turn && lockable)
        {
            const std::uint16_t mask = steps->heldMask();
            const int count = std::popcount(mask);
            if (count == 0)
                return;
            const int sceneIdx = editScene(*this, lockSceneFallback);
            const int barOffset = std::clamp(bar, 0, StepKeys::kBars - 1) * StepKeys::kKeys;
            if (count >= 2)
            {
                ++multiLockGroups;
                const bool ownGroup = ! bus->inGroup();
                if (ownGroup)
                    bus->beginGroup("MULTI-STEP LOCK");
                for (int k = 0; k < StepKeys::kKeys; ++k)
                {
                    if (((mask >> k) & 1u) == 0u)
                        continue;
                    edit::StepAt at{base::SceneIndex{sceneIdx}, base::PatternIndex{lockPattern},
                                    base::TrackIndex{selected}, barOffset + k};
                    edit::SetStepLock::Lock lock{};
                    lock.value = lockValue;
                    bus->execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Volume, lock));
                }
                if (ownGroup)
                    bus->endGroup();
            }
            else
            {
                ++singleLocks;
                const int k = std::countr_zero(mask);
                edit::StepAt at{base::SceneIndex{sceneIdx}, base::PatternIndex{lockPattern}, base::TrackIndex{selected},
                                barOffset + k};
                edit::SetStepLock::Lock lock{};
                lock.value = lockValue;
                bus->execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Volume, lock));
            }
        }
    }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    int stepEntry() const override { return entry; }
    bool showing(Destination) const override { return false; }
    void open(Destination) override {}
    void back() override { ++backs; }
    std::uint32_t captures() const override { return capture; }
    bool knobLockable(int) const override { return lockable; }
    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    int patternScope() const override { return scopeMode; }
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
};

struct Rig
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    SurfaceShell shell;
    InputRouter router{perf, shell};
    double now = 1000.0;

    void ev(Kind k, Control c, int value = 100, std::uint8_t source = hal::kSourceKeyboard)
    {
        hal::ControlEvent e{};
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = source;
        router.handle(e, now);
    }
    void press(Control c, int value = 100) { ev(Kind::Press, c, value); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void tap(Control c)
    {
        press(c);
        now += 20.0;
        release(c);
        now += 20.0;
    }
    void shiftPattern()
    {
        press(Control::Shift);
        now += 20.0;
        press(Control::Pattern);
        now += 20.0;
        release(Control::Pattern);
        now += 20.0;
        release(Control::Shift);
        now += 20.0;
    }
    void turnKnob(int knob1to6, int delta = 1)
    {
        ev(Kind::Turn, hal::knob(knob1to6), delta);
        now += 20.0;
    }
};
} // namespace

TEST_CASE("StepKeys SHIFT+PATTERN cycles Off -> Length -> TrackLength -> Off and BACK exits cleanly", "[b6b][surface]")
{
    Rig r;
    REQUIRE(r.router.steps().mode() == KeyMode::Off);
    REQUIRE_FALSE(r.router.steps().ownsStepKeys());

    // Off -> Length -> TrackLength -> Off via InputRouter SHIFT+PATTERN chords
    r.shiftPattern();
    CHECK(r.router.steps().mode() == KeyMode::Length);
    CHECK(r.router.steps().ownsStepKeys());

    r.shiftPattern();
    CHECK(r.router.steps().mode() == KeyMode::TrackLength);
    CHECK(r.router.steps().ownsStepKeys());

    r.shiftPattern();
    CHECK(r.router.steps().mode() == KeyMode::Off);
    CHECK_FALSE(r.router.steps().ownsStepKeys());

    // Direct StepKeys::patternKey from Pattern -> Length -> TrackLength -> Off
    StepKeys direct(r.perf, r.shell);
    direct.patternKey(true, false);
    direct.patternKey(false, false);
    REQUIRE(direct.mode() == KeyMode::Pattern);
    direct.patternKey(true, true);
    direct.patternKey(false, false);
    CHECK(direct.mode() == KeyMode::Length);
    direct.patternKey(true, true);
    direct.patternKey(false, false);
    CHECK(direct.mode() == KeyMode::TrackLength);
    direct.patternKey(true, true);
    direct.patternKey(false, false);
    CHECK(direct.mode() == KeyMode::Off);

    // BACK exits TrackLength -> Off without forwarding a Back Press to shell
    r.shiftPattern();
    r.shiftPattern();
    REQUIRE(r.router.steps().mode() == KeyMode::TrackLength);
    r.shell.forwarded.clear();
    r.tap(Control::Back);
    CHECK(r.router.steps().mode() == KeyMode::Off);
    CHECK(r.shell.backs == 0);
    for (const auto& ev : r.shell.forwarded)
        CHECK_FALSE((ev.control == Control::Back && ev.kind == Kind::Press));

    // Plain PATTERN also exits TrackLength -> Off without re-entering Pattern on release
    r.shiftPattern();
    r.shiftPattern();
    REQUIRE(r.router.steps().mode() == KeyMode::TrackLength);
    r.tap(Control::Pattern);
    CHECK(r.router.steps().mode() == KeyMode::Off);

    // Lamp mode indicator reflects TrackLength as patternMode lit
    r.shiftPattern();
    r.shiftPattern();
    LampFrame f{};
    r.router.lamps(f, LampFeed{}, r.now);
    CHECK(f[Control::Pattern].mode == LampMode::On);
    CHECK(f[Control::Pattern].rgb == lampcolour::white);
}

TEST_CASE("StepKeys TrackLength single-tap, hold-A-press-B across bars, clamping, and multi-rack isolation",
          "[b6b][surface]")
{
    Rig r;
    REQUIRE(r.perf.setPatternLength(0, 0, 32));
    REQUIRE(r.perf.setPatternLength(3, 0, 32));
    REQUIRE(r.perf.setPatternLength(15, 0, 20));
    r.shell.focusScene(0);
    r.shell.selectTrack(0);
    // SEQUENCE screen captures steps & bars; TrackLength owns them anyway.
    r.shell.capture = kCaptureSteps | kCaptureBars;

    r.shiftPattern();
    r.shiftPattern();
    REQUIRE(r.router.steps().mode() == KeyMode::TrackLength);

    // Single tap on bar 0 STEP 6 sets [0, 6]; release clears anchor so next single tap starts at 0 again
    r.tap(hal::step(6));
    auto span = r.perf.trackLoop(0, 0, 0);
    CHECK(span.start == 0);
    CHECK(span.len == 6);

    r.tap(hal::step(10));
    span = r.perf.trackLoop(0, 0, 0);
    CHECK(span.start == 0);
    CHECK(span.len == 10);

    // Single tap on bar 1 (BAR 2) STEP 4 sets [0, 20] without leaving TrackLength
    r.tap(Control::Bar2);
    CHECK(r.router.steps().mode() == KeyMode::TrackLength);
    CHECK(r.shell.shownBar() == 1);
    r.tap(hal::step(4));
    span = r.perf.trackLoop(0, 0, 0);
    CHECK(span.start == 0);
    CHECK(span.len == 20);

    // Hold STEP 3 on bar 0, navigate to BAR 2 (without exiting TrackLength), press STEP 5 -> [2, 19]
    r.tap(Control::Bar1);
    r.press(hal::step(3));
    r.now += 20.0;
    CHECK(r.perf.trackLoop(0, 0, 0) == model::trackloop::LoopSpan{0, 3});

    r.tap(Control::Bar2);
    CHECK(r.router.steps().mode() == KeyMode::TrackLength);
    CHECK(r.shell.shownBar() == 1);
    r.press(hal::step(5));
    r.now += 20.0;
    CHECK(r.perf.trackLoop(0, 0, 0) == model::trackloop::LoopSpan{2, 19});

    // Releasing B keeps anchor A intact; pressing STEP 8 updates range to [2, 22]
    r.release(hal::step(5));
    r.now += 20.0;
    r.press(hal::step(8));
    r.now += 20.0;
    CHECK(r.perf.trackLoop(0, 0, 0) == model::trackloop::LoopSpan{2, 22});
    r.release(hal::step(8));
    r.now += 20.0;
    r.release(hal::step(3));
    r.now += 20.0;

    // Reverse hold across bars: hold STEP 5 on bar 1 (20), BAR 1, press STEP 3 (2) -> [2, 19]
    r.press(hal::step(5));
    r.now += 20.0;
    r.tap(Control::Bar1);
    r.press(hal::step(3));
    r.now += 20.0;
    CHECK(r.perf.trackLoop(0, 0, 0) == model::trackloop::LoopSpan{2, 19});
    r.release(hal::step(3));
    r.now += 20.0;
    r.release(hal::step(5));
    r.now += 20.0;

    // Switch to Rack 3: anchor cleared and Rack 0 untouched
    r.shell.focusScene(3);
    r.tap(Control::Bar1);
    r.press(hal::step(2));
    r.now += 20.0;
    r.shell.focusScene(15);
    r.shell.selectTrack(2);
    r.tap(Control::Bar2);
    // Clamped bounds on patLen = 20: bar 1 STEP 16 clamps to absStep 19 -> [0, 20]
    r.tap(hal::step(16));
    CHECK(r.perf.trackLoop(15, 0, 2) == model::trackloop::LoopSpan{0, 20});

    // Cross-bar hold on patLen = 20: hold STEP 1 (16), press STEP 12 (clamped 19) -> [16, 4]
    r.press(hal::step(1));
    r.now += 20.0;
    r.press(hal::step(12));
    r.now += 20.0;
    CHECK(r.perf.trackLoop(15, 0, 2) == model::trackloop::LoopSpan{16, 4});
    r.release(hal::step(12));
    r.now += 20.0;
    r.release(hal::step(1));
    r.now += 20.0;

    // Out-of-range BAR checks
    StepKeys direct(r.perf, r.shell);
    CHECK_FALSE(direct.barKey(0));
    CHECK_FALSE(direct.barKey(5));

    // Verify Rack 0, Rack 3, Rack 15 and untouched Rack 1 stayed isolated
    CHECK(r.perf.trackLoop(0, 0, 0) == model::trackloop::LoopSpan{2, 19});
    CHECK(r.perf.trackLoop(3, 0, 0) == model::trackloop::LoopSpan{0, 2});
    CHECK(r.perf.trackLoop(15, 0, 2) == model::trackloop::LoopSpan{16, 4});
    CHECK(r.perf.trackLoop(1, 0, 0) == model::trackloop::LoopSpan{0, 16});
    CHECK(r.perf.trackLoop(0, 0, 1) == model::trackloop::LoopSpan{0, 32});
}

TEST_CASE("LampRules::trackLengthLamps endpoints white, interior trackRgb, outside off, and clamping", "[b6b][surface]")
{
    constexpr std::uint32_t kRgb = 0x00C0FF;

    SECTION("single bar loop [4, 8] in patLen 16")
    {
        LampFrame f{};
        trackLengthLamps(4, 8, 1, 16, kRgb, f);
        for (int k = 0; k < 16; ++k)
        {
            const auto& ls = f[hal::step(k + 1)];
            if (k == 4 || k == 11)
            {
                CHECK(ls.mode == LampMode::On);
                CHECK(ls.rgb == lampcolour::white);
            }
            else if (k > 4 && k < 11)
            {
                CHECK(ls.mode == LampMode::On);
                CHECK(ls.rgb == kRgb);
            }
            else
            {
                CHECK(ls.mode == LampMode::Off);
            }
        }
    }

    SECTION("single-step loop [7, 1]")
    {
        LampFrame f{};
        trackLengthLamps(7, 1, 1, 16, kRgb, f);
        for (int k = 0; k < 16; ++k)
        {
            const auto& ls = f[hal::step(k + 1)];
            if (k == 7)
            {
                CHECK(ls.mode == LampMode::On);
                CHECK(ls.rgb == lampcolour::white);
            }
            else
            {
                CHECK(ls.mode == LampMode::Off);
            }
        }
    }

    SECTION("cross-bar loop [10, 12] in patLen 32")
    {
        LampFrame fBar1{};
        trackLengthLamps(10, 12, 1, 32, kRgb, fBar1);
        for (int k = 0; k < 16; ++k)
        {
            const auto& ls = fBar1[hal::step(k + 1)];
            if (k < 10)
                CHECK(ls.mode == LampMode::Off);
            else if (k == 10)
            {
                CHECK(ls.mode == LampMode::On);
                CHECK(ls.rgb == lampcolour::white);
            }
            else
            {
                CHECK(ls.mode == LampMode::On);
                CHECK(ls.rgb == kRgb);
            }
        }

        LampFrame fBar2{};
        trackLengthLamps(10, 12, 2, 32, kRgb, fBar2);
        for (int k = 0; k < 16; ++k)
        {
            const int step = 16 + k;
            const auto& ls = fBar2[hal::step(k + 1)];
            if (step < 21)
            {
                CHECK(ls.mode == LampMode::On);
                CHECK(ls.rgb == kRgb);
            }
            else if (step == 21)
            {
                CHECK(ls.mode == LampMode::On);
                CHECK(ls.rgb == lampcolour::white);
            }
            else
            {
                CHECK(ls.mode == LampMode::Off);
            }
        }
    }

    SECTION("clamping edge cases (patLen=0, overflow len, overflow start)")
    {
        LampFrame fZero{};
        trackLengthLamps(0, 8, 1, 0, kRgb, fZero);
        for (int k = 0; k < 16; ++k)
            CHECK(fZero[hal::step(k + 1)].mode == LampMode::Off);

        LampFrame fClamp{};
        trackLengthLamps(12, 10, 1, 16, kRgb, fClamp);
        CHECK(fClamp[hal::step(13)].mode == LampMode::On);
        CHECK(fClamp[hal::step(13)].rgb == lampcolour::white);
        CHECK(fClamp[hal::step(14)].rgb == kRgb);
        CHECK(fClamp[hal::step(15)].rgb == kRgb);
        CHECK(fClamp[hal::step(16)].mode == LampMode::On);
        CHECK(fClamp[hal::step(16)].rgb == lampcolour::white);
        CHECK(fClamp[hal::step(12)].mode == LampMode::Off);

        LampFrame fStartClamp{};
        trackLengthLamps(99, 4, 1, 16, kRgb, fStartClamp);
        CHECK(fStartClamp[hal::step(16)].mode == LampMode::On);
        CHECK(fStartClamp[hal::step(16)].rgb == lampcolour::white);
        CHECK(fStartClamp[hal::step(15)].mode == LampMode::Off);
    }

    SECTION("StepKeys::lamps renders TrackLength mode from Performer::trackLoop")
    {
        Rig r;
        REQUIRE(r.perf.setTrackLoop(0, 0, 0, 3, 5));
        r.shiftPattern();
        r.shiftPattern();
        REQUIRE(r.router.steps().mode() == KeyMode::TrackLength);
        const std::uint32_t trRgb = ledColour(r.perf.track(0, 0).colour);
        LampFrame f{};
        r.router.steps().lamps(f, 0, 0.0, false);
        CHECK(f[hal::step(4)].mode == LampMode::On);
        CHECK(f[hal::step(4)].rgb == lampcolour::white);
        CHECK(f[hal::step(5)].rgb == trRgb);
        CHECK(f[hal::step(6)].rgb == trRgb);
        CHECK(f[hal::step(7)].rgb == trRgb);
        CHECK(f[hal::step(8)].mode == LampMode::On);
        CHECK(f[hal::step(8)].rgb == lampcolour::white);
        CHECK(f[hal::step(3)].mode == LampMode::Off);
        CHECK(f[hal::step(9)].mode == LampMode::Off);
    }
}

TEST_CASE("StepKeys Off mode dims out-of-loop steps and computes per-track playhead from heardPpq - origin",
          "[b6b][surface]")
{
    Rig r;
    REQUIRE(r.perf.setPatternLength(0, 0, 32));
    REQUIRE(r.perf.setTrackLoop(0, 0, 0, 4, 6)); // own grid: steps [4..9]
    // Out-of-loop triggers (2, 10, 18), in-loop triggers (4, 6), and out-of-loop lock-only step (1)
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 2, true));
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 4, true));
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 6, true));
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 10, true));
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 18, true));
    {
        edit::StepAt at{base::SceneIndex{0}, base::PatternIndex{0}, base::TrackIndex{0}, 1};
        edit::SetStepLock::Lock lk{};
        lk.value = 0.4;
        REQUIRE(r.bus.execute(std::make_unique<edit::SetStepLock>(at, model::LockSlot::Volume, lk)));
    }
    const std::uint32_t trRgb = ledColour(r.perf.track(0, 0).colour);

    // Stopped: no white playhead, out-of-loop non-empty lamps dimmed to Faint, empty stay Off
    LampFrame fStopped{};
    r.router.steps().lamps(fStopped, 0, 0.0, false, false, -1, 0.0, 0.0);
    CHECK(fStopped[hal::step(1)].mode == LampMode::Off);
    CHECK(fStopped[hal::step(2)].mode == LampMode::Faint); // out-of-loop lock-only
    CHECK(fStopped[hal::step(3)].mode == LampMode::Faint); // out-of-loop trig
    CHECK(fStopped[hal::step(5)].mode == LampMode::On);    // in-loop trig step 4
    CHECK(fStopped[hal::step(5)].rgb == trRgb);
    CHECK(fStopped[hal::step(7)].mode == LampMode::On);     // in-loop trig step 6
    CHECK(fStopped[hal::step(11)].mode == LampMode::Faint); // out-of-loop trig step 10
    CHECK(fStopped[hal::step(12)].mode == LampMode::Off);

    // Playing: playhead driven by heardPpq - focusedTrackOriginPpq (wraps every 6 * 0.25 = 1.5 PPQ)
    LampFrame f0{};
    r.router.steps().lamps(f0, 0, 0.0, true, false, -1, 0.5, 0.5); // delta 0.0 -> step 4
    CHECK(f0[hal::step(5)].mode == LampMode::On);
    CHECK(f0[hal::step(5)].rgb == lampcolour::white);
    CHECK(f0[hal::step(3)].mode == LampMode::Faint);

    LampFrame fEnd{};
    r.router.steps().lamps(fEnd, 0, 0.0, true, false, -1, 1.75, 0.5); // delta 1.25 -> step 9
    CHECK(fEnd[hal::step(10)].mode == LampMode::On);
    CHECK(fEnd[hal::step(10)].rgb == lampcolour::white);

    LampFrame fWrap{};
    r.router.steps().lamps(fWrap, 0, 0.0, true, false, -1, 2.0, 0.5); // delta 1.50 -> wraps to step 4
    CHECK(fWrap[hal::step(5)].mode == LampMode::On);
    CHECK(fWrap[hal::step(5)].rgb == lampcolour::white);

    LampFrame fMid{};
    r.router.steps().lamps(fMid, 12, 0.0, true, false, -1, 2.5,
                           2.0); // delta 0.50 -> step 6 (ignores global playStep=12)
    CHECK(fMid[hal::step(7)].mode == LampMode::On);
    CHECK(fMid[hal::step(7)].rgb == lampcolour::white);
    CHECK(fMid[hal::step(13)].mode == LampMode::Off);

    // Different track rate (Div8 = 0.5 PPQ/step): delta 1.0 -> +2 steps -> step 6
    REQUIRE(r.perf.setTrackRate(0, 0, 0, model::TrackRate::Div8));
    LampFrame fRate{};
    r.router.steps().lamps(fRate, 0, 0.0, true, false, -1, 3.0, 2.0);
    CHECK(fRate[hal::step(7)].mode == LampMode::On);
    CHECK(fRate[hal::step(7)].rgb == lampcolour::white);

    // Bar 2: out-of-loop trigger at step 18 is Faint; bar 1 playhead does not light bar 2
    r.shell.showBar(1);
    LampFrame fBar2{};
    r.router.steps().lamps(fBar2, 0, 0.0, true, false, -1, 3.0, 2.0);
    CHECK(fBar2[hal::step(3)].mode == LampMode::Faint); // step 18
    for (int k = 1; k <= 16; ++k)
        if (k != 3)
            CHECK(fBar2[hal::step(k)].mode == LampMode::Off);

    // Default full-pattern grid (isOwn == false) does not dim triggers and follows global playStep
    r.shell.showBar(0);
    REQUIRE(r.perf.setTrackLoop(0, 0, 0, 0, 0));
    REQUIRE(r.perf.setTrackRate(0, 0, 0, model::TrackRate::Div16));
    LampFrame fDefault{};
    r.router.steps().lamps(fDefault, 11, 0.0, true, false, -1, 0.0, 0.0);
    CHECK(fDefault[hal::step(3)].mode == LampMode::On);
    CHECK(fDefault[hal::step(3)].rgb == trRgb);
    CHECK(fDefault[hal::step(12)].mode == LampMode::On);
    CHECK(fDefault[hal::step(12)].rgb == lampcolour::white);
}

TEST_CASE("Multi-step P-Lock hold tracking, atomic MULTI-STEP LOCK undo/redo, and edge cases", "[b6b][surface]")
{
    Rig r;
    r.shell.bus = &r.bus;
    r.shell.steps = &r.router.steps();
    r.shell.focusScene(0);
    r.shell.selectTrack(0);

    // Pre-existing trigger on step 1 (key 2) so releasing without a lockable knob turn would clear it.
    REQUIRE(r.perf.setStepTrigger(0, 0, 0, 1, true));

    // Hold keys 1, 2, 4 -> verify heldMask and heldStep tracking
    r.press(hal::step(1));
    r.now += 20.0;
    r.press(hal::step(2));
    r.now += 20.0;
    r.press(hal::step(4));
    r.now += 20.0;
    CHECK(r.router.steps().heldMask() == ((1u << 0) | (1u << 1) | (1u << 3)));
    CHECK(r.router.steps().heldStep() == 4);

    // Turn lockable encoder 1 while holding 3 steps -> writes 1 atomic "MULTI-STEP LOCK" group
    r.shell.lockable = true;
    r.shell.lockValue = 0.72;
    r.turnKnob(1, 2);
    CHECK(r.shell.multiLockGroups == 1);
    CHECK(r.shell.singleLocks == 0);
    CHECK(r.perf.undoLabel() == "MULTI-STEP LOCK");
    CHECK(r.perf.lockedSteps(0, 0, 0) == ((1ULL << 0) | (1ULL << 1) | (1ULL << 3)));

    // Release key 4 first: heldStep moves to lowest remaining bit (key 1)
    r.release(hal::step(4));
    r.now += 20.0;
    CHECK(r.router.steps().heldMask() == ((1u << 0) | (1u << 1)));
    CHECK(r.router.steps().heldStep() == 1);

    // Release pre-existing trigger key 2: lockedMask_ kept it from toggling off!
    r.release(hal::step(2));
    r.now += 20.0;
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 1);

    r.release(hal::step(1));
    r.now += 20.0;
    CHECK(r.router.steps().heldMask() == 0u);
    CHECK(r.router.steps().heldStep() == 0);

    // 1 single Undo reverts ALL 3 step locks; 1 single Redo reapplies ALL 3 step locks
    REQUIRE(r.perf.undo());
    CHECK(r.perf.lockedSteps(0, 0, 0) == 0ULL);
    REQUIRE(r.perf.redo());
    CHECK(r.perf.lockedSteps(0, 0, 0) == ((1ULL << 0) | (1ULL << 1) | (1ULL << 3)));

    // 0 steps held: turning knob writes no lock and does not create a multi-lock group
    const int groupsBefore = r.shell.multiLockGroups;
    const int singlesBefore = r.shell.singleLocks;
    r.turnKnob(1, 1);
    CHECK(r.shell.multiLockGroups == groupsBefore);
    CHECK(r.shell.singleLocks == singlesBefore);

    // 1 step held: creates single SetStepLock, NOT a multi-lock group
    r.press(hal::step(7));
    r.now += 20.0;
    r.turnKnob(1, 1);
    r.release(hal::step(7));
    r.now += 20.0;
    CHECK(r.shell.multiLockGroups == groupsBefore);
    CHECK(r.shell.singleLocks == singlesBefore + 1);
    CHECK(r.perf.undoLabel() != "MULTI-STEP LOCK");
    CHECK((r.perf.lockedSteps(0, 0, 0) & (1ULL << 6)) != 0ULL);

    // Non-lockable knob while holding pre-existing trigger on step 1 (key 2) must NOT lock it,
    // so releasing key 2 clears its trigger
    r.shell.lockable = false;
    r.press(hal::step(2));
    r.now += 20.0;
    r.turnKnob(3, 1);
    r.release(hal::step(2));
    r.now += 20.0;
    CHECK(r.perf.stepTrig(0, 0, 0, 1) == 0);
    r.shell.lockable = true;

    // Cross-rack switching while holding steps clears heldMask via StepKeys::sync()
    r.press(hal::step(9));
    r.now += 20.0;
    r.press(hal::step(11));
    r.now += 20.0;
    REQUIRE(r.router.steps().heldMask() == ((1u << 8) | (1u << 10)));
    r.shell.focusScene(3);
    r.turnKnob(1, 1);
    CHECK(r.router.steps().heldMask() == 0u);
    CHECK(r.router.steps().heldStep() == 0);
    CHECK(r.perf.lockedSteps(3, 0, 0) == 0ULL);

    // Bar > 0 multi-step lock writes to absolute steps 17 and 20 without touching bar 0 steps 1 and 4
    REQUIRE(r.perf.setPatternLength(3, 0, 32));
    r.shell.showBar(1);
    r.press(hal::step(2));
    r.now += 20.0;
    r.press(hal::step(5));
    r.now += 20.0;
    r.turnKnob(1, 1);
    r.release(hal::step(5));
    r.now += 20.0;
    r.release(hal::step(2));
    r.now += 20.0;
    CHECK(r.perf.lockedSteps(3, 0, 0) == ((1ULL << 17) | (1ULL << 20)));
    REQUIRE(r.perf.undo());
    CHECK(r.perf.lockedSteps(3, 0, 0) == 0ULL);
    REQUIRE(r.perf.redo());
    CHECK(r.perf.lockedSteps(3, 0, 0) == ((1ULL << 17) | (1ULL << 20)));
}
