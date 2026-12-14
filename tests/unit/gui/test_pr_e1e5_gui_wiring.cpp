// PR-E1E-5 App / Surface / GUI wiring regression (SoD QA pass, tests-only).
// Covers P0-3A (EngineFeeds silencedMask), P0-3C (Power consume), P0-3D (activeScene fallback),
// P1-3E (handleTouch NaN/Inf + clamp) and P2 (BACK at root scene.focus -1) against production APIs.
#include "gui/core/Shell.h"
#include "gui/core/Feeds.h"
#include "gui/core/UiState.h"
#include "gui/core/Touch.h"
#include "gui/core/Layout.h"
#include "base/Limits.h"
#include "hal/Controls.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string_view>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;

class SimpleParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0.0f; }
    void set(std::string_view, std::uint16_t, float) override {}
};

int gBodyHandles = 0;

struct SpyBody final : public gui::Widget
{
    gui::RectF bounds() const noexcept override { return {}; }
    void build(gui::DrawList&, const gui::UiContext&) const override {}
    bool handle(const hal::ControlEvent&, gui::UiContext&) override
    {
        ++gBodyHandles;
        return true;
    }
};

std::unique_ptr<gui::Widget> makeSpy(const gui::ScreenSpec&, const gui::BodyArgs&)
{
    return std::make_unique<SpyBody>();
}

struct MinimalRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SimpleParamSource values;
    std::vector<gui::UiCommand> commands;
    bool acceptCommand = true;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    MinimalRig()
    {
        const gui::ScreenSpec kHome{
            .id = "home",
            .title = "HOME",
            .parent = {},
            .body = gui::BodyTemplate::Full,
            .contextBar = gui::ContextBarKind::None,
            .rail = {},
            .bodyComponent = "Spy",
            .strip = {},
            .meter = {},
            .featureFlag = {},
            .modal = false,
        };
        screens.add(kHome);
        bodies.add("Spy", &makeSpy);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.commands = [this](const gui::UiCommand& c) {
            commands.push_back(c);
            return acceptCommand;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    void frame()
    {
        now += 50.0;
        dl.clear();
        shell->frame(dl, now);
    }
};
} // namespace

TEST_CASE("PR-E1E-5 P0-3A: EngineFeeds::poll respects silencedMask and UiState mute", "[pr-e1e5]")
{
    gui::EngineFeeds feeds;
    gui::MeterSnapshot m{};
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto i = static_cast<std::size_t>(r);
        m.rackPeak[i][0] = 1.0f;
        m.rackPeak[i][1] = 1.0f;
        m.rackGrDb[i] = -6.0f;
    }
    gui::PlayheadSnapshot p{};

    feeds.supply(m, p);
    feeds.poll(1000.0, nullptr, 0);
    CHECK(feeds.rackGrDb(1) == -6.0f);
    CHECK(feeds.rackGrDb(2) == -6.0f);
    CHECK(feeds.rack(1).db[0] > -1.0f);
    CHECK(feeds.rack(1).db[1] > -1.0f);

    // Muted rack 1 (mask bit 0) decays to silence and its GR is forced to 0; rack 2 stays loud.
    feeds.poll(1016.0, nullptr, 0x0001);
    CHECK(feeds.rackGrDb(1) == 0.0f);
    CHECK(feeds.rackGrDb(2) == -6.0f);
    CHECK(feeds.rack(1).db[0] < 0.0f);
    CHECK(feeds.rack(2).db[0] > -1.0f);

    // UiState mute also silences (single rack-meter truth: UiSync owns mute gating, Feeds owns decaying holds).
    gui::UiState st{};
    st.racks[0].mute = true;
    feeds.poll(1032.0, &st, 0);
    CHECK(feeds.rackGrDb(1) == 0.0f);
    CHECK(feeds.rackGrDb(2) == -6.0f);

    // Unmuted again: the loud feed returns and GR follows it.
    gui::UiState clear{};
    feeds.poll(1048.0, &clear, 0);
    CHECK(feeds.rackGrDb(1) == -6.0f);
}

TEST_CASE("PR-E1E-5 P0-3C: Control::Power Press/Release is consumed without leaking to body", "[pr-e1e5]")
{
    MinimalRig rig;
    gBodyHandles = 0;

    hal::ControlEvent press;
    press.control = hal::Control::Power;
    press.kind = Kind::Press;
    press.value = 100;
    rig.shell->dispatch(press, rig.now);
    hal::ControlEvent release;
    release.control = hal::Control::Power;
    release.kind = Kind::Release;
    release.value = 0;
    rig.shell->dispatch(release, rig.now);
    CHECK(gBodyHandles == 0);
    CHECK(rig.shell->popupDepth() == 0);

    // Control: a normal key still reaches the body, so the zero above proves Power was consumed.
    hal::ControlEvent play;
    play.control = hal::Control::Play;
    play.kind = Kind::Press;
    play.value = 100;
    rig.shell->dispatch(play, rig.now);
    CHECK(gBodyHandles == 1);
}

