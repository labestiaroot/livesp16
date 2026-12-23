// HOME SceneView v2 (PR-TWL-03D: 4x4 Tracks | EDIT Rail | Device Inspector | 1x16 Scenes) + ContextBar v2 (TWL-03.1):
// deterministic 1280x768 and 800x480 SoftRasterizer renders, zero floating SHIFT bar, vertical EDIT rail context,
// Device Inspector P1/P2/bypass/native strip restore, Scene Breath & clean idle dirty(), and Bug 2 Selector routing.
#include "snapshot/Fixture.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/home/TrackGrid.h"
#include "gui/theme/Theme.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <map>
#include <string>
#include <vector>

namespace
{
std::vector<std::string> drawTexts(const gui::DrawList& dl)
{
    std::vector<std::string> out;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            out.emplace_back(dl.textOf(c));
    return out;
}

bool hasText(const gui::DrawList& dl, std::string_view t)
{
    const auto list = drawTexts(dl);
    return std::find(list.begin(), list.end(), t) != list.end();
}

void tapRect(gui::Shell& shell, const gui::RectF& r, double now)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround((r.x + r.w / 2.0f) / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround((r.y + r.h / 2.0f) / gui::touch::kToCanvas));
    e.value = gui::touch::kDown;
    shell.dispatch(e, now);
    e.value = gui::touch::kUp;
    shell.dispatch(e, now);
}

class DeviceParamSource final : public gui::ParamSource
{
public:
    explicit DeviceParamSource(gui::ParamSource& fallback) : fallback_(fallback) {}

    void registerSpec(std::string key, gui::ColumnSpec spec, float initial = 0.5f)
    {
        specs_[key] = spec;
        values_[std::move(key)] = initial;
    }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto it = specs_.find(key); it != specs_.end())
            return &it->second;
        return fallback_.spec(key);
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = values_.find(key); it != values_.end())
            return it->second;
        return fallback_.get(key, scope);
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        if (const auto it = specs_.find(key); it != specs_.end())
            values_[std::string(key)] = it->second.clamp(v);
        else
            fallback_.set(key, scope, v);
    }

private:
    gui::ParamSource& fallback_;
    std::map<std::string, gui::ColumnSpec, std::less<>> specs_;
    std::map<std::string, float, std::less<>> values_;
};
} // namespace

