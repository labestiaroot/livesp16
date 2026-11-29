// surface::LampRules and the lamp model (InputRouter::lamps): the state ladder, flashes, blinks and the brightness
// preference; the pads, mode keys, transport keys and step keys of a lamp frame; staging on a hal::Panel.
// Covers UI-150…159, A p.83 (a muted pad is not lit as audible).
#include "surface/InputRouter.h"
#include "surface/LampRules.h"

#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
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
    bool showing(Destination) const override { return false; }
    void open(Destination) override {}
    void back() override {}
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
    void tap(Control c)
    {
        hal::ControlEvent e;
        e.control = c;
        e.value = 100;
        router.handle(e, 0.0);
        e.kind = hal::ControlEvent::Kind::Release;
        router.handle(e, 0.0);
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

TEST_CASE("the pad ladder: empty off, muted faint, selected on, others dim, soloed breathes, a hit flashes")
{
    PadLamp p;
    p.rgb = 0xFF0000;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Off);
    p.hasContent = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Dim);
    p.selected = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::On);
    p.muted = true;
    CHECK(padLamp(LampPadMode::Mute, p).mode == LampMode::Faint);
    p.muted = false;
    p.anySolo = true;
    CHECK(padLamp(LampPadMode::Play, p).mode == LampMode::Faint);
    p.soloed = true;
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

TEST_CASE("lamp frame: pads by track, mode keys one-hot, REC / PLAY, the step entry bar")
{
    Rig r;
    // Tracks without a sample are empty: give two of them a type that needs none (THRU).
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 1.0));
    r.bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                   base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1}), 1.0));
    r.perf.toggleMute(0, 1);
    auto f = r.frame();
    CHECK(f[Control::Pad1].mode == LampMode::On);    // selected
    CHECK(f[Control::Pad2].mode == LampMode::Faint); // muted (A p.83)
    CHECK(f[Control::Pad3].mode == LampMode::Off);   // empty
    CHECK(f[Control::Pad1].rgb == ledColour(0));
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
    r.perf.toggleStep(0, 0, 0, 2);
    f = r.frame();
    CHECK(f[Control::Step3].mode == LampMode::On);
    CHECK(f[Control::Step4].mode == LampMode::Off);
    CHECK(f[Control::Bar1].mode == LampMode::On); // the shown bar, inside the length
    CHECK(f[Control::Bar2].mode == LampMode::Off);
}

TEST_CASE("lamp frame: PATTERN mode shows the current, pending and recorded patterns")
{
    Rig r;
    r.perf.toggleStep(0, 5, 0, 0);
    r.tap(Control::Pattern);
    r.tap(Control::Step3); // request pattern 3
    auto f = r.frame();
    CHECK(f[Control::Pattern].mode == LampMode::On);
    CHECK(f[Control::Step1].mode == LampMode::On);       // current
    CHECK(f[Control::Step3].mode == LampMode::BlinkSlow); // pending (SCN-022)
    CHECK(f[Control::Step6].mode == LampMode::Dim);       // has triggers
    CHECK(f[Control::Step7].mode == LampMode::Off);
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
    CHECK(panel.lamps[Control::Play].second == 255);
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
