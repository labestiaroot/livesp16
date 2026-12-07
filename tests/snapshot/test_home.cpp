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

TEST_CASE("snapshot.home: SceneView v2 and ContextBar v2 render deterministically at 1280x768 and 800x480 without floating SHIFT bar",
          "[snapshot]")
{
    namespace L = gui::layout;
    for (const auto& r : {L::slotA, L::slotB, L::slotD, L::scopePill, L::slotE, L::devicesBtn, L::songBtn, L::utilityBtn})
        CHECK(L::onGrid(r));
    CHECK(L::slotE.x + L::slotE.w == L::utilityBtn.x + L::utilityBtn.w);
    CHECK(L::devicesBtn.x + L::devicesBtn.w < L::songBtn.x);
    CHECK(L::songBtn.x + L::songBtn.w < L::utilityBtn.x);

    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    const auto& dl0 = fx.settle();

    // ContextBar v2 elements present; legacy TRACKS button absent.
    CHECK(hasText(dl0, "DEVICES (0)"));
    CHECK(hasText(dl0, "SONG"));
    CHECK(hasText(dl0, "UTILITY"));
    CHECK(hasText(dl0, "SCOPE"));
    CHECK(hasText(dl0, "GLB"));
    CHECK_FALSE(hasText(dl0, "TRACKS"));

    // SceneView v2 Left 4x4 Tracks, EDIT Rail, Device Inspector, and Bottom 1x16 Scenes present.
    CHECK(hasText(dl0, "Kick_01"));
    CHECK(hasText(dl0, "MIDI CH.10"));
    CHECK(hasText(dl0, "P01"));
    CHECK(hasText(dl0, "MST"));
    CHECK(hasText(dl0, "COPY"));
    CHECK(hasText(dl0, "PAST"));
    CHECK(hasText(dl0, "DUP"));
    CHECK(hasText(dl0, "DEL"));
    CHECK(hasText(dl0, "UNDO"));
    CHECK(hasText(dl0, "REDO"));
    CHECK(hasText(dl0, "SCN"));
    CHECK(hasText(dl0, "TRK"));
    CHECK(hasText(dl0, "P1"));
    CHECK(hasText(dl0, "EMPTY"));
    CHECK(hasText(dl0, "R01"));
    CHECK(hasText(dl0, "R16"));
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

    // Confirm NO floating SHIFT ACTION bar appears when shift = true (pixel-for-pixel check on body region y 136..647).
    fx.shell->state().shift = true;
    const auto& dlShift = fx.settle();
    CHECK_FALSE(hasText(dlShift, "SHIFT ACTION"));
    const auto imgShift1280 = snapshot::render(dlShift, 1280, 768);
    const auto imgShift800 = snapshot::render(dlShift, 800, 480);
    CHECK(snapshot::compare(imgShift800, snapshot::render(dlShift, 800, 480), "home-shift-800").same());

    const int bodyY0 = static_cast<int>(L::bodyY);
    const int bodyY1 = static_cast<int>(L::stripY);
    long bodyDiffs = 0;
    for (int y = bodyY0; y < bodyY1; ++y)
        for (int x = 0; x < 1280; ++x)
            if (img1280a.px[static_cast<std::size_t>(y * 1280 + x)] !=
                imgShift1280.px[static_cast<std::size_t>(y * 1280 + x)])
                ++bodyDiffs;
    CHECK(bodyDiffs == 0);
    fx.shell->state().shift = false;
}

