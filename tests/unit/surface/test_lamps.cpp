// surface::LampRules and the lamp model (InputRouter::lamps): the state ladder, flashes, blinks and the brightness
// preference; the pads, mode keys, transport keys and step keys of a lamp frame; staging on a hal::Panel.
// Covers UI-150…159, A p.83 (a muted pad is not lit as audible: off, or at MUTE LED BRIGHTNESS).
#include "surface/InputRouter.h"
#include "surface/LampRules.h"

#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "params/Params.h"
#include "hal/Input.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

#include <map>

using hal::Control;
using namespace surface;

namespace
{
struct Shell final : ShellPort
{
    int selected = 0;
    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int bar = 0;
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    bool showing(Destination) const override { return false; }
    void open(Destination) override {}
    void back() override {}
    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    bool inMixer() const override { return mixer; }
    int focusSceneIdx = -1;
    bool inScene = false, inTrack = false, mixer = false;
};

struct Panel final : hal::Panel
{
    std::map<Control, std::pair<hal::Rgb, int>> lamps;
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
    domain::Performer perf {bus, nullptr};
    Shell shell;
    InputRouter router {perf, shell};
    LampFrame frame() const
    {
        LampFrame f;
        router.lamps(f, LampFeed {}, 0.0);
        return f;
    }
    void press(Control c)
    {
        hal::ControlEvent e;
        e.control = c;
        e.value = 100;
        router.handle(e, 0.0);
    }
    void release(Control c)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Release;
        e.control = c;
        e.value = 0;
        router.handle(e, 0.0);
    }
    void tap(Control c)
    {
        press(c);
        release(c);
    }
};
} // namespace

TEST_CASE("resolve: steady levels, blinks, a flash easing back, the brightness preference")
{
    CHECK(resolve({LampMode::Off, 0xFF0000}, 0).level == 0);
    CHECK(resolve({LampMode::On, 0xFF0000}, 0).level == 255);
    CHECK(resolve({LampMode::Dim, 0xFF0000}, 0).level == kDimLevel);
    CHECK(resolve({LampMode::On, 0}, 0).level == 0); // no colour: dark
    const LampState blink {LampMode::BlinkSlow, 0xFFFFFF, 0};
    CHECK(resolve(blink, 100).level == 255);
    CHECK(resolve(blink, 300).level == 0);
    LampState flash {LampMode::Flash, 0x0000FF, 1000, 255, LampMode::Dim};
    const auto at = resolve(flash, 1000);
    CHECK(at.level == 255);
    CHECK(at.rgb == lampcolour::white);
    const auto later = resolve(flash, 1000 + kFlashMs);
    CHECK(later.level == kDimLevel);
    CHECK(later.rgb == 0x0000FF);
    CHECK(resolve({LampMode::On, 0xFF0000}, 0, LampBrightness::Dimmed1).level == 128);
    CHECK(resolve({LampMode::Faint, 0xFF0000}, 0, LampBrightness::Dimmed3).level >= 1); // faint never goes dark
}

TEST_CASE("the pad ladder: muted off, solo-silenced faint, selected on, others dim, soloed breathes, a hit flashes")
{
    PadLamp p;
    p.rgb = 0xFF0000;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Dim); // an empty track lights like the others
    p.hasContent = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Dim);
    p.selected = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::On);
    p.muted = true;
    CHECK(padLamp(LampPadMode::Mute, p).mode == LampMode::Off); // a muted pad is off, not faint (A p.83)
    CHECK(resolve(padLamp(LampPadMode::Mute, p), 0).level == 0);
    p.muted = false;
    p.anySolo = true;
    p.effectiveMuted = true; // silenced by another track's solo
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Faint);
    p.soloed = true;
    p.effectiveMuted = false; // this pad is the soloed one
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Pulse);
    p.lastHitMs = 5;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Flash);
    PadLamp slice;
    slice.rgb = 0xFF0000;
    slice.inSlices = false;
    CHECK(padLamp(LampPadMode::Slice, slice).mode == LampMode::Off);
    PadLamp scale;
    scale.rgb = 0xFF0000;
    scale.root = false;
    CHECK(padLamp(LampPadMode::Scale, scale).mode == LampMode::Dim); // SCALE shows the layout even when empty
}

