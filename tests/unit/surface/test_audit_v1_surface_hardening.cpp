// Wave 2B Audit v1 Regression Suite — Surface Hardening (app::surface — tests_surface):
//   - P0-01: LampRules::apply() emits full logical level 255 for LampMode::On (never double-clamped to
//            kHardwareRgbMax=74) and preserves distinct contrast across On, Dim, Faint, Off, and all four
//            LampBrightness presets (Normal, Dimmed1, Dimmed2, Dimmed3).
//   - P1-17: StepKeys::stepKey() fast (< 10 ms) Release after Press always clears heldMask_ / heldStep() and
//            trackLenAnchor_ (never sticks a step held or a TrackLength range anchor), while fast bounce
//            Press (< 10 ms) remains debounced.
//   - P1-19: PadModes::onModeKey() clears armMuteMode_ when switching to Track, Slice, Scale, or plain Mute,
//            and PadModes::clearArmMuteMode() resets it cleanly.
#include "surface/LampRules.h"
#include "surface/PadModes.h"
#include "surface/ShellPort.h"
#include "surface/StepKeys.h"

#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "hal/Controls.h"
#include "hal/Input.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <map>
#include <utility>

using domain::PadMode;
using hal::Control;
using namespace surface;

namespace
{
struct StubShell final : ShellPort
{
    int selected = 0;
    int bar = 0;
    int focusSceneIdx = 0;

    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return selected; }
    void selectTrack(int track0) override { selected = track0; }
    int shownBar() const override { return bar; }
    void showBar(int bar0) override { bar = bar0; }
    bool showing(Destination) const override { return false; }
    void open(Destination) override {}
    void back() override {}
    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int scene0) override { focusSceneIdx = scene0; }
};

struct RecordingPanel final : hal::Panel
{
    struct Staged
    {
        hal::Rgb rgb{};
        std::uint8_t level = 0;
    };
    std::map<Control, Staged> lamps;
    int commits = 0;

    hal::PanelCaps caps() const noexcept override { return {}; }
    base::Result<void> start(hal::TriggerSink*) override { return {}; }
    void stop() override {}
    bool pop(hal::ControlEvent&) noexcept override { return false; }
    void setLamp(Control c, hal::Rgb rgb, std::uint8_t level) noexcept override { lamps[c] = {rgb, level}; }
    void commitLamps() noexcept override { ++commits; }
};
} // namespace

