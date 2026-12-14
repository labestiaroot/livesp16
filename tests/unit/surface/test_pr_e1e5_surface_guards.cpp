// PR-E1E-5 surface guards regression (SoD QA pass, tests-only).
// Covers P1-3B (StepKeys 10 ms debounce) and P1-3C (LampRules clamp to 0x4A) against production APIs.
#include "surface/LampRules.h"
#include "surface/StepKeys.h"
#include "surface/ShellPort.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "base/Limits.h"
#include "hal/Controls.h"
#include "hal/Input.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <map>

using hal::Control;

namespace
{
struct FakeShell final : surface::ShellPort
{
    int selected = 0;
    int bar = 0;
    int focusSceneIdx = -1;
    bool inScene = false;
    bool inTrack = false;

    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    bool showing(surface::Destination) const override { return false; }
    void open(surface::Destination) override {}
    void back() override {}
    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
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
} // namespace

TEST_CASE("PR-E1E-5 P1-3B: StepKeys 10 ms debounce drops chatter, accepts >= 10 ms", "[pr-e1e5]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    FakeShell shell;
    surface::StepKeys keys{perf, shell};

    // Off mode: a press sets the held bit. Clear it but keep the 100 ms stamp to test the window.
    (void)keys.stepKey(1, true, false, -1, 100.0);
    REQUIRE(keys.heldMask() != 0);
    keys.clearHeld();
    REQUIRE(keys.heldMask() == 0);

    // 3 ms later: switch chatter, dropped — held stays clear.
    (void)keys.stepKey(1, true, false, -1, 103.0);
    CHECK(keys.heldMask() == 0);

    // 15 ms after the accepted press: accepted — held sets again.
    (void)keys.stepKey(1, true, false, -1, 115.0);
    CHECK(keys.heldMask() != 0);
    keys.clearHeld();

    // Synthetic test clocks (nowMs <= 0) bypass the debounce so zero-delay pairs still toggle in unit tests.
    (void)keys.stepKey(2, true, false, -1, -1e18);
    CHECK(keys.heldMask() != 0);
    keys.clearHeld();
    (void)keys.stepKey(2, true, false, -1, -1e18);
    CHECK(keys.heldMask() != 0);
}

TEST_CASE("PR-E1E-5 P1-3C: LampRules::apply clamps levels above 74 to 0x4A, preserves the rest", "[pr-e1e5]")
{
    CHECK(surface::kHardwareRgbMax == 74);
    CHECK(surface::kHardwareRgbMax == 0x4A);

    Panel panel;
    surface::LampFrame f{};
    f[Control::Play] = {surface::LampMode::On, surface::lampcolour::green}; // resolve -> 255
    f[Control::Stop] = {surface::LampMode::Level, 0xFFFFFF, 0, 50};         // 50 <= 74: preserved
    f[Control::Rec] = {surface::LampMode::Level, 0xFFFFFF, 0, 74};          // edge: preserved
    f[Control::Scene] = {surface::LampMode::Level, 0xFFFFFF, 0, 200};       // > 74: clamped
    f[Control::Pattern] = {surface::LampMode::Off, 0xFFFFFF};               // off stays dark

    surface::apply(f, 0.0, surface::LampBrightness::Normal, panel);
    CHECK(panel.commits == 1);
    REQUIRE(panel.lamps.count(Control::Play) == 1u);
    CHECK(panel.lamps[Control::Play].second == 74);
    CHECK(panel.lamps[Control::Play].second == surface::kHardwareRgbMax);
    REQUIRE(panel.lamps.count(Control::Stop) == 1u);
    CHECK(panel.lamps[Control::Stop].second == 50);
    REQUIRE(panel.lamps.count(Control::Rec) == 1u);
    CHECK(panel.lamps[Control::Rec].second == 74);
    REQUIRE(panel.lamps.count(Control::Scene) == 1u);
    CHECK(panel.lamps[Control::Scene].second == 74);
    REQUIRE(panel.lamps.count(Control::Pattern) == 1u);
    CHECK(panel.lamps[Control::Pattern].second == 0);
}
