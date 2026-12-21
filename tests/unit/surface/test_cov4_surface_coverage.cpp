// PR-COV-4 Pass 2 QA: surface/ Encoders, KeyChords, LampRules, PadModes, StepKeys, InputRouter & LampModel coverage.
#include "surface/InputRouter.h"
#include "surface/LampRules.h"
#include "surface/ShellPort.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "hal/Input.h"
#include "model/Enums.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using hal::Control;
using namespace surface;

namespace
{
struct Shell final : ShellPort
{
    int selected = 0;
    int bar = 0;
    int focusSceneIdx = 0;
    bool inScene = false;
    bool inTrack = false;
    bool mixer = false;
    bool sceneManagerOpen = false;
    bool setScaleOpen = false;
    bool setSliceOpen = false;
    bool liveSamplingOpen = false;
    std::uint32_t captureMask = kCaptureNone;
    long long knobStepSpan = 0;
    bool knobLockableFlag = true;
    int safeEjectCount = 0;
    int exitBootmenuCount = 0;
    int openSceneViewCount = 0;
    int openMixerCount = 0;
    int openTrackPatternCount = 0;
    int openSequenceForSceneCount = 0;
    int openPatternEditorForTrackCount = 0;
    int toggleContextualCount = 0;
    int lastOpenPatternScene = -1;
    int lastOpenPatternTrack = -1;
    int lastOpenPatternPattern = -1;
    int scopeMode = 0;
    std::vector<hal::ControlEvent> forwarded;

    void forward(const hal::ControlEvent& e, double) override { forwarded.push_back(e); }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    bool showing(Destination d) const override
    {
        switch (d)
        {
        case Destination::SceneManager:
            return sceneManagerOpen;
        case Destination::SetScale:
            return setScaleOpen;
        case Destination::SetSlice:
            return setSliceOpen;
        case Destination::LiveSampling:
            return liveSamplingOpen;
        }
        return false;
    }
    void open(Destination d) override
    {
        if (d == Destination::SceneManager)
            sceneManagerOpen = true;
        if (d == Destination::SetScale)
            setScaleOpen = true;
        if (d == Destination::SetSlice)
            setSliceOpen = true;
        if (d == Destination::LiveSampling)
            liveSamplingOpen = true;
    }
    void back() override { sceneManagerOpen = setScaleOpen = setSliceOpen = liveSamplingOpen = false; }
    std::uint32_t captures() const override { return captureMask; }
    long long knobSteps(int) const override { return knobStepSpan; }
    bool knobLockable(int) const override { return knobLockableFlag; }
    void safeEject() override { ++safeEjectCount; }
    void exitToBootmenu() override { ++exitBootmenuCount; }

    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    bool inMixer() const override { return mixer; }
    void openSceneView() override
    {
        ++openSceneViewCount;
        inScene = true;
    }
    void openSceneInMixerOrSceneView(int s) override
    {
        focusSceneIdx = s;
        mixer = true;
    }
    void openTrackView(int s, int t) override
    {
        focusSceneIdx = s;
        selected = t;
        inTrack = true;
    }
    void openSequenceForScene(int s) override
    {
        ++openSequenceForSceneCount;
        focusSceneIdx = s;
    }
    void openPatternEditorForTrack(int s, int t) override
    {
        ++openPatternEditorForTrackCount;
        focusSceneIdx = s;
        selected = t;
    }
    void openTrackPattern(int s, int t, int p) override
    {
        ++openTrackPatternCount;
        lastOpenPatternScene = s;
        lastOpenPatternTrack = t;
        lastOpenPatternPattern = p;
    }
    void toggleContextualPatternEditor() override { ++toggleContextualCount; }
    int patternScope() const override { return scopeMode; }
    void cyclePatternScope() override { scopeMode = (scopeMode + 1) % 3; }
    void openMixerOrToggleLayer() override
    {
        ++openMixerCount;
        mixer = ! mixer;
    }
};

struct Panel final : hal::Panel
{
    std::map<Control, std::pair<hal::Rgb, std::uint8_t>> lamps;
    int commits = 0;
    hal::PanelCaps caps() const noexcept override { return {}; }
    base::Result<void> start(hal::TriggerSink*) override { return {}; }
    void stop() override {}
    bool pop(hal::ControlEvent&) noexcept override { return false; }
    void setLamp(Control c, hal::Rgb rgb, std::uint8_t level) noexcept override { lamps[c] = {rgb, level}; }
    void commitLamps() noexcept override { ++commits; }
};

struct Rig
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    Shell shell;
    InputRouter router{perf, shell};