// The same ladder in every mode that shows the tracks (PLAY, TRACK, MUTE, MUTE held): an empty track lit without the
// hit flash, a muted pad off (soloed, selected or hit alike), a pad silenced by another track's solo faint.
TEST_CASE("the pad ladder: an empty track lights without flashing; a muted pad is off in every track mode")
{
    for (const auto mode : {LampPadMode::Play, LampPadMode::Track, LampPadMode::Mute, LampPadMode::Solo})
    {
        CAPTURE(static_cast<int>(mode));
        PadLamp e {false, 0x30A0FF}; // an empty track
        CHECK(padLamp(mode, e).mode == LampMode::Dim);
        e.lastHitMs = 1000; // pressed: nothing plays, no flash
        CHECK(padLamp(mode, e).mode == LampMode::Dim);
        e.selected = true;
        CHECK(padLamp(mode, e).mode == LampMode::On);
        e.muted = true; // a muted empty track: off, so the mute shows
        CHECK(padLamp(mode, e).mode == LampMode::Off);

        PadLamp p {true, 0x30A0FF};
        p.lastHitMs = 1000;
        CHECK(padLamp(mode, p).mode == LampMode::Flash);
        p.muted = true; // a hit never lights a muted pad
        CHECK(padLamp(mode, p).mode == LampMode::Off);
        CHECK(resolve(padLamp(mode, p), 1000).level == 0);
        p.soloed = p.anySolo = true; // muted wins over soloed: off, no breath
        CHECK(padLamp(mode, p).mode == LampMode::Off);
        p.muted = p.soloed = false; // silenced by a solo elsewhere: the smallest light, at every brightness
        p.effectiveMuted = true;
        CHECK(padLamp(mode, p).mode == LampMode::Faint);
        CHECK(resolve(padLamp(mode, p), 1000).level == kFaintLevel);
        CHECK(resolve(padLamp(mode, p), 1000, LampBrightness::Dimmed3).level >= 1);
    }
    PadLamp n {true, 0x30A0FF}; // SCALE: the selected track muted, every note off
    n.muted = true;
    CHECK(padLamp(LampPadMode::Scale, n).mode == LampMode::Off);
    PadLamp s {false, 0x30A0FF}; // SLICE: a pad without a slice stays dark; a slice lights and flashes, empty or not
    s.inSlices = false;
    CHECK(padLamp(LampPadMode::Slice, s).mode == LampMode::Off);
    s.inSlices = true;
    s.lastHitMs = 0;
    CHECK(padLamp(LampPadMode::Slice, s).mode == LampMode::Flash);
}