TEST_CASE("audit-v1 P0-01: LampRules::apply emits logical 255 for On and preserves brightness/state contrast",
          "[surface][audit-v1][p0-01][lamps]")
{
    LampFrame frame;
    frame[Control::Pad1] = {LampMode::On, 0xFF0000, 0.0};
    frame[Control::Pad2] = {LampMode::Dim, 0xFF0000, 0.0};
    frame[Control::Pad3] = {LampMode::Faint, 0xFF0000, 0.0};
    frame[Control::Pad4] = {LampMode::Off, 0xFF0000, 0.0};
    frame[Control::Pad5] = {LampMode::On, 0x2050FF, 0.0};

    RecordingPanel panel;
    apply(frame, 0.0, LampBrightness::Normal, panel);

    REQUIRE(panel.commits == 1);
    REQUIRE(panel.lamps.contains(Control::Pad1));
    REQUIRE(panel.lamps.contains(Control::Pad2));
    REQUIRE(panel.lamps.contains(Control::Pad3));
    REQUIRE(panel.lamps.contains(Control::Pad4));
    REQUIRE(panel.lamps.contains(Control::Pad5));

    // P0-01: Logical level must stay full 255 (never double-clamped to kHardwareRgbMax=74).
    CHECK(panel.lamps[Control::Pad1].level == 255);
    CHECK(panel.lamps[Control::Pad1].level > kHardwareRgbMax);
    CHECK(panel.lamps[Control::Pad1].rgb.r == 0xFF);
    CHECK(panel.lamps[Control::Pad1].rgb.g == 0x00);
    CHECK(panel.lamps[Control::Pad1].rgb.b == 0x00);

    CHECK(panel.lamps[Control::Pad5].level == 255);
    CHECK(panel.lamps[Control::Pad5].rgb.r == 0x20);
    CHECK(panel.lamps[Control::Pad5].rgb.g == 0x50);
    CHECK(panel.lamps[Control::Pad5].rgb.b == 0xFF);

    CHECK(panel.lamps[Control::Pad2].level == kDimLevel);
    CHECK(panel.lamps[Control::Pad3].level == kFaintLevel);
    CHECK(panel.lamps[Control::Pad4].level == 0);

    // Hardware driver scaling helper still scales logical 255 down to 74 once at the hardware boundary.
    CHECK(scaleToHardwareRgb(0xFF, panel.lamps[Control::Pad1].level) == kHardwareRgbMax);

    // Distinct contrast across On > Dim > Faint >= 1 > Off across every brightness preset, and strictly
    // decreasing levels from Normal -> Dimmed1 -> Dimmed2 -> Dimmed3.
    const std::array<LampBrightness, 4> presets{
        LampBrightness::Normal,
        LampBrightness::Dimmed1,
        LampBrightness::Dimmed2,
        LampBrightness::Dimmed3,
    };
    std::array<std::uint8_t, 4> onLevels{};
    std::array<std::uint8_t, 4> dimLevels{};
    std::array<std::uint8_t, 4> faintLevels{};

    for (std::size_t i = 0; i < presets.size(); ++i)
    {
        RecordingPanel p;
        apply(frame, 0.0, presets[i], p);
        REQUIRE(p.commits == 1);
        onLevels[i] = p.lamps[Control::Pad1].level;
        dimLevels[i] = p.lamps[Control::Pad2].level;
        faintLevels[i] = p.lamps[Control::Pad3].level;

        CHECK(onLevels[i] > dimLevels[i]);
        CHECK(dimLevels[i] > faintLevels[i]);
        CHECK(faintLevels[i] >= 1);
        CHECK(p.lamps[Control::Pad4].level == 0);
    }

    CHECK(onLevels[0] == 255);
    CHECK(onLevels[0] > onLevels[1]);
    CHECK(onLevels[1] > onLevels[2]);
    CHECK(onLevels[2] > onLevels[3]);
    CHECK(dimLevels[0] > dimLevels[1]);
    CHECK(dimLevels[1] > dimLevels[2]);
    CHECK(dimLevels[2] > dimLevels[3]);
}

TEST_CASE("audit-v1 P1-17: StepKeys::stepKey fast <10 ms Release clears heldMask and TrackLength anchor",
          "[surface][audit-v1][p1-17][stepkeys]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    StubShell shell;
    StepKeys steps{perf, shell};

    SECTION("KeyMode::Off fast release (< 10 ms) clears heldMask and heldStep while bounce press stays debounced")
    {
        // Press step key 3 at t=100 ms, release only 3 ms later (< kDebounceMs=10 ms).
        CHECK_FALSE(steps.stepKey(3, true, false, -1, 100.0));
        REQUIRE(steps.heldMask() == static_cast<std::uint16_t>(1u << 2));
        REQUIRE(steps.heldStep() == 3);
        CHECK(perf.stepTrig(0, 0, 0, 2) == 1);

        CHECK_FALSE(steps.stepKey(3, false, false, -1, 103.0));
        CHECK(steps.heldMask() == 0);
        CHECK(steps.heldStep() == 0);
        // Trigger added on Press must remain set on release.
        CHECK(perf.stepTrig(0, 0, 0, 2) == 1);

        // A spurious bounce Press 3 ms after Release (t=106 ms, dt=3 ms < 10 ms) is debounced and does not stick.
        CHECK_FALSE(steps.stepKey(3, true, false, -1, 106.0));
        CHECK(steps.heldMask() == 0);
        CHECK(steps.heldStep() == 0);

        // Multi-key fast chord: press keys 1 and 4, release both within 5 ms -> both bits clear cleanly.
        CHECK_FALSE(steps.stepKey(1, true, false, -1, 200.0));
        CHECK_FALSE(steps.stepKey(4, true, false, -1, 202.0));
        REQUIRE(steps.heldMask() == static_cast<std::uint16_t>((1u << 0) | (1u << 3)));

        CHECK_FALSE(steps.stepKey(1, false, false, -1, 203.0));
        CHECK(steps.heldMask() == static_cast<std::uint16_t>(1u << 3));
        CHECK_FALSE(steps.stepKey(4, false, false, -1, 205.0));
        CHECK(steps.heldMask() == 0);
        CHECK(steps.heldStep() == 0);
    }

    SECTION("KeyMode::TrackLength fast release (< 10 ms) clears trackLenAnchor_")
    {
        // SHIFT+PATTERN once -> Length; SHIFT+PATTERN again -> TrackLength.
        steps.patternKey(true, true);
        steps.patternKey(false, true);
        REQUIRE(steps.mode() == KeyMode::Length);
        steps.patternKey(true, true);
        steps.patternKey(false, true);
        REQUIRE(steps.mode() == KeyMode::TrackLength);

        // Tap step key 6 with 3 ms duration (< 10 ms debounce): sets loop [0, 6) and must release anchor.
        CHECK(steps.stepKey(6, true, false, -1, 500.0));
        auto loop1 = perf.trackLoop(0, 0, 0);
        CHECK(loop1.start == 0);
        CHECK(loop1.len == 6);

        CHECK(steps.stepKey(6, false, false, -1, 503.0));
        CHECK(steps.heldMask() == 0);

        // Next tap at step key 10 (after debounce) must start a fresh anchor [0, 10), NOT range [5, 5) from stuck 6.
        CHECK(steps.stepKey(10, true, false, -1, 525.0));
        auto loop2 = perf.trackLoop(0, 0, 0);
        CHECK(loop2.start == 0);
        CHECK(loop2.len == 10);

        CHECK(steps.stepKey(10, false, false, -1, 528.0));
        CHECK(steps.heldMask() == 0);
    }
}