TEST_CASE("snapshot.home: SceneView v2 vertical EDIT rail context-awareness (GLB, S01..S16, T01..T16)", "[snapshot]")
{
    namespace L = gui::layout;
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.commands = [&sent](const gui::UiCommand& c) {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                       std::to_string(c.c));
        return true;
    };

    gui::Shell shell(std::move(cfg));
    snapshot::homeTracks(shell.state());
    shell.state().scene = 3;
    shell.state().focusedScene = -1;

    double now = 10000.0;
    gui::DrawList dl;
    const auto settle = [&] {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell.frame(dl, now);
        }
    };
    const auto tap = [&](const gui::RectF& r) {
        tapRect(shell, r, now);
        settle();
    };

    // 1. State 0 (Global, focusedScene == -1, deviceTab == MST): header badge "GLB", dispatches scene.* on active scene (3 -> idx 2).
    settle();
    CHECK(hasText(dl, "GLB"));

    tap(L::sceneV2EditBtnRect(0)); // COPY
    tap(L::sceneV2EditBtnRect(1)); // PAST
    tap(L::sceneV2EditBtnRect(4)); // UNDO
    tap(L::sceneV2EditBtnRect(5)); // REDO
    REQUIRE(sent.size() == 4);
    CHECK(sent[0] == "scene.copy 2 0 0");
    CHECK(sent[1] == "scene.paste 2 0 0");
    CHECK(sent[2] == "edit.undo 0 0 0");
    CHECK(sent[3] == "edit.redo 0 0 0");

    tap(L::sceneV2EditBtnRect(2)); // DUP
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "COPY SCENE TO"));
    shell.back();
    settle();
    CHECK(shell.popupDepth() == 0);

    tap(L::sceneV2EditBtnRect(3)); // DEL
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "DELETE SCENE"));
    shell.back();
    settle();
    CHECK(shell.popupDepth() == 0);

    // 2. Tap Scene 5 cell: focuses Scene 5 (idx 4), switches tab to SCN, EDIT rail shows "S05".
    sent.clear();
    tap(L::sceneV2SceneRect(5));
    CHECK(shell.state().focusedScene == 4);
    REQUIRE(sent.size() == 1);
    CHECK(sent[0] == "scene.focus 4 0 0");
    CHECK(hasText(dl, "S05"));

    sent.clear();
    tap(L::sceneV2EditBtnRect(0));
    tap(L::sceneV2EditBtnRect(1));
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == "scene.copy 4 0 0");
    CHECK(sent[1] == "scene.paste 4 0 0");

    tap(L::sceneV2EditBtnRect(2));
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "COPY SCENE TO"));
    shell.back();
    settle();

    tap(L::sceneV2EditBtnRect(3));
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "DELETE SCENE"));
    shell.back();
    settle();

    // 3. Tap Track 6 tile: selects Track 6, switches tab to TRK, EDIT rail shows "T06", dispatches track.* / track modals.
    sent.clear();
    tap(L::sceneV2TrackRect(6));
    CHECK(shell.current().id == "home");
    CHECK(shell.state().selectedTrack == 6);
    CHECK(hasText(dl, "T06"));

    tap(L::sceneV2EditBtnRect(0));
    tap(L::sceneV2EditBtnRect(1));
    REQUIRE(sent.size() == 2);
    CHECK(sent[0] == "track.copy 4 5 1");
    CHECK(sent[1] == "track.paste 4 5 1");

    tap(L::sceneV2EditBtnRect(2));
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "COPY TRACK TO"));
    shell.back();
    settle();

    tap(L::sceneV2EditBtnRect(3));
    REQUIRE(shell.popupDepth() == 1);
    CHECK(hasText(dl, "DELETE TRACK"));
    shell.back();
    settle();

    // Tapping Track 6 a second time (while selected and in TRK tab) opens track.menu.
    tap(L::sceneV2TrackRect(6));
    CHECK(shell.current().id == "track.menu");
}