// MUTE LED BRIGHTNESS (lamps.mutedBrightness): OFF keeps a muted pad dark; the other settings light it steadily in its
// track colour at one level, in every mode that shows the track, selected, hit or empty; under a solo it is dark, so a
// mute toggle there always changes the light; PAD/BUTTON BRIGHTNESS scales it like any lamp and never puts it out.
TEST_CASE("the pad ladder: MUTE LED BRIGHTNESS lights a muted pad at its own level")
{
    REQUIRE(kMutedPadLevels.size() == 5); // OFF, FAINT, LOW, MEDIUM, HIGH
    CHECK(mutedPadLevel(0) == 0);
    CHECK(mutedPadLevel(1) == kFaintLevel); // FAINT: the light a solo elsewhere leaves
    CHECK(mutedPadLevel(-1) == 0);          // out of range: OFF
    CHECK(mutedPadLevel(5) == 0);
    for (std::size_t i = 1; i < kMutedPadLevels.size(); ++i)
        CHECK(kMutedPadLevels[i] > kMutedPadLevels[i - 1]); // each step brighter
    CHECK(kMutedPadLevels.back() < kDimLevel);              // HIGH: still dimmer than an audible pad
    for (const auto mode : {LampPadMode::Play, LampPadMode::Track, LampPadMode::Mute, LampPadMode::Solo,
                            LampPadMode::Slice, LampPadMode::Scale})
        for (int setting = 1; setting <= 4; ++setting)
        {
            CAPTURE(static_cast<int>(mode), setting);
            const auto level = mutedPadLevel(setting);
            PadLamp p {true, 0x30A0FF};
            p.muted = true;
            p.mutedLevel = level;
            const auto lamp = padLamp(mode, p);
            CHECK(lamp.mode == (setting == 1 ? LampMode::Faint : LampMode::Level));
            CHECK(lamp.rgb == 0x30A0FF); // the track colour
            CHECK(resolve(lamp, 0).level == level);
            p.selected = true; // selected, hit, empty: the same steady light (no full or flash)
            p.lastHitMs = 0;
            CHECK(padLamp(mode, p).mode == lamp.mode);
            CHECK(resolve(padLamp(mode, p), 0).level == level);
            CHECK(resolve(padLamp(mode, p), 0.5 * kPulseMs).level == level);
            p.hasContent = false;
            CHECK(resolve(padLamp(mode, p), 0).level == level);
            const auto dimmest = resolve(lamp, 0, LampBrightness::Dimmed3).level; // PAD/BUTTON BRIGHTNESS
            CHECK(dimmest > 0);
            CHECK(dimmest <= level);
            p.anySolo = true; // a solo (elsewhere or its own): dark, unlike the faint pad the solo silences
            CHECK(padLamp(mode, p).mode == LampMode::Off);
            p.anySolo = false;
            p.mutedLevel = 0; // OFF: dark again
            CHECK(padLamp(mode, p).mode == LampMode::Off);
        }
    PadLamp s {true, 0x30A0FF}; // SLICE: a pad without a slice stays dark whatever the setting
    s.muted = true;
    s.mutedLevel = mutedPadLevel(4);
    s.inSlices = false;
    CHECK(padLamp(LampPadMode::Slice, s).mode == LampMode::Off);
    PadLamp u {true, 0x30A0FF}; // an unmuted pad ignores it
    u.mutedLevel = mutedPadLevel(4);
    CHECK(padLamp(LampPadMode::Track, u).mode == LampMode::Dim);
    u.anySolo = true; // silenced by a solo elsewhere: still faint, not the mute level
    u.effectiveMuted = true;
    CHECK(padLamp(LampPadMode::Track, u).mode == LampMode::Faint);
}

TEST_CASE("lamp frame: pads by track, mode keys one-hot, REC / PLAY, the step entry bar")
{
    Rig r;
    // Tracks without a sample are empty: give two of them a type that needs none (THRU).
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 1.0));
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1}), 1.0));
    r.perf.toggleMute(0, 1);
    r.perf.toggleMute(0, 3); // an empty track muted
    auto f = r.frame();
    CHECK(f[Control::Pad1].mode == LampMode::On);  // selected
    CHECK(f[Control::Pad2].mode == LampMode::Off); // muted (A p.83): off
    CHECK(f[Control::Pad3].mode == LampMode::Dim); // empty: lit like the others
    CHECK(f[Control::Pad4].mode == LampMode::Off); // empty and muted: the mute shows
    CHECK(f[Control::Pad1].rgb == ledColour(0));
    // MUTE LED BRIGHTNESS (SurfaceOptions::mutedPadLevel): the muted pads at its level, the others as before.
    auto o = r.router.options();
    o.mutedPadLevel = mutedPadLevel(3); // MEDIUM
    r.router.setOptions(o);
    f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Level);
    CHECK(f[Control::Pad2].level == mutedPadLevel(3));
    CHECK(f[Control::Pad2].rgb == ledColour(1));
    CHECK(f[Control::Pad4].mode == LampMode::Level);
    CHECK(f[Control::Pad1].mode == LampMode::On);
    CHECK(f[Control::Pad3].mode == LampMode::Dim);
    o.mutedPadLevel = 0;
    r.router.setOptions(o);
    f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Off);
    CHECK(f[Control::PadModeMute].mode == LampMode::Off);
    r.tap(Control::PadModeMute);
    r.tap(Control::Rec);
    r.tap(Control::Play);
    f = r.frame();
    CHECK(f[Control::PadModeMute].mode == LampMode::On);
    CHECK(f[Control::PadModeTrack].mode == LampMode::Off);
    CHECK(f[Control::Rec].mode == LampMode::On);
    CHECK(f[Control::Rec].rgb == lampcolour::red);
    CHECK(f[Control::Play].mode == LampMode::On);
    r.perf.setStepTrigger(0, 0, 0, 2, true);
    f = r.frame();
    CHECK(f[Control::Step3].mode == LampMode::On);
    CHECK(f[Control::Step4].mode == LampMode::Off);
    CHECK(f[Control::Bar1].mode == LampMode::On); // the shown bar, inside the length
    CHECK(f[Control::Bar2].mode == LampMode::Off);
}