TEST_CASE("snapshot.home: SceneView PR-D2 Dual 4x4 and ContextBar render deterministically at 1280x768 and 800x480 "
          "with transient SHIFT overlay",
          "[snapshot]")
{
    namespace L = gui::layout;
    for (const auto& r :
         {L::slotA, L::slotB, L::slotD, L::slotE, L::mixerBtn, L::busesBtn, L::xyFxReserved, L::songBtn, L::utilityBtn})
        CHECK(L::onGrid(r));
    CHECK(L::slotE.x + L::slotE.w == L::utilityBtn.x + L::utilityBtn.w);
    CHECK(L::busesBtn.x + L::busesBtn.w < L::songBtn.x);
    CHECK(L::songBtn.x + L::songBtn.w < L::utilityBtn.x);

    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    const auto& dl0 = fx.settle();

    // ContextBar PR-D2 elements present; legacy SCOPE / QUANTIZE / DEVICES (0) / TRACKS absent.
    CHECK(hasText(dl0, "MIXER"));
    CHECK(hasText(dl0, "BUSES (0)"));
    CHECK(hasText(dl0, "SONG"));
    CHECK(hasText(dl0, "UTILITY"));
    CHECK_FALSE(hasText(dl0, "DEVICES (0)"));
    CHECK_FALSE(hasText(dl0, "SCOPE"));
    CHECK_FALSE(hasText(dl0, "GLB"));
    CHECK_FALSE(hasText(dl0, "TRACKS"));

    // SceneView PR-D2 Dual 4x4 RACKS + TRACKS present, zero PAD FOCUS / HOLD PAD / permanent EDIT rail.
    CHECK(hasText(dl0, "Kick_01"));
    CHECK(hasText(dl0, "MIDI CH.10"));
    CHECK(hasText(dl0, "R01"));
    CHECK(hasText(dl0, "R16"));
    CHECK_FALSE(hasText(dl0, "PAD FOCUS"));
    CHECK_FALSE(hasText(dl0, "HOLD PAD"));
    CHECK_FALSE(hasText(dl0, "COPY"));
    CHECK_FALSE(hasText(dl0, "SCN 01"));
    CHECK_FALSE(hasText(dl0, "SHIFT ACTION"));

    // Deterministic 1280x768 and 800x480 renders.
    const auto img1280a = snapshot::render(dl0, 1280, 768);
    const auto img1280b = snapshot::render(dl0, 1280, 768);
    REQUIRE(img1280a.px.size() == 1280u * 768u);
    CHECK(snapshot::compare(img1280a, img1280b, "home-1280").same());

    const auto img800a = snapshot::render(dl0, 800, 480);
    const auto img800b = snapshot::render(dl0, 800, 480);
    REQUIRE(img800a.px.size() == 800u * 480u);
    CHECK(snapshot::compare(img800a, img800b, "home-800").same());

    // PR-D2 D-04: holding SHIFT reveals transient edit overlay (COPY/PASTE/DUP/DEL/UNDO/REDO) and hides cleanly on
    // release.
    fx.shell->state().shift = true;
    const auto& dlShift = fx.settle();
    CHECK(hasText(dlShift, "COPY"));
    CHECK(hasText(dlShift, "PASTE"));
    CHECK(hasText(dlShift, "DUP"));
    CHECK(hasText(dlShift, "DEL"));
    CHECK(hasText(dlShift, "UNDO"));
    CHECK(hasText(dlShift, "REDO"));
    const auto imgShift1280 = snapshot::render(dlShift, 1280, 768);
    const auto imgShift800 = snapshot::render(dlShift, 800, 480);
    CHECK(snapshot::compare(imgShift800, snapshot::render(dlShift, 800, 480), "home-shift-800").same());
    CHECK(snapshot::compare(img1280a, imgShift1280, "home-shift-diff").differing > 0);
    fx.shell->state().shift = false;
    const auto& dlReleased = fx.settle();
    CHECK_FALSE(hasText(dlReleased, "COPY"));
    CHECK(snapshot::compare(img1280a, snapshot::render(dlReleased, 1280, 768), "home-shift-restored").same());
}