TEST_CASE("snapshot.home: Device Inspector slots, P1/P2 paging, bypass toggle, and native Track strip restore",
          "[snapshot]")
{
    namespace L = gui::layout;
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource baseValues;
    DeviceParamSource values(baseValues);
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    std::deque<std::string> keyStorage;
    auto regGroup = [&](std::string_view prefix, std::array<std::string_view, base::kKnobs> labels,
                        std::array<std::string_view, base::kKnobs>& outKeys) {
        for (int k = 0; k < base::kKnobs; ++k)
        {
            keyStorage.push_back(std::string(prefix) + ".p" + std::to_string(k + 1));
            const std::string& key = keyStorage.back();
            outKeys[static_cast<std::size_t>(k)] = key;
            gui::ColumnSpec s;
            s.label = labels[static_cast<std::size_t>(k)];
            s.kind = gui::ColumnSpec::Kind::Continuous;
            s.minValue = 0.0f;
            s.maxValue = 1.0f;
            s.coarseStep = 0.05f;
            s.fineStep = 0.01f;
            values.registerSpec(key, s, 0.25f + 0.1f * static_cast<float>(k));
        }
    };

    gui::screens::DeviceChainView chain {};
    chain.changes = 1;
    chain.scopes[0].capacity = base::kMasterChainMax; // 6
    chain.scopes[1].capacity = base::kRackChainMax;   // 4
    chain.scopes[2].capacity = base::kTrackChainMax;  // 6
    for (int i = base::kRackChainMax; i < base::kTrackChainMax; ++i)
        chain.scopes[1].slots[static_cast<std::size_t>(i)].available = false;

    // Master slot 1 (mst1.*)
    {
        auto& s = chain.scopes[0].slots[1];
        s.effect = "limiter";
        s.name = "LIMITER";
        s.pageCount = 1;
        regGroup("mst1.lim", {"THRESH", "CEIL", "REL", "GAIN", "LOOK", "MODE"}, s.page1);
    }
    // Scene/Rack slot 0 (rack0.*)
    {
        auto& s = chain.scopes[1].slots[0];
        s.effect = "compressor";
        s.name = "RACK COMP";
        s.pageCount = 1;
        regGroup("rack0.comp", {"THRESH", "RATIO", "ATTACK", "RELEASE", "KNEE", "MAKEUP"}, s.page1);
    }
    // Track slot 0 (fx1.*, 2 pages) and slot 2 (trk2.*, 1 page)
    {
        auto& s = chain.scopes[2].slots[0];
        s.effect = "delay";
        s.name = "DELAY";
        s.pageCount = 2;
        s.bypass = false;
        regGroup("fx1.delay.pg1", {"TIME", "FDBK", "DAMP", "MIX", "WIDTH", "SYNC"}, s.page1);
        regGroup("fx1.delay.pg2", {"HPF", "LPF", "PING", "WOW", "FLUT", "LEVEL"}, s.page2);
    }
    {
        auto& s = chain.scopes[2].slots[2];
        s.effect = "eq";
        s.name = "PARAM EQ";
        s.pageCount = 1;
        regGroup("trk2.eq", {"LOW", "MID", "HIGH", "LOFRQ", "HIFRQ", "GAIN"}, s.page1);
    }

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.views = [&chain](std::string_view name) -> const void* {
        return name == "device.chain" ? &chain : nullptr;
    };
    cfg.commands = [&sent](const gui::UiCommand& c) {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                       std::to_string(c.c));
        return true;
    };

    gui::Shell shell(std::move(cfg));
    snapshot::homeTracks(shell.state());
    shell.state().focusedScene = -1;
    shell.state().selectedTrack = 1;

    double now = 10000.0;
    gui::DrawList dl;
    const auto settle = [&] {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell.frame(dl, now);
        }
    };
    const auto tap = [&](const gui::RectF& r) {
        tapRect(shell, r, now);
        settle();
    };

    settle();

    // 1. [MST] tab: slot 1 ("LIMITER") maps mst1.* encoders onto shell.strip().model().
    tap(L::sceneV2DeviceSlotRect(1));
    CHECK(hasText(dl, "LIMITER"));
    CHECK(shell.strip().model().tab == "LIMITER");
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    CHECK(shell.strip().model().columns[0].spec->label == "THRESH");
    CHECK(shell.strip().model().columns[1].spec->label == "CEIL");

    // 2. [SCN] tab: verify all 6 slots render (4 active + 2 em-dash unavailable), slot 0 binds rack0.*.
    tap(L::sceneV2DeviceTabRect(1));
    int emDashCount = 0;
    for (const auto& t : drawTexts(dl))
        if (t == "\xE2\x80\x94")
            ++emDashCount;
    CHECK(emDashCount == 2);
    tap(L::sceneV2DeviceSlotRect(0));
    CHECK(hasText(dl, "RACK COMP"));
    CHECK(shell.strip().model().tab == "RACK COMP");
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    CHECK(shell.strip().model().columns[1].spec->label == "RATIO");

    // 3. [TRK] tab: slot 0 ("DELAY", 2 pages) binds page1, [P1]/[P2] switches to page2, bypass pill toggles bypass,
    //    slot 2 ("PARAM EQ") binds trk2.*, and EMPTY slot 1 restores native Track strip (VOLUME/PAN/...).
    tap(L::sceneV2DeviceTabRect(2));
    tap(L::sceneV2DeviceSlotRect(0));
    CHECK(hasText(dl, "DELAY"));
    CHECK(hasText(dl, "P1/P2"));
    CHECK(hasText(dl, "P1"));
    CHECK(hasText(dl, "ON"));
    CHECK(shell.strip().model().tab == "DELAY");
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    CHECK(shell.strip().model().columns[0].spec->label == "TIME");

    // Tap [P1] -> switches to P2 and updates strip encoders to page2.
    tap(L::sceneV2DevicePageRect);
    CHECK(hasText(dl, "P2"));
    CHECK(shell.strip().model().tab == "DELAY");
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    CHECK(shell.strip().model().columns[0].spec->label == "HPF");
    CHECK(shell.strip().model().columns[5].spec->label == "LEVEL");

    // Tap ON/BYP pill -> dispatches device.toggleBypass and reflects BYP when state updates.
    sent.clear();
    tap(L::sceneV2DeviceBypassRect(0));
    REQUIRE(sent.size() == 1);
    CHECK(sent[0] == "device.toggleBypass 2 0 0");
    chain.scopes[2].slots[0].bypass = true;
    ++chain.changes;
    settle();
    CHECK(hasText(dl, "BYP"));

    // Select populated slot 2 ("PARAM EQ") -> binds trk2.* keys.
    tap(L::sceneV2DeviceSlotRect(2));
    CHECK(hasText(dl, "PARAM EQ"));
    CHECK(shell.strip().model().tab == "PARAM EQ");
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    CHECK(shell.strip().model().columns[0].spec->label == "LOW");

    // Select EMPTY slot 1 -> restores native Track strip (VOLUME / PAN / ...).
    tap(L::sceneV2DeviceSlotRect(1));
    CHECK(shell.strip().model().tab == "TRACK 1");
    REQUIRE(shell.strip().model().columns[0].spec != nullptr);
    REQUIRE(shell.strip().model().columns[1].spec != nullptr);
    CHECK(shell.strip().model().columns[0].spec->label == "VOLUME");
    CHECK(shell.strip().model().columns[1].spec->label == "PAN");
}