TEST_CASE("lamp frame: held PATTERN shows current, pending, recorded patterns and 3-step cascade pad LEDs")
{
    Rig r;
    r.perf.setStepTrigger(0, 5, 0, 0, true);
    r.press(Control::Pattern);
    r.tap(Control::Step3); // with bridge == nullptr (stopped), switches immediately to Pattern 2
    auto f = r.frame();
    CHECK(f[Control::Pattern].mode == LampMode::On);
    CHECK(f[Control::Step3].mode == LampMode::On);       // current (Pattern 2)
    CHECK(f[Control::Step1].mode == LampMode::Off);      // empty Pattern 0
    CHECK(f[Control::Step6].mode == LampMode::Dim);      // Pattern 5 has triggers
    CHECK(f[Control::Step7].mode == LampMode::Off);
    // Stage 0 (0 pads): Scene pads (Scene 0 current -> On).
    CHECK(f[Control::Pad1].mode == LampMode::On);
    // Pending pattern blinks slow on StepKeys and pending Scene pad when queued (e.g. while playing).
    r.perf.requestPattern(0, 3);
    f = r.frame();
    CHECK(f[Control::Step4].mode == LampMode::BlinkSlow);
    CHECK(f[Control::Pad1].mode == LampMode::BlinkSlow);
    // Stage 1 (Pad 1 -> Scene 0's Tracks): selected track 0 -> On, others Dim.
    r.tap(Control::Pad1);
    f = r.frame();
    CHECK(f[Control::Pad1].mode == LampMode::On);
    CHECK(f[Control::Pad2].mode == LampMode::Dim);
    // Stage 2 (Pad 4 -> Track 3's 16 Patterns in Scene 0): activePat 2 -> On, recorded Pat 5 -> Dim, empty Pat 6 -> Off.
    r.tap(Control::Pad4);
    f = r.frame();
    CHECK(f[Control::Pad3].mode == LampMode::On);
    CHECK(f[Control::Pad6].mode == LampMode::Dim);
    CHECK(f[Control::Pad7].mode == LampMode::Off);
    r.release(Control::Pattern);
}

TEST_CASE("lamp frame: locked steps show; the BAR keys keep the length in PATTERN mode")
{
    Rig r;
    r.perf.setPatternLength(0, 0, 32);
    r.perf.setStepTrigger(0, 0, 0, 0, true); // a trigger
    r.perf.setStepTrigger(0, 0, 0, 1, true); // a trigger with a lock
    const auto lock = [&](int step) {
        r.bus.execute(std::make_unique<edit::SetStepLock>(
            edit::StepAt {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, step}, model::LockSlot::Pitch,
            edit::SetStepLock::Lock {100.0}));
    };
    lock(1);
    lock(2); // a lock without a trigger
    auto f = r.frame();
    CHECK(f[Control::Step1].mode == LampMode::On);
    CHECK(f[Control::Step2].mode == LampMode::Pulse);
    CHECK(f[Control::Step3].mode == LampMode::Dim);
    CHECK(f[Control::Step3].rgb == lampcolour::white);
    CHECK(f[Control::Step4].mode == LampMode::Off);
    r.tap(Control::Pattern);
    f = r.frame();
    CHECK(f[Control::Bar1].mode == LampMode::On); // two bars, the first shown
    CHECK(f[Control::Bar2].mode == LampMode::Dim);
    CHECK(f[Control::Bar3].mode == LampMode::Off);
}