    hal::ControlEvent ev(Control c, hal::ControlEvent::Kind kind = hal::ControlEvent::Kind::Press, int value = 100,
                         std::uint8_t source = hal::kSourcePanel)
    {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = source;
        return e;
    }

    void press(Control c, double nowMs = 0.0, int value = 100, std::uint8_t source = hal::kSourcePanel)
    {
        router.handle(ev(c, hal::ControlEvent::Kind::Press, value, source), nowMs);
    }
    void release(Control c, double nowMs = 0.0, std::uint8_t source = hal::kSourcePanel)
    {
        router.handle(ev(c, hal::ControlEvent::Kind::Release, 0, source), nowMs);
    }
    void tap(Control c, double nowMs = 0.0, std::uint8_t source = hal::kSourcePanel)
    {
        press(c, nowMs, 100, source);
        release(c, nowMs, source);
    }
    void turn(Control c, int detents, double nowMs = 0.0, std::uint8_t source = hal::kSourcePanel)
    {
        router.handle(ev(c, hal::ControlEvent::Kind::Turn, detents, source), nowMs);
    }
};
} // namespace

TEST_CASE("cov4 surface: LampRules apply clamps level and skips LampKind::None", "[cov4][surface][lamps]")
{
    Panel panel;
    LampFrame frame;
    frame[Control::Pad1] = LampState{LampMode::On, 0xFFFFFF, 0.0, 255, LampMode::On};
    frame[Control::Knob1] = LampState{LampMode::On, 0xFFFFFF, 0.0, 255, LampMode::On};

    apply(frame, 0.0, LampBrightness::Normal, panel);
    CHECK(panel.commits == 1);
    REQUIRE(panel.lamps.count(Control::Pad1) == 1);
    const auto pad = panel.lamps[Control::Pad1];
    CHECK(pad.first == hal::Rgb{255, 255, 255});
    CHECK(pad.second == kHardwareRgbMax);
    CHECK(panel.lamps.count(Control::Knob1) == 0);

    CHECK(scaleToHardwareRgb(0, 0) == 0);
    CHECK(scaleToHardwareRgb(255, 0) == 0);
    CHECK(scaleToHardwareRgb(0, 255) == 0);
    CHECK(scaleToHardwareRgb(1, 1) == 1);
    CHECK(scaleToHardwareRgb(255, 255) == kHardwareRgbMax);

    // Additional LampRules modes: Flash settling, BlinkFast, Pulse, sequenceStepLamps, slotStepLamps, lengthModeLamps,
    // barLamps, modeLamps Scratch, stripLamps.
    CHECK(resolve({LampMode::BlinkFast, 0xFFFFFF, 0.0}, 10.0).level == 255);
    CHECK(resolve({LampMode::BlinkFast, 0xFFFFFF, 0.0}, 120.0).level == 0);
    CHECK(resolve({LampMode::Flash, 0xFF0000, 0.0, 255, LampMode::Flash}, 1500.0).level == 255);
    CHECK(resolve({LampMode::Pulse, 0x00FF00, 0.0, 80}, 750.0).level == 255);
    CHECK(resolve({LampMode::Level, 0x0000FF, 0.0, 42}, 0.0).level == 42);

    ModeLamps ml{};
    ml.muteHeldSinceMs = 10.0;
    ml.recWaiting = true;
    ml.paused = true;
    ml.stripMode = StripMode::Scratch;
    modeLamps(ml, frame);
    CHECK(frame[Control::PadModeMute].mode == LampMode::BlinkFast);
    CHECK(frame[Control::Rec].mode == LampMode::BlinkSlow);
    CHECK(frame[Control::Play].mode == LampMode::BlinkSlow);
    CHECK(frame[Control::StripModePitch].mode == LampMode::BlinkFast);
    stripLamps(0xA5, frame);
    CHECK(frame[Control::StripLed1].mode == LampMode::On);
    CHECK(frame[Control::StripLed2].mode == LampMode::Off);
    CHECK(frame[Control::StripLed8].mode == LampMode::On);

    std::array<std::uint8_t, 16> trig{};
    trig[0] = 1;
    trig[1] = 2;
    trig[2] = 3;
    sequenceStepLamps(trig, 0b1011u, 0xFF0000, 4, frame);
    CHECK(frame[Control::Step1].mode == LampMode::Pulse);
    CHECK(frame[Control::Step2].mode == LampMode::Pulse);
    CHECK(frame[Control::Step3].mode == LampMode::Dim);
    CHECK(frame[Control::Step4].mode == LampMode::On);
    std::array<std::uint32_t, 16> rgb{};
    rgb.fill(0x00FF00);
    sequenceStepLamps(trig, 0u, rgb, 0b1u, 0, frame);
    CHECK(frame[Control::Step1].mode == LampMode::BlinkSlow);

    std::array<SlotState, 16> slots{};
    slots[0] = SlotState::Empty;
    slots[1] = SlotState::Recorded;
    slots[2] = SlotState::Current;
    slots[3] = SlotState::Pending;
    slotStepLamps(slots, rgb, frame);
    CHECK(frame[Control::Step1].mode == LampMode::Off);
    CHECK(frame[Control::Step2].mode == LampMode::Dim);
    CHECK(frame[Control::Step3].mode == LampMode::On);
    CHECK(frame[Control::Step4].mode == LampMode::BlinkSlow);

    lengthModeLamps(3, frame);
    CHECK(frame[Control::Bar3].mode == LampMode::On);
    CHECK(frame[Control::Bar4].mode == LampMode::Off);
    barLamps(2, 1, 2, true, 0.25, frame);
    CHECK(frame[Control::Bar1].mode == LampMode::On);
    CHECK(frame[Control::Bar2].mode == LampMode::Dim);
    CHECK(frame[Control::Bar3].mode == LampMode::Off);
    CHECK(frame[Control::BarPosition2].mode == LampMode::On);
}