TEST_CASE("snapshot.home: SceneView PR-D2 SHIFT overlay context-awareness (RACKS vs TRACKS)", "[snapshot]")
{
    namespace L = gui::layout;
    constexpr auto d2RackRect = [](int r1) noexcept -> gui::RectF
    {
        const int row = 3 - (r1 - 1) / 4;
        const int col = (r1 - 1) % 4;
        return {28.0f + 132.0f * static_cast<float>(col), 172.0f + 120.0f * static_cast<float>(row), 124.0f, 112.0f};
    };
    constexpr auto d2TrackRect = [](int t1) noexcept -> gui::RectF
    {
        const int row = 3 - (t1 - 1) / 4;
        const int col = (t1 - 1) % 4;
        return {588.0f + 168.0f * static_cast<float>(col), 172.0f + 120.0f * static_cast<float>(row), 160.0f, 112.0f};
    };
    constexpr auto d2ShiftBtn = [](int i) noexcept -> gui::RectF
    { return {148.0f + 184.0f * static_cast<float>(i), 604.0f, 176.0f, 48.0f}; };

    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::Shell* shellPtr = nullptr;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.commands = [&sent, &shellPtr](const gui::UiCommand& c)
    {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                       std::to_string(c.c));
        if (c.id == "scene.focus" && shellPtr != nullptr)
            shellPtr->state().focusedScene = c.a;
        return true;
    };

    gui::Shell shell(std::move(cfg));
    shellPtr = &shell;
    snapshot::homeTracks(shell.state());
    shell.state().scene = 3;
    shell.state().focusedScene = -1;

    double now = 10000.0;
    gui::DrawList dl;
    const auto settle = [&]
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell.frame(dl, now);
        }
    };
    const auto tap = [&](const gui::RectF& r)
    {
        tapRect(shell, r, now);
        settle();
    };

    // 1. State 0 (RACKS focus, focusedScene == -1): SHIFT overlay dispatches scene.* on active rack (3 -> idx 2).
    shell.state().shift = true;
    settle();
    CHECK(hasText(dl, "COPY"));

    tap(d2ShiftBtn(0)); // COPY
    tap(d2ShiftBtn(1)); // PASTE
    tap(d2ShiftBtn(4)); // UNDO
    tap(d2ShiftBtn(5)); // REDO
    REQUIRE(sent.size() == 4);
    CHECK(sent[0] == "scene.copy 2 0 0");
    CHECK(sent[1] == "scene.paste 2 0 0");
    CHECK(sent[2] == "edit.undo 0 0 0");
    CHECK(sent[3] == "edit.redo 0 0 0");

    tap(d2ShiftBtn(2)); // DUP
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "COPY RACK TO"));
    shell.back();
    settle();
    CHECK(shell.popupDepth() == 0);

    tap(d2ShiftBtn(3)); // DEL
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "DELETE RACK"));
    shell.back();
    settle();
    CHECK(shell.popupDepth() == 0);

    // 2. Tap Rack 5 tile (without SHIFT): focuses Rack 5 (idx 4), switches focus to TRACKS block.
    shell.state().shift = false;
    settle();
    sent.clear();
    tap(d2RackRect(5));
    CHECK(shell.state().focusedScene == 4);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0] == "scene.focus 4 0 0");

    // 3. Tap Track 6 tile in right 4x4: selects Track 6; SHIFT overlay dispatches track.* / track modals.
    sent.clear();
    tap(d2TrackRect(6));
    CHECK(shell.current().id == "home");
    CHECK(shell.state().selectedTrack == 6);

    shell.state().shift = true;
    settle();
    tap(d2ShiftBtn(0));
    tap(d2ShiftBtn(1));
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == "track.copy 4 5 1");
    CHECK(sent[1] == "track.paste 4 5 1");

    tap(d2ShiftBtn(2));
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "COPY TRACK TO"));
    shell.back();
    settle();

    tap(d2ShiftBtn(3));
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "DELETE TRACK"));
    shell.back();
    settle();

    // Tapping Track 6 a second time (without SHIFT) opens track.menu.
    shell.state().shift = false;
    settle();
    tap(d2TrackRect(6));
    CHECK(shell.current().id == "track.menu");
}

TEST_CASE("snapshot.home: PR-D2 SceneView keeps native Track KnobStrip clean and ContextBar BUSES opens device.matrix",
          "[snapshot]")
{
    namespace L = gui::layout;
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    fx.settle();
    CHECK(fx.shell->strip().model().tab == "TRACK 1");
    REQUIRE(fx.shell->strip().model().columns[0].spec != nullptr);
    CHECK(fx.shell->strip().model().columns[0].spec->label == "VOLUME");
    CHECK(fx.shell->strip().model().columns[1].spec->label == "PAN");

    tapRect(*fx.shell, L::busesBtn, fx.now);
    fx.settle();
    CHECK(fx.shell->current().id == "device.matrix");
}