TEST_CASE("lamp frame: the sequencer flashes the pad each step sounds on (its track, its SCALE note)")
{
    Rig r;
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {3}), 1.0));
    r.perf.setStepTrigger(0, 0, 3, 2, true);
    LampFeed feed;
    feed.playing = true;
    feed.playStep = 2;
    feed.stepSinceMs = 1000.0;
    LampFrame f;
    r.router.lamps(f, feed, 1000.0);
    CHECK(f[Control::Pad4].mode == LampMode::Flash); // track 4 triggers on step 3
    CHECK(f[Control::Pad4].sinceMs == 1000.0);
    CHECK(f[Control::Pad5].mode != LampMode::Flash);
    // SCALE on the selected track: a step locked 4 semitones up flashes pad 5 (chromatic, AREA 0).
    r.shell.selected = 3;
    r.bus.execute(std::make_unique<edit::SetStepLock>(
        edit::StepAt {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {3}, 2}, model::LockSlot::Pitch,
        edit::SetStepLock::Lock {4.0}));
    r.tap(Control::PadModeScale);
    f = {};
    r.router.lamps(f, feed, 1000.0);
    CHECK(f[Control::Pad5].mode == LampMode::Flash);
    CHECK(f[Control::Pad1].mode != LampMode::Flash);
}

TEST_CASE("apply stages every lamp control on the panel and commits once")
{
    Rig r;
    Panel panel;
    LampFrame f;
    f[Control::Play] = {LampMode::On, lampcolour::green};
    apply(f, 0.0, LampBrightness::Normal, panel);
    CHECK(panel.commits == 1);
    REQUIRE(panel.lamps.count(Control::Play) == 1);
    CHECK(panel.lamps[Control::Play].first == hal::Rgb {0x28, 0xF0, 0x3C});
    // P1-3C (PR-E1E-5): LampRules::apply() defensively clamps RGB levels to kHardwareRgbMax (0x4A) for subucom TX[1..96].
    CHECK(panel.lamps[Control::Play].second == kHardwareRgbMax);
    CHECK(panel.lamps[Control::Play].second == 0x4A);
    CHECK(panel.lamps.count(Control::Knob1) == 0); // no lamp
    CHECK(panel.lamps.count(Control::BarPosition2) == 1);
}

TEST_CASE("lamp frame: SLICE mode pad colours, unused slice pads off, step colours and active slice BlinkSlow")
{
    Rig r;
    REQUIRE(domain::slice::setCount(r.bus, 0, 0, 8)); // pads 1..8 valid, pads 9..16 unused (inSlices == false)
    REQUIRE(domain::slice::setSliceColour(r.bus, 0, 0, 2, 13));
    REQUIRE(domain::slice::setSliceColour(r.bus, 0, 0, 5, 9));

    REQUIRE(r.perf.toggleSliceStep(0, 0, 0, 0, 2));
    REQUIRE(r.perf.toggleSliceStep(0, 0, 0, 1, 5));

    r.tap(Control::PadModeSlice);
    auto f = r.frame();
    CHECK(f[Control::PadModeSlice].mode == LampMode::On);

    // Valid slice pads light in their sliceColour (selected = On, others = Dim); unused slice pads stay Off.
    CHECK(f[Control::Pad1].mode == LampMode::On);
    CHECK(f[Control::Pad1].rgb == ledColour(0));
    CHECK(f[Control::Pad3].mode == LampMode::Dim);
    CHECK(f[Control::Pad3].rgb == ledColour(13));
    CHECK(f[Control::Pad6].mode == LampMode::Dim);
    CHECK(f[Control::Pad6].rgb == ledColour(9));
    for (int p = 9; p <= 16; ++p)
        CHECK(f[hal::pad(p)].mode == LampMode::Off);

    // Active slice is 0: steps 1 and 2 light in their slice colours without blinking.
    CHECK(f[Control::Step1].mode == LampMode::On);
    CHECK(f[Control::Step1].rgb == ledColour(13));
    CHECK(f[Control::Step2].mode == LampMode::On);
    CHECK(f[Control::Step2].rgb == ledColour(9));

    // Selecting slice 2 via Pad3 makes Step1 enter BlinkSlow while Step2 remains steady On.
    r.tap(Control::Pad3);
    f = r.frame();
    CHECK(f[Control::Pad3].mode == LampMode::On);
    CHECK(f[Control::Pad1].mode == LampMode::Dim);
    CHECK(f[Control::Step1].mode == LampMode::BlinkSlow);
    CHECK(f[Control::Step1].rgb == ledColour(13));
    CHECK(f[Control::Step2].mode == LampMode::On);
    CHECK(f[Control::Step2].rgb == ledColour(9));
}