TEST_CASE("snapshot.home: Bottom 1x16 Scenes Strip Scene Breath, exclusive focus border, and clean idle dirty()",
          "[snapshot]")
{
    namespace L = gui::layout;
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->current().id == "home");
    fx.shell->state().scene = 1;
    fx.shell->state().focusedScene = -1;
    const auto& dlBase = fx.settle();
    const auto imgBase = snapshot::render(dlBase, 1280, 768);

    // 1. Scene Breath: sceneTriggeredMask = (1u << 2) produces pixel diff strictly inside Scene 3's sceneV2SceneRect(3).
    fx.shell->state().sceneTriggeredMask = (1u << 2);
    fx.now += 20.0;
    fx.dl.clear();
    fx.shell->frame(fx.dl, fx.now);
    const auto imgBreath = snapshot::render(fx.dl, 1280, 768);
    const auto breathDiff = snapshot::compare(imgBase, imgBreath, "home-scene-breath");
    const auto r3 = L::sceneV2SceneRect(3);
    CHECK(breathDiff.differing > 0);
    CHECK(breathDiff.x0 >= static_cast<int>(r3.x) - 1);
    CHECK(breathDiff.x1 <= static_cast<int>(r3.x + r3.w) + 1);
    CHECK(breathDiff.y0 >= 556);
    CHECK(breathDiff.y1 <= 632);

    // TrackGrid::dirty() is true while flash is active, and returns false once mask=0 and time > motionPadFlashMs + 20.
    REQUIRE(fx.shell->body() != nullptr);
    fx.shell->state().sceneTriggeredMask = 0;
    CHECK(fx.shell->body()->dirty(fx.now + 10.0));
    fx.now += static_cast<double>(gui::tokens::motionPadFlashMs) + 25.0;
    CHECK_FALSE(fx.shell->body()->dirty(fx.now));

    // Also verify standalone TrackGrid widget reports dirty(nowMs) == false on clean idle.
    auto standalone = gui::screens::makeTrackTileGrid(fx.shell->current(), {L::bodyRects(gui::BodyTemplate::Full).content, {}, fx.shell.get()});
    REQUIRE(standalone != nullptr);
    gui::DrawList standaloneDl;
    gui::UiContext ctx {gui::theme::palette(true), &snapshot::measure, fx.now, fx.shell->focus()};
    standalone->build(standaloneDl, ctx);
    CHECK_FALSE(standalone->dirty(fx.now));

    // 2. Exclusive orange focus border (p.accent) on focusedScene vs activeScene.
    fx.shell->state().scene = 1;
    fx.shell->state().focusedScene = 4; // Scene 5 focused while Scene 1 is active
    const auto& dlFocus5 = fx.settle();
    const auto pal = gui::theme::palette(true);
    auto hasAccentStrokeIn = [&](const gui::DrawList& dl, const gui::RectF& target) {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.argb == pal.accent &&
                c.rect.x >= target.x && c.rect.x + c.rect.w <= target.x + target.w &&
                c.rect.y >= target.y && c.rect.y + c.rect.h <= target.y + target.h)
                return true;
        return false;
    };
    CHECK(hasAccentStrokeIn(dlFocus5, L::sceneV2SceneRect(5)));
    CHECK_FALSE(hasAccentStrokeIn(dlFocus5, L::sceneV2SceneRect(1)));

    const auto imgFocus5 = snapshot::render(dlFocus5, 1280, 768);
    fx.shell->state().focusedScene = 7; // Scene 8 focused
    const auto& dlFocus8 = fx.settle();
    CHECK(hasAccentStrokeIn(dlFocus8, L::sceneV2SceneRect(8)));
    CHECK_FALSE(hasAccentStrokeIn(dlFocus8, L::sceneV2SceneRect(5)));
    CHECK_FALSE(hasAccentStrokeIn(dlFocus8, L::sceneV2SceneRect(1)));
    const auto imgFocus8 = snapshot::render(dlFocus8, 1280, 768);
    CHECK(snapshot::compare(imgFocus5, imgFocus8, "home-focus-5-vs-8").differing > 0);
}