TEST_CASE("snapshot.home: Dual 4x4 Racks Scene Breath, exclusive focus border, and clean idle dirty()", "[snapshot]")
{
    namespace L = gui::layout;
    constexpr auto d2RackRect = [](int r1) noexcept -> gui::RectF
    {
        const int row = 3 - (r1 - 1) / 4;
        const int col = (r1 - 1) % 4;
        return {28.0f + 132.0f * static_cast<float>(col), 172.0f + 120.0f * static_cast<float>(row), 124.0f, 112.0f};
    };
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    fx.shell->state().scene = 1;
    fx.shell->state().focusedScene = -1;
    const auto& dlBase = fx.settle();
    const auto imgBase = snapshot::render(dlBase, 1280, 768);

    // 1. Scene Breath: sceneTriggeredMask = (1u << 2) produces pixel diff strictly inside Rack 3's d2RackRect(3).
    fx.shell->state().sceneTriggeredMask = (1u << 2);
    fx.now += 20.0;
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now);
    const auto imgBreath = snapshot::render(fx.dl, 1280, 768);
    const auto breathDiff = snapshot::compare(imgBase, imgBreath, "home-scene-breath");
    const auto r3 = d2RackRect(3);
    CHECK(breathDiff.differing > 0);
    CHECK(breathDiff.x0 >= static_cast<int>(r3.x) - 1);
    CHECK(breathDiff.x1 <= static_cast<int>(r3.x + r3.w) + 1);
    CHECK(breathDiff.y0 >= static_cast<int>(r3.y) - 1);
    CHECK(breathDiff.y1 <= static_cast<int>(r3.y + r3.h) + 1);

    // TrackGrid::dirty() is true while flash is active, and returns false once mask=0 and time > motionPadFlashMs + 20.
    REQUIRE(fx.shell->body() != nullptr);
    fx.shell->state().sceneTriggeredMask = 0;
    CHECK(fx.shell->body()->dirty(fx.now + 10.0));
    fx.now += static_cast<double>(gui::tokens::motionPadFlashMs) + 25.0;
    CHECK_FALSE(fx.shell->body()->dirty(fx.now));

    // Also verify standalone TrackGrid widget reports dirty(nowMs) == false on clean idle.
    auto standalone = gui::screens::makeTrackTileGrid(
        fx.shell->current(), {L::bodyRects(gui::BodyTemplate::Full).content, {}, fx.shell.get()});
    REQUIRE(standalone != nullptr);
    gui::DrawList standaloneDl;
    gui::UiContext ctx{gui::theme::palette(true), &snapshot::measure, fx.now, fx.shell->focus()};
    standalone->build(standaloneDl, ctx);
    CHECK_FALSE(standalone->dirty(fx.now));

    // 2. Exclusive focus outline on focused Rack vs unfocused peers.
    fx.shell->state().scene = 1;
    fx.shell->state().focusedScene = 4; // Rack 5 focused while Rack 1 is active
    const auto& dlFocus5 = fx.settle();
    const auto imgFocus5 = snapshot::render(dlFocus5, 1280, 768);
    fx.shell->state().focusedScene = 7; // Rack 8 focused
    const auto& dlFocus8 = fx.settle();
    const auto imgFocus8 = snapshot::render(dlFocus8, 1280, 768);
    CHECK(snapshot::compare(imgFocus5, imgFocus8, "home-focus-5-vs-8").differing > 0);
}