TEST_CASE("lamp frame TWL-03: Hold SCENE flips 16 Scenes -> 16 Tracks; SceneView State 0/1 & Mute override",
          "[surface][lamps][twl03]")
{
    Rig r;
    r.perf.setStepTrigger(2, 0, 0, 0, true); // Scene 2 has content
    r.shell.selected = 4;

    // Hold SCENE (0 pads): Scene pads (Scene 0 current On, Scene 2 populated Dim, Scene 1 empty Faint).
    r.press(Control::Scene);
    auto f = r.frame();
    CHECK(f[Control::Scene].mode == LampMode::On);
    CHECK(f[Control::Pad1].mode == LampMode::On);
    CHECK(f[Control::Pad3].mode == LampMode::Dim);
    CHECK(f[Control::Pad2].mode == LampMode::Faint);

    // Hold SCENE + PAD 3: live flip to Track pads of Scene 2 (selectedTrack 4 On, others Dim).
    r.tap(Control::Pad3);
    f = r.frame();
    CHECK(f[Control::Pad5].mode == LampMode::On);
    CHECK(f[Control::Pad1].mode == LampMode::Dim);
    r.release(Control::Scene);

    // SceneView State 0 (Global, focusSceneIdx == -1) paints 16 Rack/Scene pads; State 1 (>= 0) paints 16 Track pads.
    r.shell.inScene = true;
    r.shell.focusSceneIdx = -1;
    f = r.frame();
    CHECK(f[Control::Scene].mode == LampMode::On);
    CHECK(f[Control::Pad1].mode == LampMode::On);    // current Scene 0 / Rack 1
    CHECK(f[Control::Pad3].mode == LampMode::Dim);   // populated Scene 2 / Rack 3
    CHECK(f[Control::Pad2].mode == LampMode::Faint); // empty Scene 1 / Rack 2
    CHECK(kHardwareRgbMax <= 74);
    CHECK(scaleToHardwareRgb(255, 255) == 74);
    const auto outPad1 = resolve(f[Control::Pad1], 0.0);
    CHECK(scaleToHardwareRgb(static_cast<std::uint8_t>((outPad1.rgb >> 16) & 0xffu), outPad1.level) <= 74);

    // HOLD SCENE on stage 0 still paints Scene pads while in SceneView.
    r.press(Control::Scene);
    f = r.frame();
    CHECK(f[Control::Pad1].mode == LampMode::On);   // current Scene 0
    CHECK(f[Control::Pad3].mode == LampMode::Dim);  // populated Scene 2
    CHECK(f[Control::Pad2].mode == LampMode::Faint); // empty Scene 1
    r.release(Control::Scene);

    // HOLD PATTERN on stage 0 still paints Scene pads while in SceneView.
    r.press(Control::Pattern);
    f = r.frame();
    CHECK(f[Control::Pad1].mode == LampMode::On);
    CHECK(f[Control::Pad3].mode == LampMode::Dim);
    CHECK(f[Control::Pad2].mode == LampMode::Faint);
    r.release(Control::Pattern);

    r.shell.focusSceneIdx = 2;
    f = r.frame();
    CHECK(f[Control::Pad5].mode == LampMode::On);
    CHECK(f[Control::Pad1].mode == LampMode::Dim);

    // SSOT-08 (PR-SSOT-RACK): the MUTE / held-MUTE (SOLO) pad view answers the FOCUSED rack (editScene), never the
    // playing scene (P = 0, F = 2): the pad PadModes::toggleMute / toggleSolo targets is the pad the lamp answers on.
    r.perf.toggleMute(0, 1);        // the playing scene's Track 2 mute: the OLD bug painted this while F != P
    r.press(Control::PadModeMute);  // hold MUTE: the SOLO view
    r.perf.toggleSolo(2, 3);        // the focused rack's Track 4 solo: PadModes::solo's target pulses
    f = r.frame();
    CHECK(f[Control::Pad4].mode == LampMode::Pulse);  // Scene 2's solo: Scene 0's Track 4 would stay Dim
    CHECK(f[Control::Pad2].mode == LampMode::Faint);  // Scene 2's Track 2 under the solo, never Scene 0's Off
    r.release(Control::PadModeMute); // no pad used: the release works as the MUTE mode key press
    f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Faint); // focused Scene 2's Track 2 unmuted: never playing Scene 0's Off
    r.perf.toggleMute(2, 1); // the focused rack's Track 2 mute: PadModes::toggleMute's exact target
    f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Off); // the focused rack's mute answers on the same pad, 1:1
}