TEST_CASE("cov4 surface: KeyChords and Encoders", "[cov4][surface][chords][encoders]")
{
    ChordContext ctx;
    ctx.held = kHeldShift;
    ctx.mode = domain::PadMode::Play;
    const auto* shiftPad = findChord(Control::Pad1, ctx);
    REQUIRE(shiftPad != nullptr);
    CHECK(shiftPad->action == ChordAction::PauseTrack);

    ctx.mode = domain::PadMode::Mute;
    const auto* muteOthers = findChord(Control::Pad1, ctx);
    REQUIRE(muteOthers != nullptr);
    CHECK(muteOthers->action == ChordAction::MuteOthers);

    ctx.held = kHeldMute | kHeldShift;
    const auto* muteShiftPad = findChord(Control::Pad2, ctx);
    REQUIRE(muteShiftPad != nullptr);
    CHECK(muteShiftPad->action == ChordAction::MuteOthers);

    ctx.held = kHeldPattern | kHeldShift;
    const auto* clear = findChord(Control::Pad3, ctx);
    REQUIRE(clear != nullptr);
    CHECK(clear->action == ChordAction::ClearTriggers);

    ctx.held = kHeldShift;
    ctx.mode = domain::PadMode::Scale;
    const auto* scale = findChord(Control::PadModeScale, ctx);
    REQUIRE(scale != nullptr);
    CHECK(scale->action == ChordAction::SetScale);

    ctx.mode = domain::PadMode::Slice;
    const auto* slice = findChord(Control::PadModeSlice, ctx);
    REQUIRE(slice != nullptr);
    CHECK(slice->action == ChordAction::SetSlice);

    ctx.captures = kCaptureRec;
    CHECK(findChord(Control::Rec, ctx) == nullptr);
    ctx.captures = kCaptureNone;
    const auto* undoRec = findChord(Control::Rec, ctx);
    REQUIRE(undoRec != nullptr);
    CHECK(undoRec->action == ChordAction::UndoRecordingPass);

    // EncoderAccel ramp, hysteresis, boost, slowdown, reversal, reset, and invalid inputs.
    EncoderAccel accel;
    const auto bad = accel.turn(-1, 1, 0.0);
    CHECK(bad.detents == 1);
    CHECK(bad.scaled(16) == 1);
    const auto zero = accel.turn(0, 0, 0.0);
    CHECK(zero.detents == 0);
    CHECK(accel.turn(6, 2, 0.0).scaled(16) == 2);

    EncoderTurn last{};
    double tMs = 0.0;
    for (int i = 0; i < 40; ++i)
    {
        last = accel.turn(0, 1, tMs);
        tMs += 5.0; // 5 ms per detent -> hits speed level 3 and boost
    }
    CHECK(last.level > EncoderAccel::kSpeedLevels);
    CHECK(last.scaled(64) > 8);

    // Slow detent (> 2x threshold) drops level straight back down.
    const auto slowed = accel.turn(0, 1, tMs + 100.0);
    CHECK(slowed.level < last.level);

    // Reversal starts a fresh run at warm-up x1.
    const auto reversed = accel.turn(0, -1, tMs + 105.0);
    CHECK(reversed.level == 0);
    CHECK(reversed.scaled(64) == -1);

    // Idle timeout resets run.
    const auto afterIdle = accel.turn(0, -1, tMs + 500.0);
    CHECK(afterIdle.level == 0);

    CHECK(EncoderAccel::maxMultiplier(0) == 1);
    CHECK(EncoderAccel::maxMultiplier(10) == 1);
    CHECK(EncoderAccel::maxMultiplier(1000) >= 8);
    CHECK(EncoderAccel::maxMultiplier(1'000'000) == (1 << EncoderAccel::kMaxLevel));
    accel.reset(0);
    accel.reset(-1);
    accel.reset(99);
    accel.reset();
}