TEST_CASE("snapshot.home: Bug 2 Selector turn and SelectorPush in SceneView State 0 (Global) vs State 1 (Focused)",
          "[snapshot][bug2]")
{
    namespace L = gui::layout;
    constexpr auto d2RackRect = [](int r1) noexcept -> gui::RectF
    {
        const int row = 3 - (r1 - 1) / 4;
        const int col = (r1 - 1) % 4;
        return {28.0f + 132.0f * static_cast<float>(col), 172.0f + 120.0f * static_cast<float>(row), 124.0f, 112.0f};
    };
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::Shell* shellPtr = nullptr;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.commands = [&sent, &shellPtr](const gui::UiCommand& c)
    {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                       std::to_string(c.c));
        if (c.id == "scene.focus" && shellPtr != nullptr)
            shellPtr->state().focusedScene = c.a;
        return true;
    };

    gui::Shell shell(std::move(cfg));
    shellPtr = &shell;
    snapshot::homeTracks(shell.state());
    shell.state().scene = 1;
    shell.state().selectedTrack = 1;
    shell.state().focusedScene = -1;

    double now = 10000.0;
    gui::DrawList dl;
    const auto settle = [&]
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell.frame(dl, now);
        }
    };
    const auto turnSelector = [&](int delta)
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = hal::Control::Selector;
        e.value = static_cast<std::int16_t>(delta);
        shell.dispatch(e, now);
        now += 10.0;
    };
    const auto pushSelector = [&]
    {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Press;
        e.control = hal::Control::SelectorPush;
        e.value = 127;
        shell.dispatch(e, now);
        now += 10.0;
    };

    settle();
    const auto baseline = snapshot::render(dl, 1280, 768);

    // State 0 (Global, focusedScene == -1): Selector turn moves the global Rack cursor locally with 0 <-> 15 wrap
    // inside the Left 4x4 RACKS panel, emitting ZERO commands to Engine.
    turnSelector(1);
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.empty());
    settle();
    const auto imgCursor1 = snapshot::render(dl, 1280, 768);
    const auto diff1 = snapshot::compare(baseline, imgCursor1, "home-global-cursor-1");
    CHECK(diff1.differing > 0);
    CHECK(diff1.x0 >= 16);
    CHECK(diff1.y0 >= 128);
    CHECK(diff1.y1 <= static_cast<int>(d2RackRect(2).y + d2RackRect(2).h) + 2);

    turnSelector(-2); // wraps 1 -> 0 -> 15
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.empty());
    settle();
    const auto imgCursor15 = snapshot::render(dl, 1280, 768);
    const auto diff15 = snapshot::compare(baseline, imgCursor15, "home-global-cursor-15");
    CHECK(diff15.differing > 0);
    CHECK(diff15.x0 >= 16);
    CHECK(diff15.y0 >= 128);
    CHECK(snapshot::compare(imgCursor1, imgCursor15, "home-global-cursor-1-vs-15").differing > 0);

    turnSelector(1); // wraps 15 -> 0
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.empty());
    settle();
    const auto imgWrapped0 = snapshot::render(dl, 1280, 768);
    CHECK(snapshot::compare(baseline, imgWrapped0, "home-global-wrap-0").differing == 0);

    turnSelector(3); // cursor at Scene 4 (index 3)
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.empty());

    // SelectorPush in State 0 enters State 1 (focusedScene == target, scene.focus) without opening track.menu.
    pushSelector();
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == 3);
    REQUIRE(sent.size() == 1);
    CHECK(sent.back() == "scene.focus 3 0 0");
    settle();

    // State 1 (focusedScene >= 0): Selector cycles selectedTrack 1..16 with wrap.
    turnSelector(-1);
    CHECK(shell.state().selectedTrack == 16);
    CHECK(shell.state().focusedScene == 3);
    turnSelector(1);
    CHECK(shell.state().selectedTrack == 1);
    turnSelector(4);
    CHECK(shell.state().selectedTrack == 5);
    CHECK(shell.current().id == "home");

    // State 1 + SHIFT: Selector cycles focusedScene 0..15 with wrap.
    shell.state().shift = true;
    turnSelector(-4); // wraps 3 -> 15
    CHECK(shell.state().focusedScene == 15);
    CHECK(sent.back() == "scene.focus 15 0 0");
    CHECK(shell.state().selectedTrack == 5);
    turnSelector(1); // wraps 15 -> 0
    CHECK(shell.state().focusedScene == 0);
    CHECK(sent.back() == "scene.focus 0 0 0");
    turnSelector(2);
    CHECK(shell.state().focusedScene == 2);
    CHECK(sent.back() == "scene.focus 2 0 0");
    shell.state().shift = false;

    // SelectorPush in State 1 opens track.menu; SHIFT + SelectorPush opens track.browse (Sample track).
    pushSelector();
    CHECK(shell.current().id == "track.menu");
    CHECK(shell.state().focusedScene == 2);
    CHECK(shell.state().selectedTrack == 5);

    shell.back();
    settle();
    REQUIRE(shell.current().id == "home");
    REQUIRE(shell.state().focusedScene == 2);

    shell.state().shift = true;
    pushSelector();
    shell.state().shift = false;
    CHECK(shell.current().id == "track.browse");
}

TEST_CASE("T4.4a: HomeScreen renders PLAY badge on Racks when playingRacksMask != 0", "[snapshot][home][t4-4a]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    fx.shell->state().playing = false;
    fx.shell->state().playingRacksMask = 0u;
    const gui::DrawList dlOff = fx.settle();
    CHECK_FALSE(hasText(dlOff, "PLAY"));

    fx.shell->state().playingRacksMask = static_cast<std::uint16_t>((1u << 2) | (1u << 5));
    const gui::DrawList dlOn = fx.settle();
    int playBadges = 0;
    for (const auto& c : dlOn.commands())
        if (c.op == gui::DrawCmd::Op::Text && dlOn.textOf(c) == "PLAY")
            ++playBadges;
    CHECK(playBadges == 2);

    const auto imgOff = snapshot::render(dlOff, 1280, 768);
    const auto imgOn = snapshot::render(dlOn, 1280, 768);
    CHECK(snapshot::compare(imgOff, imgOn, "home-play-badge-mask").differing > 0);
}