TEST_CASE("lamp frame BUG1+A1: StepKeys::lamps reflects focused Scene N triggers and pattern length while Performer plays Scene 0",
          "[surface][lamps][bug1][a1]")
{
    Rig r;
    REQUIRE(r.perf.currentScene() == 0);
    r.perf.setStepTrigger(0, 0, 0, 0, true); // Scene 0 Step1 on
    r.perf.setPatternLength(0, 0, 16);

    r.perf.setStepTrigger(3, 0, 0, 4, true); // Scene 3 Step5 on
    r.perf.setPatternLength(3, 0, 32);

    r.shell.inScene = true;
    r.shell.focusSceneIdx = 3;

    auto f = r.frame();
    CHECK(f[Control::Step1].mode == LampMode::Off); // Scene 0 Step1 does NOT bleed into focused Scene 3
    CHECK(f[Control::Step5].mode == LampMode::On);  // Scene 3 Step5 shows
    CHECK(f[Control::Bar2].mode == LampMode::Dim);  // Scene 3's 2-bar length shows
}

TEST_CASE("PR-B: lamps match pad routing, Global rack pads vs Focused editScene tracks while P != F",
          "[surface][lamps][pr-b]")
{
    Rig r;
    REQUIRE(r.perf.currentScene() == 0); // playing scene 0
    r.perf.setStepTrigger(2, 0, 0, 0, true); // Scene 2 owns content so its Global rack pad lights Dim
    r.perf.toggleMute(3, 1); // mute Track 2 in editScene 3 only; Scene 0 Track 2 stays audible
    REQUIRE(r.perf.track(3, 1).muted);
    REQUIRE_FALSE(r.perf.track(0, 1).muted);
    r.shell.inScene = true;

    // Focused View (F = 3) while playing P = 0: track pads inspect the editScene.
    r.shell.focusSceneIdx = 3;
    auto focused = r.frame();
    CHECK(focused[Control::Pad1].mode == LampMode::On); // selected Track 1 in Scene 3, audible
    CHECK(focused[Control::Pad2].mode == LampMode::Off); // muted Track 2 in Scene 3, never Scene 0
    // Same result while the transport reports playing: editScene still wins over the playing scene.
    LampFeed playing {};
    playing.playing = true;
    playing.playStep = -1;
    LampFrame playingFrame;
    r.router.lamps(playingFrame, playing, 0.0);
    CHECK(playingFrame[Control::Pad2].mode == LampMode::Off);
    CHECK(playingFrame[Control::Pad1].mode == LampMode::On);

    // Global View (F = -1): rack/scene pads, never the editScene track mutes.
    r.shell.focusSceneIdx = -1;
    auto global = r.frame();
    CHECK(global[Control::Scene].mode == LampMode::On);
    CHECK(global[Control::Pad1].mode == LampMode::On); // current Scene 0
    CHECK(global[Control::Pad3].mode == LampMode::Dim); // populated Scene 2
    CHECK(global[Control::Pad2].mode != LampMode::Off); // empty Scene 1 (Faint), not the Track 2 mute
}