TEST_CASE("PR-E1E-5 P0-3D: UiState::activeScene falls back to playing scene when focusedScene is out of range",
          "[pr-e1e5]")
{
    gui::UiState st{};
    st.scene = 1; // playing scene 1 -> index 0
    st.focusedScene = -1;
    CHECK(st.activeScene() == 0);
    st.focusedScene = 3;
    CHECK(st.activeScene() == 3);
    st.focusedScene = 15;
    CHECK(st.activeScene() == 15);
    st.focusedScene = 16; // == kScenes: out of range
    CHECK(st.activeScene() == 0);
    st.focusedScene = 99;
    CHECK(st.activeScene() == 0);
    st.focusedScene = -2;
    CHECK(st.activeScene() == 0);

    st.scene = 5; // playing scene 5 -> index 4
    st.focusedScene = 99;
    CHECK(st.activeScene() == 4);
    st.focusedScene = 2;
    CHECK(st.activeScene() == 2);
    st.focusedScene = -1;
    CHECK(st.activeScene() == 4);
}

TEST_CASE("PR-E1E-5 P1-3E: Shell::handleTouch is safe on extremes and clamps to canvas", "[pr-e1e5]")
{
    MinimalRig rig;
    gBodyHandles = 0;

    hal::ControlEvent down;
    down.kind = Kind::Touch;
    down.control = hal::Control::Screen;
    down.value = gui::touch::kDown;

    // Far-negative logical point: float conversion stays finite, clamped to (0, 0) status row -> no body.
    down.x = std::numeric_limits<std::int16_t>::min();
    down.y = std::numeric_limits<std::int16_t>::min();
    CHECK(std::isfinite(gui::touch::x(down)));
    CHECK(std::isfinite(gui::touch::y(down)));
    rig.shell->dispatch(down, rig.now);
    CHECK(gBodyHandles == 0);

    // Far-positive logical point: clamped to (1280, 768) body -> reaches the body without crashing.
    down.x = std::numeric_limits<std::int16_t>::max();
    down.y = std::numeric_limits<std::int16_t>::max();
    CHECK(std::isfinite(gui::touch::x(down)));
    CHECK(std::isfinite(gui::touch::y(down)));
    rig.shell->dispatch(down, rig.now);
    CHECK(gBodyHandles == 1);

    // A valid body touch still works after the extremes (shell state not corrupted).
    down.x = static_cast<std::int16_t>(400); // 400 * 1.6 = 640 lpx
    down.y = static_cast<std::int16_t>(250); // 250 * 1.6 = 400 lpx (body 112..672)
    rig.shell->dispatch(down, rig.now);
    CHECK(gBodyHandles == 2);

    rig.frame();
    CHECK(rig.shell->navigator().hasCurrent());
    CHECK(rig.shell->navigator().current().id == std::string_view("home"));
}

TEST_CASE("PR-E1E-5 P2: Shell BACK at root dispatches scene.focus -1 through the domain command", "[pr-e1e5]")
{
    MinimalRig rig;
    rig.shell->state().focusedScene = 3;

    hal::ControlEvent back;
    back.kind = Kind::Press;
    back.control = hal::Control::Back;
    back.value = 100;

    rig.acceptCommand = true;
    rig.shell->dispatch(back, rig.now);
    REQUIRE(rig.commands.size() == 1u);
    CHECK(rig.commands[0].id == std::string_view("scene.focus"));
    CHECK(rig.commands[0].a == -1);
    // Handled: the domain owns the focus change, so the shell must not directly mutate (single focus path).
    CHECK(rig.shell->state().focusedScene == 3);

    // UnHandled: fallback directly clears to State 0 Global.
    rig.commands.clear();
    rig.acceptCommand = false;
    rig.shell->state().focusedScene = 3;
    rig.shell->dispatch(back, rig.now);
    REQUIRE(rig.commands.size() == 1u);
    CHECK(rig.commands[0].id == std::string_view("scene.focus"));
    CHECK(rig.commands[0].a == -1);
    CHECK(rig.shell->state().focusedScene == -1);
}