TEST_CASE("snapshot.home: Bug 2 Selector turn and SelectorPush in SceneView State 0 (Global) vs State 1 (Focused)",
          "[snapshot][bug2]")
{
    namespace L = gui::layout;
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.commands = [&sent](const gui::UiCommand& c) {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                       std::to_string(c.c));
        return true;
    };

    gui::Shell shell(std::move(cfg));
    snapshot::homeTracks(shell.state());
    shell.state().scene = 1;
    shell.state().selectedTrack = 1;
    shell.state().focusedScene = -1;

    double now = 10000.0;
    gui::DrawList dl;
    const auto settle = [&] {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell.frame(dl, now);
        }
    };
    const auto turnSelector = [&](int delta) {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = hal::Control::Selector;
        e.value = static_cast<std::int16_t>(delta);
        shell.dispatch(e, now);
        now += 10.0;
    };
    const auto pushSelector = [&] {
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Press;
        e.control = hal::Control::SelectorPush;
        e.value = 127;
        shell.dispatch(e, now);
        now += 10.0;
    };

    settle();
    const auto baseline = snapshot::render(dl, 1280, 768);

    // State 0 (Global, focusedScene == -1): Selector turn moves the global Scene cursor locally with 0 <-> 15 wrap
    // in the bottom 1x16 Scenes Strip, emitting ZERO commands to Engine (M-MR-08 / WF-MR-04), and does NOT enter State 1 or track.menu.
    turnSelector(1);
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.empty());
    settle();
    const auto imgCursor1 = snapshot::render(dl, 1280, 768);
    const auto diff1 = snapshot::compare(baseline, imgCursor1, "home-global-cursor-1");
    CHECK(diff1.differing > 0);
    CHECK(diff1.y0 >= 555);
    CHECK(diff1.y1 <= 634);
    CHECK(diff1.x0 >= static_cast<int>(L::sceneV2SceneRect(1).x) - 1);
    CHECK(diff1.x1 <= static_cast<int>(L::sceneV2SceneRect(2).x + L::sceneV2SceneRect(2).w) + 1);

    turnSelector(-2); // wraps 1 -> 0 -> 15
    CHECK(shell.current().id == "home");
    CHECK(shell.state().focusedScene == -1);
    REQUIRE(sent.empty());
    settle();
    const auto imgCursor15 = snapshot::render(dl, 1280, 768);
    const auto diff15 = snapshot::compare(baseline, imgCursor15, "home-global-cursor-15");
    CHECK(diff15.differing > 0);
    CHECK(diff15.y0 >= 555);
    CHECK(diff15.y1 <= 634);
    CHECK(diff15.x0 >= static_cast<int>(L::sceneV2SceneRect(1).x) - 1);
    CHECK(diff15.x1 <= static_cast<int>(L::sceneV2SceneRect(16).x + L::sceneV2SceneRect(16).w) + 1);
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