// PR-SSOT-RACK (SSOT-08): the ONE Global Rack View predicate — focused < 0 AND an actual Global surface (the Home
// scene grid or the Mixer's Global layer). While it holds, PadModes' MUTE / held-MUTE (SOLO) act on the rackBus(s, s)
// diagonal and LampModel paints the same diagonal, so the pressed pad and its lamp stay 1:1; a bare focused < 0 on a
// non-Global surface (the default shell, a track screen) keeps the 16 pads on the edit scene's track lamps instead.
TEST_CASE("PR-SSOT-RACK SSOT-08: isGlobalRackView keeps PadModes' rack actions and LampModel's rack lamps 1:1",
          "[surface][lamps][ssot08]")
{
    Rig r;
    r.perf.setStepTrigger(2, 0, 0, 0, true); // Rack 3 (scene 2) owns content so its Global pad lights Dim

    // The predicate itself: Global only while focused < 0 AND an actual Global surface holds.
    CHECK_FALSE(isGlobalRackView(r.shell)); // the default shell: focused < 0, no SceneView / Mixer
    r.shell.inTrack = true;
    CHECK_FALSE(isGlobalRackView(r.shell)); // a track screen is never Global
    r.shell.inTrack = false;
    r.shell.inScene = true;
    CHECK(isGlobalRackView(r.shell)); // the Home scene grid
    r.shell.inScene = false;
    r.shell.mixer = true;
    CHECK(isGlobalRackView(r.shell)); // the Mixer's Global layer
    r.shell.focusSceneIdx = 0;
    CHECK_FALSE(isGlobalRackView(r.shell)); // focused >= 0 is the Focused Rack view, never Global
    r.shell.focusSceneIdx = -1;
    r.shell.mixer = false;
    r.shell.inScene = true;

    // Global on the Home grid: MUTE + Pad 2 toggles Rack 2 on the rackBus(1, 1) diagonal and the same pad's lamp
    // answers Off; SOLO (hold MUTE) + Pad 4 toggles Rack 4 on (3, 3) and the same pad breathes.
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    REQUIRE(r.perf.rackBus(1, 1).mute);
    auto f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Off); // the action's diagonal is the lamp's diagonal
    CHECK(f[Control::Pad3].mode == LampMode::Dim); // populated Rack 3: content, not the mute, sets the others
    r.press(Control::PadModeMute); // hold: the SOLO view stays Global
    r.tap(Control::Pad4);
    REQUIRE(r.perf.rackBus(3, 3).solo);
    f = r.frame();
    CHECK(f[Control::Pad4].mode == LampMode::Pulse); // the soloed Rack 4 pulses on its own pad
    CHECK(f[Control::Pad2].mode == LampMode::Off); // a muted rack under a solo stays dark
    r.release(Control::PadModeMute); // a pad was used: the release restores the MUTE mode the press found

    // The Mixer's Global layer is the same Global: the same rack lamps on the same pads.
    r.shell.inScene = false;
    r.shell.mixer = true;
    f = r.frame();
    CHECK(f[Control::Pad2].mode == LampMode::Off);
    CHECK(f[Control::Pad4].mode == LampMode::Pulse);

    // A bare focused < 0 with no Global surface: the pads stay 16 TRACK lamps on the edit scene (the playing
    // scene fallback) — Rack 2's mute and Rack 4's solo never leak onto them.
    r.shell.mixer = false;
    r.perf.toggleMute(0, 5); // the playing scene's Track 6 mute does show
    f = r.frame();
    CHECK(f[Control::Pad6].mode == LampMode::Off); // the TRACK mute lamp on the edit scene
    CHECK(f[Control::Pad2].mode == LampMode::Dim); // Rack 2's mute does not paint here
    CHECK(f[Control::Pad4].mode == LampMode::Dim); // Rack 4's solo does not paint here
    r.shell.inTrack = true; // a track screen with focused < 0: still not Global, still track lamps
    CHECK_FALSE(isGlobalRackView(r.shell));
    f = r.frame();
    CHECK(f[Control::Pad6].mode == LampMode::Off);
    CHECK(f[Control::Pad2].mode == LampMode::Dim);
    CHECK(f[Control::Pad4].mode == LampMode::Dim);
}