TEST_CASE("cov4 surface: InputRouter, PadModes, StepKeys and LampModel coverage", "[cov4][surface][router]")
{
    Rig rig;
    std::vector<std::string> traces;
    rig.router.log = [&](const std::string& s) { traces.push_back(s); };

    // Chord emits trace (Play does not call trace).
    rig.press(Control::Shift, 0.0);
    rig.tap(Control::Scene, 1.0);
    CHECK(rig.shell.sceneManagerOpen);
    CHECK_FALSE(traces.empty());
    rig.tap(Control::Scene, 2.0); // toggle close
    CHECK_FALSE(rig.shell.sceneManagerOpen);
    rig.release(Control::Shift, 3.0);

    // trace without log (no crash)
    rig.router.log = nullptr;
    rig.press(Control::Play, 4.0);
    rig.release(Control::Play, 4.0);
    rig.press(Control::Stop, 5.0);
    rig.release(Control::Stop, 5.0);

    // Knob and selector accel vs shift vs non-panel
    SurfaceOptions opt;
    opt.accelerate = true;
    opt.accelerateSelector = true;
    rig.router.setOptions(opt);
    rig.shell.knobStepSpan = 1000;
    rig.turn(Control::Knob1, 1, 10.0, hal::kSourcePanel);
    rig.press(Control::Shift, 20.0);
    rig.turn(Control::Knob1, 1, 30.0, hal::kSourcePanel);
    rig.release(Control::Shift, 40.0);
    rig.turn(Control::Knob1, 1, 50.0, hal::kSourceKeyboard);

    rig.turn(Control::Selector, 1, 60.0, hal::kSourcePanel);
    rig.press(Control::Shift, 70.0);
    rig.turn(Control::Selector, 1, 80.0, hal::kSourcePanel);
    rig.release(Control::Shift, 90.0);
    rig.turn(Control::Selector, 1, 100.0, hal::kSourceKeyboard);

    // Captures: screen takes pads/steps/bars/rec
    rig.shell.captureMask = kCapturePads | kCaptureSteps | kCaptureBars | kCaptureRec;
    rig.press(Control::Pad1, 110.0);
    rig.release(Control::Pad1, 110.0);
    rig.press(Control::Step1, 120.0);
    rig.release(Control::Step1, 120.0);
    rig.press(Control::Bar1, 130.0);
    rig.release(Control::Bar1, 130.0);
    rig.press(Control::Rec, 140.0);
    rig.release(Control::Rec, 140.0);
    CHECK_FALSE(rig.shell.forwarded.empty());
    rig.shell.captureMask = kCaptureNone;

    // Strip, AFS, MainVolume, Ext keys
    bool analogSeen = false;
    rig.router.analogFilter = [&](const hal::ControlEvent&) { analogSeen = true; };
    rig.press(Control::Strip, 150.0, 64);
    rig.release(Control::Strip, 160.0, 0);
    rig.press(Control::StripMode, 162.0);
    rig.press(Control::Shift, 163.0);
    rig.press(Control::StripMode, 164.0); // scratch mode
    rig.release(Control::Shift, 165.0);
    rig.press(Control::StripHold, 166.0);
    rig.press(Control::AfsActive, 170.0);
    rig.release(Control::AfsActive, 170.0);
    rig.router.handle(rig.ev(Control::AfsDrive, hal::ControlEvent::Kind::Value, 512), 180.0);
    rig.router.handle(rig.ev(Control::MainVolume, hal::ControlEvent::Kind::Value, 600), 190.0);
    rig.press(Control::ExtUndo, 191.0);
    rig.press(Control::ExtRedo, 192.0);
    rig.press(Control::ExtTap, 193.0);
    rig.press(Control::ExtNudgeUp, 194.0);
    rig.release(Control::ExtNudgeUp, 195.0);
    rig.press(Control::ExtNudgeDown, 196.0);
    rig.release(Control::ExtNudgeDown, 197.0);
    rig.press(Control::ExtErase, 198.0);
    rig.release(Control::ExtErase, 199.0);
    CHECK(analogSeen);

    // USB STOP hold (safe eject) + reset
    rig.shell.safeEjectCount = 0;
    rig.press(Control::UsbStop, 0.0);
    rig.router.frame(1000.0);
    CHECK(rig.shell.safeEjectCount == 0);
    rig.router.frame(2100.0);
    CHECK(rig.shell.safeEjectCount == 1);
    rig.router.frame(2200.0);
    CHECK(rig.shell.safeEjectCount == 1);
    rig.release(Control::UsbStop, 2300.0);
    rig.press(Control::UsbStop, 3000.0);
    rig.release(Control::UsbStop, 3100.0);
    rig.router.frame(6000.0);
    CHECK(rig.shell.safeEjectCount == 1);

    // SHIFT + USB STOP hold (exit to bootmenu) + reset
    rig.shell.exitBootmenuCount = 0;
    rig.press(Control::Shift, 4000.0);
    rig.press(Control::UsbStop, 4000.0);
    rig.router.frame(5000.0);
    CHECK(rig.shell.exitBootmenuCount == 0);
    rig.router.frame(5600.0);
    CHECK(rig.shell.exitBootmenuCount == 1);
    rig.router.frame(5700.0);
    CHECK(rig.shell.exitBootmenuCount == 1);
    rig.release(Control::UsbStop, 5800.0);
    rig.release(Control::Shift, 5800.0);

    // sceneHeld jump + lamps + watchdog
    LampFrame frame;
    LampFeed feed;
    feed.playing = true;
    feed.playStep = 0;
    feed.beatPhase = 0.25;
    rig.shell.inScene = true;
    rig.shell.focusSceneIdx = 0;
    rig.press(Control::Scene, 7000.0);
    rig.router.lamps(frame, feed, 7010.0);
    rig.press(Control::Pad1, 7020.0);
    rig.router.lamps(frame, feed, 7030.0);
    rig.press(Control::Step2, 7100.0);
    rig.release(Control::Step2, 7100.0);
    rig.router.frame(7000.0 + InputRouter::kHoldWatchdogMs + 101.0);
    rig.release(Control::Scene, 7000.0 + InputRouter::kHoldWatchdogMs + 102.0);

    // patternHeld 3-stage cascade (stage 1, stage 2, stage 3) + lamps + watchdog
    rig.press(Control::Pattern, 8000.0);
    rig.router.lamps(frame, feed, 8005.0);
    rig.press(Control::Pad1, 8010.0);
    rig.router.lamps(frame, feed, 8015.0);
    rig.release(Control::Pattern, 8020.0);
    CHECK(rig.shell.openSequenceForSceneCount == 1);

    rig.press(Control::Pattern, 8100.0);
    rig.press(Control::Pad1, 8110.0);
    rig.press(Control::Pad2, 8120.0);
    rig.router.lamps(frame, feed, 8125.0);
    rig.release(Control::Pattern, 8130.0);
    CHECK(rig.shell.openPatternEditorForTrackCount == 1);

    rig.press(Control::Pattern, 8200.0);
    rig.press(Control::Pad1, 8210.0);
    rig.press(Control::Pad2, 8220.0);
    rig.press(Control::Pad3, 8230.0);
    CHECK(rig.shell.openTrackPatternCount == 1);
    CHECK(rig.shell.lastOpenPatternScene == 0);
    CHECK(rig.shell.lastOpenPatternTrack == 1);
    CHECK(rig.shell.lastOpenPatternPattern == 2);
    rig.router.frame(8230.0 + InputRouter::kHoldWatchdogMs + 1.0);
    rig.release(Control::Pattern, 8230.0 + InputRouter::kHoldWatchdogMs + 2.0);

    // PadModes holdMs, muteDown/trackDown edges, noteTrack exiting Slice
    rig.router.setOptions(SurfaceOptions{});
    rig.tap(Control::PadModeTrack, 10000.0);
    rig.tap(Control::PadModeMute, 10100.0);
    rig.tap(Control::PadModeSlice, 10200.0);
    rig.tap(Control::PadModeScale, 10300.0);

    SurfaceOptions holdOpt;
    holdOpt.modeHoldMs = 1000.0;
    rig.router.setOptions(holdOpt);
    rig.press(Control::PadModeTrack, 11000.0);
    rig.router.frame(11010.0);
    rig.release(Control::PadModeTrack, 11020.0);
    rig.press(Control::PadModeSlice, 11100.0);
    rig.router.frame(12200.0); // hold expires -> enters Slice
    rig.release(Control::PadModeSlice, 12210.0);

    rig.router.setOptions({});
    rig.press(Control::PadModeMute, 12300.0);
    rig.press(Control::Pad1, 12310.0);
    rig.release(Control::Pad1, 12320.0);
    rig.release(Control::PadModeMute, 12330.0);

    // Switch track 0 to MIDI via CommandBus (Performer has no .project() accessor).
    rig.shell.selected = 0;
    rig.shell.focusSceneIdx = 0;
    rig.shell.inScene = false;
    rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                     base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}),
                                                     static_cast<double>(model::TrackType::Midi)));
    rig.tap(Control::PadModeSlice, 12400.0);
    rig.router.frame(12410.0);
    CHECK(rig.router.pads().mode() != domain::PadMode::Slice);

    // Restore Sample type and exercise multi-pad Slice hold release order.
    rig.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                     base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}),
                                                     static_cast<double>(model::TrackType::Sample)));
    rig.tap(Control::PadModeSlice, 12500.0);
    rig.press(Control::Pad1, 12510.0);
    rig.press(Control::Pad2, 12520.0);
    rig.release(Control::Pad1, 12530.0);
    rig.release(Control::Pad2, 12540.0);

    // GlobalRackView paths and lamps (including trackHeld and muteHeld).
    rig.shell.focusSceneIdx = -1;
    rig.shell.inScene = true;
    rig.shell.mixer = true;
    rig.press(Control::Pad1, 12600.0);
    rig.release(Control::Pad1, 12610.0);
    rig.press(Control::PadModeTrack, 12620.0);
    rig.router.lamps(frame, feed, 12625.0);
    rig.press(Control::Pad2, 12630.0);
    rig.release(Control::PadModeTrack, 12640.0);
    rig.press(Control::PadModeMute, 12650.0);
    rig.router.lamps(frame, feed, 12655.0);
    rig.release(Control::PadModeMute, 12660.0);

    // StepKeys: frozen clock, debounce, lock prevents release toggle, barKey, Pattern/Length
    rig.shell.captureMask = kCaptureNone;
    rig.shell.inScene = false;
    rig.shell.focusSceneIdx = 0;
    rig.router.handle(rig.ev(Control::Step1, hal::ControlEvent::Kind::Press, 100), -1.0);
    rig.router.handle(rig.ev(Control::Step1, hal::ControlEvent::Kind::Release, 0), -1.0);

    rig.press(Control::Step2, 13000.0);
    rig.press(Control::Step2, 13005.0); // within 10 ms debounce window
    rig.turn(Control::Knob1, 1, 13010.0, hal::kSourcePanel);
    rig.release(Control::Step2, 13020.0);

    rig.router.handle(rig.ev(Control::Bar2, hal::ControlEvent::Kind::Press, 100), 13100.0);
    rig.router.handle(rig.ev(Control::Bar2, hal::ControlEvent::Kind::Release, 0), 13110.0);

    rig.press(Control::Shift, 13200.0);
    rig.tap(Control::Pattern, 13210.0);
    rig.release(Control::Shift, 13220.0);
    rig.router.lamps(frame, feed, 13225.0); // Length mode lamps
    rig.router.handle(rig.ev(Control::Bar1, hal::ControlEvent::Kind::Press, 100), 13230.0);
    rig.router.handle(rig.ev(Control::Step3, hal::ControlEvent::Kind::Press, 100), 13250.0);
    rig.router.handle(rig.ev(Control::Step3, hal::ControlEvent::Kind::Release, 0), 13260.0);
    rig.tap(Control::Pattern, 13270.0);

    rig.router.lamps(frame, feed, 14000.0);
}