TEST_CASE("audit-v1 P1-19: PadModes::onModeKey clears armMuteMode_ on mode switches and clearArmMuteMode resets it",
          "[surface][audit-v1][p1-19][padmodes]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    StubShell shell;
    PadModes pads{perf, shell};
    double now = 100.0;

    auto enterArmMute = [&]()
    {
        REQUIRE(pads.modeKey(Control::PadModeMute, true, now += 20.0, true));
        REQUIRE(pads.modeKey(Control::PadModeMute, false, now += 20.0, true));
        REQUIRE(pads.armMuteMode());
        REQUIRE(pads.mode() == PadMode::Mute);
    };

    // 1. Switch to TRACK clears armMuteMode_.
    enterArmMute();
    REQUIRE(pads.modeKey(Control::PadModeTrack, true, now += 20.0, false));
    REQUIRE(pads.modeKey(Control::PadModeTrack, false, now += 20.0, false));
    CHECK_FALSE(pads.armMuteMode());
    CHECK(pads.mode() == PadMode::Track);

    // 2. Switch to SLICE clears armMuteMode_.
    enterArmMute();
    REQUIRE(pads.modeKey(Control::PadModeSlice, true, now += 20.0, false));
    REQUIRE(pads.modeKey(Control::PadModeSlice, false, now += 20.0, false));
    CHECK_FALSE(pads.armMuteMode());
    CHECK(pads.mode() == PadMode::Slice);

    // 3. Switch to SCALE clears armMuteMode_.
    enterArmMute();
    REQUIRE(pads.modeKey(Control::PadModeScale, true, now += 20.0, false));
    REQUIRE(pads.modeKey(Control::PadModeScale, false, now += 20.0, false));
    CHECK_FALSE(pads.armMuteMode());
    CHECK(pads.mode() == PadMode::Scale);

    // 4. Plain MUTE press (shift=false) clears armMuteMode_ and toggles Mute off back to Play.
    enterArmMute();
    REQUIRE(pads.modeKey(Control::PadModeMute, true, now += 20.0, false));
    REQUIRE(pads.modeKey(Control::PadModeMute, false, now += 20.0, false));
    CHECK_FALSE(pads.armMuteMode());
    CHECK(pads.mode() == PadMode::Play);

    // 5. clearArmMuteMode() resets armMuteMode_ directly.
    enterArmMute();
    pads.clearArmMuteMode();
    CHECK_FALSE(pads.armMuteMode());

    pads.setArmMuteMode(true);
    CHECK(pads.armMuteMode());
    pads.clearArmMuteMode();
    CHECK_FALSE(pads.armMuteMode());
}
