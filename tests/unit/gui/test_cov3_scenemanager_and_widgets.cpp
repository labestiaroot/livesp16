// PR-COV-3 Pass 2 QA — Worker 1:
// Comprehensive behavioral & regression unit tests for:
//   - SceneManager (SceneManagerInput.cpp, SceneManagerScreen.cpp, SceneManagerRender.cpp,
//                   SceneManagerInternal.h, SceneManagerColumns.cpp)
//   - RingView & TakeStrip (RingView.cpp)
//   - ModuleCard (ModuleCard.cpp)
//   - WaveformEditor (WaveformEditor.cpp)
//   - PresetBrowser (PresetBrowser.cpp)

#include "base/Limits.h"
#include "base/rt/CaptureHub.h"
#include "gui/core/Columns.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/Presets.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/scenemanager/SceneManagerColumns.h"
#include "gui/screens/scenemanager/SceneManagerInternal.h"
#include "gui/screens/scenemanager/SceneManagerView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/RingView.h"
#include "gui/widgets/WaveformEditor.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;
namespace sm = gui::screens::scene_manager_detail;

bool hasDrawText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
    {
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    }
    return false;
}

bool hasDrawTextContaining(const gui::DrawList& dl, std::string_view sub)
{
    for (const auto& cmd : dl.commands())
    {
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(sub) != std::string_view::npos)
            return true;
    }
    return false;
}

std::size_t countDrawOp(const gui::DrawList& dl, gui::DrawCmd::Op op)
{
    std::size_t n = 0;
    for (const auto& cmd : dl.commands())
    {
        if (cmd.op == op)
            ++n;
    }
    return n;
}

hal::ControlEvent makeTouch(std::int16_t val, float cx, float cy)
{
    hal::ControlEvent ev;
    ev.kind = Kind::Touch;
    ev.control = hal::Control::Screen;
    ev.value = val;
    ev.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
    ev.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
    return ev;
}

inline const gui::TextMeasure kNoMeasure{};

gui::UiContext makeCtx(gui::FocusState& focus, double nowMs = 100.0, const gui::TextMeasure& measure = kNoMeasure)
{
    return {gui::theme::palette(), measure, nowMs, focus, gui::theme::defaultStyle()};
}

class SceneParamSource final : public gui::ParamSource
{
public:
    bool exposeSpecs = true;

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (! exposeSpecs)
            return nullptr;
        if (const auto* s = gui::screens::sceneManagerColumn(key))
            return s;
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* u = gui::screens::utility::findSetting(key))
            return &u->column;
        return nullptr;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* u = gui::screens::utility::findSetting(key))
            return u->defaultAt(scope);
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        vals_[{std::string(key), scope}] = value;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct RecordedCmd
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

class FakeScreenHost final : public gui::ScreenHost
{
public:
    gui::UiState uiState{};
    gui::EngineFeeds engineFeeds{};
    SceneParamSource params;
    gui::ScreenSpec currentSpec{};
    const gui::StripSpec* boundStrip = nullptr;
    const void* viewPtr = nullptr;
    bool commandResult = true;
    std::vector<RecordedCmd> commands;
    std::vector<std::string> toasts;
    std::vector<gui::MessageRequest> messages;
    std::vector<gui::DialogRequest> dialogs;
    std::vector<gui::ListRequest> lists;
    std::vector<std::unique_ptr<gui::PopupWidget>> popups;

    bool open(std::string_view) override { return true; }
    void back() override {}
    void home() override {}
    void selectTrack(int t) override { uiState.selectedTrack = t; }
    void bindStrip(const gui::StripSpec* s) override { boundStrip = s; }
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
    gui::Toast* showToast(gui::ToastRequest req) override
    {
        toasts.push_back(std::move(req.text));
        return nullptr;
    }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand& c) override
    {
        commands.push_back({std::string(c.id), c.a, c.b, c.c});
        return commandResult;
    }
    const void* view(std::string_view name) const override { return name == "sceneManager" ? viewPtr : nullptr; }
    gui::UiState& state() override { return uiState; }
    const gui::EngineFeeds& feeds() const override { return engineFeeds; }
    gui::ParamSource& values() override { return params; }
    const gui::ScreenSpec& current() const override { return currentSpec; }

    void showList(gui::ListRequest req) override { lists.push_back(std::move(req)); }
    void showMessage(gui::MessageRequest req) override { messages.push_back(std::move(req)); }
    void showDialog(gui::DialogRequest req) override { dialogs.push_back(std::move(req)); }
    gui::PopupWidget* showPopup(std::unique_ptr<gui::PopupWidget> p) override
    {
        p->host = this;
        p->state = &uiState;
        gui::PopupWidget* raw = p.get();
        popups.push_back(std::move(p));
        return raw;
    }
};

struct SceneViewFixture
{
    std::array<gui::screens::SceneSlot, base::kScenes> slots{};
    gui::screens::SceneManagerView view{};
    std::string renamedText;
    int renamedScene = -1;

    SceneViewFixture()
    {
        slots[0].name = "Intro";
        slots[0].hasContent = true;
        slots[0].patterns[0].length = 64;
        slots[0].patterns[0].hasContent = true;
        slots[0].patterns[0].triggers[0] = (std::uint64_t{1} << 0) | (std::uint64_t{1} << 4) | (std::uint64_t{1} << 16);
        slots[0].patterns[0].triggers[1] = (std::uint64_t{1} << 2) | (std::uint64_t{1} << 8);
        slots[0].patterns[1].length = 32;
        slots[0].patterns[1].hasContent = true;
        slots[0].patterns[1].triggers[3] = (std::uint64_t{1} << 0);
        slots[1].name = "Break";
        slots[1].hasContent = true;
        slots[1].patterns[0].length = 16;
        slots[1].patterns[0].triggers[2] = (std::uint64_t{1} << 0);

        view.scenes = slots;
        view.revision = 1;
        view.setName = [this](int sc, std::string_view text)
        {
            renamedScene = sc;
            renamedText.assign(text);
        };
    }
};

struct ShellSceneRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SceneParamSource values;
    SceneViewFixture fixture;
    std::vector<RecordedCmd> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 1000.0;

    ShellSceneRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.views = [this](std::string_view name) -> const void*
        { return name == "sceneManager" ? &fixture.view : nullptr; };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back({std::string(c.id), c.a, c.b, c.c});
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        REQUIRE(shell->open("sceneManager"));
        frame(100.0);
    }

    void frame(double advanceMs = 500.0)
    {
        now += advanceMs;
        dl.clear();
        shell->frame(dl, now);
    }
};

class FakePresetSource final : public gui::PresetSource
{
public:
    bool infoOk = true;
    bool listOk = true;
    bool loadOk = true;
    bool removeOk = true;
    gui::PresetInfo currentInfo{"DELAY", "Warm Tape", gui::PresetKind::User, false, ""};
    std::vector<gui::PresetItem> listItems;
    std::uint64_t nextToken = 42;
    gui::PresetSource::Saved saveResult = gui::PresetSource::Saved::Done;
    gui::PresetSource::Saved renameResult = gui::PresetSource::Saved::Done;
    std::string errorMessage;
    std::string validateResult;
    int loadCalls = 0;
    int saveCalls = 0;
    int renameCalls = 0;
    int removeCalls = 0;
    std::size_t lastLoadedIndex = 0;
    std::string lastSavedName;
    bool lastSaveReplace = false;
    std::string lastRenamedTo;

    bool info(gui::PresetInfo& out) const override
    {
        if (! infoOk)
            return false;
        out = currentInfo;
        return true;
    }

    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override
    {
        if (! listOk)
            return false;
        out = listItems;
        token = nextToken;
        return true;
    }

    std::string validateName(std::string_view utf8) const override
    {
        if (! validateResult.empty())
            return validateResult;
        return utf8.empty() ? "Name required" : "";
    }

    Saved save(std::uint64_t, const std::string& name, bool replace, std::string& message) override
    {
        ++saveCalls;
        lastSavedName = name;
        lastSaveReplace = replace;
        if (saveResult == Saved::Done)
        {
            bool found = false;
            for (auto& it : listItems)
            {
                if (it.kind == gui::PresetKind::User && it.name == name)
                {
                    it.current = true;
                    found = true;
                }
                else
                {
                    it.current = false;
                }
            }
            if (! found)
                listItems.insert(listItems.begin(), {name, gui::PresetKind::User, true});
            currentInfo.name = name;
            currentInfo.origin = gui::PresetKind::User;
            currentInfo.modified = false;
        }
        else
        {
            message = errorMessage;
        }
        return saveResult;
    }

    bool load(std::uint64_t, std::size_t index, std::string& message) override
    {
        ++loadCalls;
        lastLoadedIndex = index;
        if (! loadOk || index >= listItems.size())
        {
            message = errorMessage;
            return false;
        }
        for (std::size_t i = 0; i < listItems.size(); ++i)
            listItems[i].current = (i == index);
        currentInfo.name = listItems[index].name;
        currentInfo.origin = listItems[index].kind;
        currentInfo.modified = false;
        return true;
    }

    bool remove(std::uint64_t, std::size_t index, std::string& message) override
    {
        ++removeCalls;
        if (! removeOk || index >= listItems.size())
        {
            message = errorMessage;
            return false;
        }
        listItems.erase(listItems.begin() + static_cast<std::ptrdiff_t>(index));
        return true;
    }

    Saved rename(std::uint64_t, std::size_t index, const std::string& to, std::string& message) override
    {
        ++renameCalls;
        lastRenamedTo = to;
        if (renameResult == Saved::Done && index < listItems.size())
        {
            listItems[index].name = to;
            if (listItems[index].current)
                currentInfo.name = to;
        }
        else
        {
            message = errorMessage;
        }
        return renameResult;
    }
};
} // namespace

// =====================================================================================================================
// Group 1: SceneManager (Input, Screen, Render, Internal, Columns)
// =====================================================================================================================

TEST_CASE("COV3 SceneManager: all three tabs build/draw via headless Shell, rail callbacks, and columns",
          "[gui][cov3][scenemanager]")
{
    ShellSceneRig rig;
    REQUIRE(rig.shell->current().id == "sceneManager");
    REQUIRE(rig.shell->body() != nullptr);

    // Tab 0 (PATTERN): scene.bpm > 0 and pendingHere across project.patternQuantize = 0, 1, 2.
    rig.values.set("scene.bpm", sm::sceneScope(0), 128.5f);
    rig.fixture.view.pendingScene = 0;
    rig.fixture.view.pendingPattern = 0;
    rig.shell->state().tracks[0].loopGlyph = "\xE2\x9F\xB2";
    rig.shell->state().tracks[0].hasContent = true;

    for (int q = 0; q < 3; ++q)
    {
        rig.values.set("project.patternQuantize", 0, static_cast<float>(q));
        rig.frame(100.0);
        CHECK(hasDrawText(rig.dl, "128.5"));
        CHECK(hasDrawText(rig.dl, "SCENE"));
        CHECK(hasDrawTextContaining(rig.dl, "Intro"));
        if (q == 0)
            CHECK(hasDrawTextContaining(rig.dl, "next step"));
        else if (q == 1)
            CHECK(hasDrawTextContaining(rig.dl, "next bar"));
        else
            CHECK(hasDrawTextContaining(rig.dl, "end of the pattern"));
    }

    // scene.bpm == 0 shows "---", and pendingScene == -1 falls back to state_->scene - 1.
    rig.values.set("scene.bpm", sm::sceneScope(0), 0.0f);
    rig.fixture.view.pendingScene = -1;
    rig.fixture.view.pendingPattern = 1;
    rig.frame(250.0);
    CHECK(hasDrawText(rig.dl, "---"));
    CHECK(rig.shell->body()->dirty(rig.now));

    // Switch to tab 1 (SEQ.) via rail item tap (railItem 1).
    const auto rail1 = sm::kTab(1);
    rig.shell->dispatch(makeTouch(gui::touch::kDown, rail1.x + 20.0f, rail1.y + 20.0f), rig.now);
    rig.shell->dispatch(makeTouch(gui::touch::kUp, rail1.x + 20.0f, rail1.y + 20.0f), rig.now);
    rig.shell->state().selectedTrack = 2;
    rig.values.set("sceneManager.seq.trackMode", 0, 0.0f);
    rig.values.set("sceneManager.seq.pattern", 0, 1.0f); // 32 steps = 2 bars (dimmed bars 2..3)
    rig.frame(50.0);
    CHECK(hasDrawTextContaining(rig.dl, "PATTERN 02"));
    CHECK(rig.values.get("sceneManager.seq.track", 0) == Catch::Approx(1.0f));

    // Repeat frame (overviewKey_ cache hit), then bump revision + switch to ALL tracks + 64-step loop glyph.
    rig.frame(50.0);
    rig.values.set("sceneManager.seq.trackMode", 0, 1.0f);
    rig.values.set("sceneManager.seq.pattern", 0, 0.0f);
    rig.fixture.view.revision = 2;
    rig.frame(50.0);
    CHECK(hasDrawTextContaining(rig.dl, "PATTERN 01"));

    // Switch to tab 2 (TRACK) via rail item tap.
    const auto rail2 = sm::kTab(2);
    rig.shell->dispatch(makeTouch(gui::touch::kDown, rail2.x + 20.0f, rail2.y + 20.0f), rig.now);
    rig.shell->dispatch(makeTouch(gui::touch::kUp, rail2.x + 20.0f, rail2.y + 20.0f), rig.now);
    rig.frame(50.0);
    CHECK(hasDrawText(rig.dl, "TRACK"));
    CHECK(hasDrawText(rig.dl, "INCLUDE"));
    CHECK(hasDrawText(rig.dl, "SEQUENCE"));

    // Direct rail owner checks via FakeScreenHost (including out-of-range clamp and railFocusEnter / railDraw).
    FakeScreenHost host;
    SceneViewFixture fx;
    host.viewPtr = &fx.view;
    sm::SceneManagerBody body({{}, {}, &host});
    auto* railOwner = static_cast<gui::RailOwner*>(&body);
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 120.0);
    gui::DrawList rdl;
    gui::RailItemState rst{};
    rst.focused = true;
    CHECK(railOwner->railDraw(0, sm::kTabs[0], rst, rdl, ctx));
    CHECK(railOwner->railDraw(1, sm::kTabs[1], {}, rdl, ctx));
    CHECK(railOwner->railFocusEnter(1));
    CHECK(railOwner->railActivate(-3, sm::kTabs[0], -1.0f, -1.0f));
    CHECK(host.uiState.sessionMemory.sceneManager.tab == 0);
    CHECK(railOwner->railActivate(9, sm::kTabs[2], -1.0f, -1.0f));
    CHECK(host.uiState.sessionMemory.sceneManager.tab == 2);

    // SceneManagerColumns lookup & formatters.
    CHECK(gui::screens::sceneManagerColumn("unknown.key") == nullptr);
    const auto* nameCol = gui::screens::sceneManagerColumn("scene.name");
    REQUIRE(nameCol != nullptr);
    char buf[32]{};
    nameCol->format(nameCol->ctx, 0.0f, buf, static_cast<int>(sizeof buf));
    CHECK(std::string_view(buf) == "---");

    const auto* barCol = gui::screens::sceneManagerColumn("sceneManager.seq.barLength");
    REQUIRE(barCol != nullptr);
    barCol->format(barCol->ctx, 1.0f, buf, static_cast<int>(sizeof buf));
    CHECK(std::string_view(buf) == "2 Bars");
    barCol->format(barCol->ctx, -1.0f, buf, static_cast<int>(sizeof buf));
    CHECK(std::string_view(buf).empty());
    barCol->format(barCol->ctx, 99.0f, buf, static_cast<int>(sizeof buf));
    CHECK(std::string_view(buf).empty());
}

TEST_CASE("COV3 SceneManager: Selector turn (with/without shift), SelectorPush enter/commit, queued cancel",
          "[gui][cov3][scenemanager][input]")
{
    FakeScreenHost host;
    SceneViewFixture fx;
    host.viewPtr = &fx.view;
    host.uiState.scene = 1;
    host.uiState.pattern = 1;
    sm::SceneManagerBody body({{}, {}, &host});
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);

    // Tab 0 level 0: Selector turn clamps [1, 16].
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 5}, ctx));
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 50}, ctx));
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, -13}, ctx)); // scene 3
    // Enter level 1 (focusScene_ 3 != state_->scene 1 -> focusPattern_ = 1).
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    // Turn pattern level 1 clamps [1, 16].
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, -5}, ctx));
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 3}, ctx)); // pattern 4
    // Commit immediately (stopped, queueHandled == false).
    host.commands.clear();
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "scene.queue");
    CHECK(host.commands[0].a == 2);
    CHECK(host.commands[0].b == 3);
    CHECK(host.uiState.scene == 3);
    CHECK(host.uiState.pattern == 4);
    CHECK_FALSE(body.dirty(100.0));

    // Playing + queueHandled == true -> sets pending_; committing current scene/pattern cancels pending_.
    host.uiState.playing = true;
    fx.view.queueHandled = true;
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 1}, ctx)); // pattern 5
    host.commands.clear();
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    CHECK(body.dirty(100.0));
    CHECK(host.commands[0].a == 2);
    CHECK(host.commands[0].b == 4);

    // Selecting current (3, 4) again cancels pending_.
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, -1}, ctx)); // pattern 4
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    CHECK_FALSE(body.dirty(100.0));

    // Local pending clears during build/sync when state_ catches up.
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 1}, ctx)); // pattern 5
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    REQUIRE(body.dirty(100.0));
    host.uiState.scene = 3;
    host.uiState.pattern = 5;
    gui::DrawList dl;
    body.build(dl, ctx);
    CHECK_FALSE(body.dirty(100.0));

    // SHIFT + Selector turn switches tabs [0, 2].
    host.uiState.shift = true;
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
    CHECK(host.uiState.sessionMemory.sceneManager.tab == 1);
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
    CHECK(host.uiState.sessionMemory.sceneManager.tab == 2);
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
    CHECK(host.uiState.sessionMemory.sceneManager.tab == 2);
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, -1}, ctx));
    CHECK(host.uiState.sessionMemory.sceneManager.tab == 1);
    host.uiState.shift = false;

    // Tab 1 turn moves seqStartBar_ clamped to [0, 3] (and SelectorPush returns true without queuing).
    host.params.set("sceneManager.seq.scene", 0, 0.0f);
    host.params.set("sceneManager.seq.pattern", 0, 0.0f);
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 10}, ctx));
    host.commands.clear();
    CHECK(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "steps.copy");
    CHECK((host.commands[0].c >> 8) == 48); // bar 3 * 16 steps
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    CHECK(host.commands.size() == 1);

    // Tab 2 turn changes focusScene_ clamped to [1, 16]; SelectorPush consumes safely.
    host.uiState.shift = true;
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
    host.uiState.shift = false;
    REQUIRE(host.uiState.sessionMemory.sceneManager.tab == 2);
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, -50}, ctx));
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 50}, ctx));
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
}

TEST_CASE("COV3 SceneManager: ExtCopy/ExtPaste/ExtClear enabled vs disabled P1 regression and pad press",
          "[gui][cov3][scenemanager][p1]")
{
    FakeScreenHost host;
    SceneViewFixture fx;
    host.viewPtr = &fx.view;
    host.uiState.scene = 1;
    host.uiState.pattern = 1;
    sm::SceneManagerBody body({{}, {}, &host});
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);

    // Unhandled control event returns false.
    CHECK_FALSE(body.handle({Kind::Turn, hal::Control::Knob1, 1}, ctx));

    // P1 regression: Tab 0 level 0 — empty clipboard -> ExtPaste MUST return false and post NO command.
    host.commands.clear();
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.empty());

    // ExtCopy scene 1 -> ExtPaste scene 1 (shift+paste on SAME scene does paste, NOT swap).
    CHECK(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "scene.copy");
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.back().id == "scene.paste");
    host.uiState.shift = true;
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.back().id == "scene.paste");
    // Move to scene 2 -> shift+paste swaps.
    host.uiState.shift = false;
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
    host.uiState.shift = true;
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.back().id == "scene.swap");
    host.uiState.shift = false;

    // Enter Tab 0 level 1 (pattern): Scene clipboard is wrong kind -> ExtPaste disabled (false, no command).
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    host.commands.clear();
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.empty());

    CHECK(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    CHECK(host.commands.back().id == "pattern.copy");
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.back().id == "pattern.paste");
    host.uiState.shift = true;
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.back().id == "pattern.swap");
    host.uiState.shift = false;

    // Tab 1 (SEQ.): Pattern clipboard is wrong kind -> ExtPaste disabled (false, no command).
    static_cast<gui::RailOwner*>(&body)->railActivate(1, sm::kTabs[1], -1.0f, -1.0f);
    host.commands.clear();
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.empty());

    // seqAll = false, copy/paste/delete 1 bar.
    host.params.set("sceneManager.seq.trackMode", 0, 0.0f);
    host.params.set("sceneManager.seq.barLength", 0, 0.0f);
    CHECK(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    CHECK(host.commands.back().id == "steps.copy");
    CHECK(host.commands.back().b == 0);
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.back().id == "steps.paste");
    CHECK(body.handle({Kind::Press, hal::Control::ExtClear, 1}, ctx));
    CHECK(host.commands.back().id == "steps.delete");

    // seqAll = true, multi-bar (plural "bars" toast).
    host.params.set("sceneManager.seq.trackMode", 0, 1.0f);
    host.params.set("sceneManager.seq.barLength", 0, 1.0f);
    CHECK(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    CHECK(host.commands.back().b == -1);
    CHECK(host.toasts.back() == "2 bars copied");
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.back().b == -1);
    CHECK(body.handle({Kind::Press, hal::Control::ExtClear, 1}, ctx));
    CHECK(host.commands.back().b == -1);

    // Tab 2 (TRACK) with chosenTrack_ == 0: ALL three disabled (return false, NO command).
    static_cast<gui::RailOwner*>(&body)->railActivate(2, sm::kTabs[2], -1.0f, -1.0f);
    host.commands.clear();
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::ExtClear, 1}, ctx));
    CHECK(host.commands.empty());

    // Pad press on tab 2 selects chosenTrack_ and returns false (shell also selects it).
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::Pad5, 100}, ctx));
    // Sequence clipboard is wrong kind for track -> ExtPaste still false, no command.
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.empty());

    // ExtCopy track 5 copy (UiSessionMemory::SceneManager::includeSequence defaults to true).
    CHECK(host.uiState.sessionMemory.sceneManager.includeSequence);
    CHECK(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    CHECK(host.commands.back().id == "track.copy");
    CHECK(host.commands.back().b == 4);
    CHECK(host.commands.back().c == 1);
    CHECK(host.toasts.back() == "Track 5 copied (with sequence)");
    host.uiState.sessionMemory.sceneManager.includeSequence = false;
    CHECK(body.handle({Kind::Press, hal::Control::ExtCopy, 1}, ctx));
    CHECK(host.commands.back().c == 0);
    CHECK(host.toasts.back() == "Track 5 copied");

    // Track 5 has no content -> ExtPaste executes immediately without confirm popup.
    host.messages.clear();
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.messages.empty());
    CHECK(host.commands.back().id == "track.paste");
    CHECK(host.commands.back().b == 4);
    CHECK(host.commands.back().c == 0);

    // Move back to scene 1 and select track 1 (has triggers in fixture) -> ExtPaste opens PASTE TRACK confirm.
    CHECK(body.handle({Kind::Turn, hal::Control::Selector, -1}, ctx));
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::Pad1, 100}, ctx));
    host.messages.clear();
    host.commands.clear();
    CHECK(body.handle({Kind::Press, hal::Control::ExtPaste, 1}, ctx));
    CHECK(host.commands.empty());
    REQUIRE(host.messages.size() == 1);
    CHECK(host.messages[0].title == "PASTE TRACK");
    host.messages[0].onResult(0);
    CHECK(host.commands.empty());
    host.messages[0].onResult(1);
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "track.paste");
    CHECK(host.commands[0].b == 0);
}

TEST_CASE("COV3 SceneManager: Touch buttons, pattern keys, ruler OOB [0,3] clamp regression, track cells",
          "[gui][cov3][scenemanager][touch]")
{
    FakeScreenHost host;
    SceneViewFixture fx;
    host.viewPtr = &fx.view;
    host.uiState.scene = 1;
    host.uiState.pattern = 1;
    sm::SceneManagerBody body({{}, {}, &host});
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);

    auto tapRect = [&](gui::RectF r)
    {
        const float cx = r.x + r.w * 0.5f;
        const float cy = r.y + r.h * 0.5f;
        CHECK(body.handle(makeTouch(gui::touch::kDown, cx, cy), ctx));
        CHECK(body.handle(makeTouch(gui::touch::kDrag, cx + 2.0f, cy), ctx));
        CHECK(body.handle(makeTouch(gui::touch::kUp, cx + 2.0f, cy), ctx));
    };

    // Tab 0 buttons: paste disabled (no cmd), copy enabled, paste enabled, delete opens confirm.
    host.commands.clear();
    tapRect(sm::kPaste);
    CHECK(host.commands.empty());
    tapRect(sm::kCopy);
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "scene.copy");
    tapRect(sm::kPaste);
    CHECK(host.commands.back().id == "scene.paste");
    tapRect(sm::kDelete);
    REQUIRE(host.messages.size() == 1);
    CHECK(host.messages[0].title == "DELETE SCENE");

    // kSlot4 opens SceneBpmPopup; kSlot5 opens FILE list.
    tapRect(sm::kSlot4);
    REQUIRE(host.popups.size() == 1);
    tapRect(sm::kSlot5);
    REQUIRE(host.lists.size() == 1);
    CHECK(host.lists[0].title == "FILE");
    CHECK(host.lists[0].items.size() == 2);
    CHECK_FALSE(host.lists[0].items[0].enabled);

    // Pattern key taps: tap unfocused scene 2 -> focus; tap again -> enter level 1; tap pat 3 twice -> commit.
    tapRect(sm::patternKey(0, 2));
    tapRect(sm::patternKey(0, 2));
    tapRect(sm::patternKey(1, 3));
    host.commands.clear();
    tapRect(sm::patternKey(1, 3));
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "scene.queue");
    CHECK(host.commands[0].a == 1);
    CHECK(host.commands[0].b == 2);

    // Empty space tap returns true without posting.
    CHECK(body.handle(makeTouch(gui::touch::kDown, 1270.0f, 130.0f), ctx));

    // Tab 1 (SEQ.): ruler taps + out-of-bounds x regression + overview drag clamped [0, 3].
    static_cast<gui::RailOwner*>(&body)->railActivate(1, sm::kTabs[1], -1.0f, -1.0f);
    host.params.set("sceneManager.seq.scene", 0, 0.0f);
    host.params.set("sceneManager.seq.pattern", 0, 0.0f);

    // Tap ruler bar 2 -> start bar 2 (firstStep 32).
    CHECK(body.handle(makeTouch(gui::touch::kDown, sm::kGx + 490.0f, 190.0f), ctx));
    host.commands.clear();
    tapRect(sm::kCopy);
    CHECK((host.commands.back().c >> 8) == 32);

    // Out-of-bounds ruler taps (negative, left of grid, right edge, far right) leave bar unchanged at 2.
    for (float badX : {-100.0f, sm::kGx - 1.0f, sm::kGx + 960.0f, 1600.0f})
    {
        CHECK(body.handle(makeTouch(gui::touch::kDown, badX, 190.0f), ctx));
        tapRect(sm::kCopy);
        CHECK((host.commands.back().c >> 8) == 32);
    }

    // Valid bar 0 and bar 3 ruler taps.
    CHECK(body.handle(makeTouch(gui::touch::kDown, sm::kGx + 10.0f, 190.0f), ctx));
    tapRect(sm::kCopy);
    CHECK((host.commands.back().c >> 8) == 0);
    CHECK(body.handle(makeTouch(gui::touch::kDown, sm::kGx + 730.0f, 190.0f), ctx));
    tapRect(sm::kCopy);
    CHECK((host.commands.back().c >> 8) == 48);

    // Overview drag with out-of-bounds x strictly clamped to [0, 3].
    CHECK(body.handle(makeTouch(gui::touch::kDown, sm::kGx + 250.0f, sm::kRowY0 + 10.0f), ctx));
    CHECK(body.handle(makeTouch(gui::touch::kDrag, -200.0f, sm::kRowY0 + 10.0f), ctx));
    CHECK(body.handle(makeTouch(gui::touch::kUp, -200.0f, sm::kRowY0 + 10.0f), ctx));
    tapRect(sm::kCopy);
    CHECK((host.commands.back().c >> 8) == 0);

    CHECK(body.handle(makeTouch(gui::touch::kDown, sm::kGx + 250.0f, sm::kRowY0 + 10.0f), ctx));
    CHECK(body.handle(makeTouch(gui::touch::kDrag, 2000.0f, sm::kRowY0 + 10.0f), ctx));
    CHECK(body.handle(makeTouch(gui::touch::kUp, 2000.0f, sm::kRowY0 + 10.0f), ctx));
    tapRect(sm::kCopy);
    CHECK((host.commands.back().c >> 8) == 48);

    // Drag after release does not change start bar.
    CHECK(body.handle(makeTouch(gui::touch::kDrag, sm::kGx + 250.0f, sm::kRowY0 + 10.0f), ctx));
    tapRect(sm::kCopy);
    CHECK((host.commands.back().c >> 8) == 48);

    // Track number column tap selects track 4 (0-based 3).
    CHECK(body.handle(makeTouch(gui::touch::kDown, 248.0f, sm::kRowY0 + 3.0f * sm::kRowH + 4.0f), ctx));
    CHECK(host.params.get("sceneManager.seq.track", 0) == Catch::Approx(3.0f));

    // Tab 2 (TRACK): includeSequence toggle, scene key tap, track cell select/deselect, button taps.
    static_cast<gui::RailOwner*>(&body)->railActivate(2, sm::kTabs[2], -1.0f, -1.0f);
    CHECK(host.uiState.sessionMemory.sceneManager.includeSequence);
    tapRect(sm::kSlot5);
    CHECK_FALSE(host.uiState.sessionMemory.sceneManager.includeSequence);
    tapRect(sm::trackTabScene(4));
    tapRect(sm::trackCell(6));
    host.commands.clear();
    tapRect(sm::kCopy);
    CHECK(host.commands.back().id == "track.copy");
    CHECK(host.commands.back().a == 3);
    CHECK(host.commands.back().b == 5);
    CHECK(host.commands.back().c == 0);
    tapRect(sm::kSlot5);
    CHECK(host.uiState.sessionMemory.sceneManager.includeSequence);
    tapRect(sm::kCopy);
    CHECK(host.commands.back().c == 1);
    tapRect(sm::kDelete);
    CHECK(host.messages.back().title == "DELETE TRACK");
    // Tapping same track cell deselects it (0) -> copy button disabled.
    tapRect(sm::trackCell(6));
    host.commands.clear();
    tapRect(sm::kCopy);
    CHECK(host.commands.empty());
}

TEST_CASE("COV3 SceneManager: confirm popups, stripColumn/stripTurn, askName dialog, SceneBpmPopup",
          "[gui][cov3][scenemanager][popup]")
{
    FakeScreenHost host;
    SceneViewFixture fx;
    host.viewPtr = &fx.view;
    host.uiState.scene = 1;
    host.uiState.pattern = 1;
    host.uiState.playing = false;
    sm::SceneManagerBody body({{}, {}, &host});
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);

    // Tab 0 level 0 delete confirm: button 0 cancels, button 1 runs scene.delete.
    CHECK(body.handle({Kind::Press, hal::Control::ExtClear, 1}, ctx));
    REQUIRE(host.messages.size() == 1);
    host.commands.clear();
    host.messages[0].onResult(0);
    CHECK(host.commands.empty());
    host.messages[0].onResult(1);
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "scene.delete");

    // Tab 0 level 1 delete: NOT playing -> immediate pattern.delete (no confirm).
    CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    host.messages.clear();
    host.commands.clear();
    CHECK(body.handle({Kind::Press, hal::Control::ExtClear, 1}, ctx));
    CHECK(host.messages.empty());
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "pattern.delete");

    // Tab 0 level 1 delete: playing current scene & pattern -> asks confirm.
    host.uiState.playing = true;
    host.commands.clear();
    CHECK(body.handle({Kind::Press, hal::Control::ExtClear, 1}, ctx));
    REQUIRE(host.messages.size() == 1);
    CHECK(host.messages[0].title == "DELETE PATTERN");
    host.messages[0].onResult(0);
    CHECK(host.commands.empty());
    host.messages[0].onResult(1);
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "pattern.delete");

    // Tab 2 delete confirm: button 0 vs 1.
    static_cast<gui::RailOwner*>(&body)->railActivate(2, sm::kTabs[2], -1.0f, -1.0f);
    CHECK_FALSE(body.handle({Kind::Press, hal::Control::Pad2, 100}, ctx));
    host.messages.clear();
    host.commands.clear();
    CHECK(body.handle({Kind::Press, hal::Control::ExtClear, 1}, ctx));
    REQUIRE(host.messages.size() == 1);
    host.messages[0].onResult(0);
    CHECK(host.commands.empty());
    host.messages[0].onResult(1);
    REQUIRE(host.commands.size() == 1);
    CHECK(host.commands[0].id == "track.delete");

    // StripOwner on Tab 0: name column & colour column.
    static_cast<gui::RailOwner*>(&body)->railActivate(0, sm::kTabs[0], -1.0f, -1.0f);
    auto* strip = static_cast<gui::StripOwner*>(&body);
    gui::ParamColumnModel colModel{};
    colModel.spec = nullptr;
    strip->stripColumn(sm::kNameColumn, colModel); // null spec safe
    colModel.spec = host.params.spec("scene.name");
    REQUIRE(colModel.spec != nullptr);
    strip->stripColumn(sm::kNameColumn, colModel);
    CHECK(colModel.valueText == "Intro");
    colModel.spec = host.params.spec("scene.colour");
    REQUIRE(colModel.spec != nullptr);
    strip->stripColumn(sm::kColourColumn, colModel);
    CHECK(colModel.stepped);
    CHECK(colModel.valueText == "#01");

    // stripTurn on non-name/colour returns false.
    CHECK_FALSE(strip->stripTurn(0, *colModel.spec, 1, false));
    // stripTurn on colour clamps [0, 15].
    CHECK(strip->stripTurn(sm::kColourColumn, *colModel.spec, -5, false));
    CHECK(host.params.get("scene.colour", sm::sceneScope(0)) == Catch::Approx(0.0f));
    CHECK(strip->stripTurn(sm::kColourColumn, *colModel.spec, 99, false));
    CHECK(host.params.get("scene.colour", sm::sceneScope(0)) == Catch::Approx(15.0f));
    // stripTurn on name opens SCENE NAME dialog.
    CHECK(strip->stripTurn(sm::kNameColumn, *colModel.spec, 1, false));
    REQUIRE(host.dialogs.size() == 1);
    CHECK(host.dialogs[0].validate(std::string(33, 'A')) == "At most 32 characters");
    CHECK(host.dialogs[0].validate("Verse").empty());
    host.dialogs[0].onResult(0, "Ignored");
    CHECK(fx.renamedScene == -1);
    host.dialogs[0].onResult(1, "Verse");
    CHECK(fx.renamedScene == 0);
    CHECK(fx.renamedText == "Verse");

    // stripColumn/stripTurn on Tab 1 return early / false.
    static_cast<gui::RailOwner*>(&body)->railActivate(1, sm::kTabs[1], -1.0f, -1.0f);
    strip->stripColumn(sm::kNameColumn, colModel);
    CHECK_FALSE(strip->stripTurn(sm::kNameColumn, *colModel.spec, 1, false));

    // SceneBpmPopup direct tests: nullopt + value, coarse/fine turn, stepper, drag, buttons, push, back, X.
    std::optional<double> committed;
    int commitCount = 0;
    sm::SceneBpmPopup popup(std::nullopt, 120.0,
                            [&](std::optional<double> v)
                            {
                                committed = v;
                                ++commitCount;
                            });
    popup.state = &host.uiState;
    gui::DrawList dl;
    popup.build(dl, ctx);
    CHECK(hasDrawText(dl, "---"));

    // Non-touch, non-selector event returns false.
    CHECK_FALSE(popup.handle({Kind::Press, hal::Control::Play, 1}, ctx));

    // Coarse turn from nullopt uses current_ (120.0) -> 121.0; fine turn -> 121.1.
    CHECK(popup.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
    REQUIRE(popup.value().has_value());
    CHECK(*popup.value() == Catch::Approx(121.0));
    host.uiState.shift = true;
    CHECK(popup.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
    CHECK(*popup.value() == Catch::Approx(121.1));
    host.uiState.shift = false;

    // Build with value present.
    dl.clear();
    popup.build(dl, ctx);
    CHECK(hasDrawText(dl, "121.1"));

    // Clamp bounds [20.0, 300.0].
    CHECK(popup.handle({Kind::Turn, hal::Control::Selector, -500}, ctx));
    CHECK(*popup.value() == Catch::Approx(20.0));
    CHECK(popup.handle({Kind::Turn, hal::Control::Selector, 500}, ctx));
    CHECK(*popup.value() == Catch::Approx(300.0));

    // Touch stepper + / - halves and vertical drag.
    const auto pb = popup.bounds();
    const float fieldRight = pb.x + pb.w - 24.0f - 10.0f;
    const float fieldTop = pb.y + 72.0f;
    CHECK(popup.handle(makeTouch(gui::touch::kDown, fieldRight, fieldTop + 120.0f), ctx)); // -1 -> 299
    CHECK(*popup.value() == Catch::Approx(299.0));
    CHECK(popup.handle(makeTouch(gui::touch::kUp, fieldRight, fieldTop + 120.0f), ctx));
    CHECK(popup.handle(makeTouch(gui::touch::kDown, fieldRight, fieldTop + 20.0f), ctx)); // +1 -> 300
    CHECK(*popup.value() == Catch::Approx(300.0));
    CHECK(popup.handle(makeTouch(gui::touch::kDrag, fieldRight, fieldTop + 60.0f), ctx));
    CHECK(*popup.value() < 300.0);
    CHECK(popup.handle(makeTouch(gui::touch::kUp, fieldRight, fieldTop + 60.0f), ctx));
    CHECK(popup.handle(makeTouch(99, fieldRight, fieldTop + 20.0f), ctx)); // non-kDown returns true

    // Tap outside ignored (modal).
    CHECK(popup.handle(makeTouch(gui::touch::kDown, 10.0f, 10.0f), ctx));
    CHECK_FALSE(popup.closed);

    // Buttons: OFF (0), USE CURRENT (1), CANCEL (2), OK (3).
    const float bw = (pb.w - 48.0f - 24.0f) / 4.0f;
    const float by = pb.y + pb.h - 48.0f;
    CHECK(popup.handle(makeTouch(gui::touch::kDown, pb.x + 24.0f + bw * 0.5f, by), ctx));
    CHECK_FALSE(popup.value().has_value());
    CHECK(popup.handle(makeTouch(gui::touch::kDown, pb.x + 24.0f + (bw + 8.0f) + bw * 0.5f, by), ctx));
    REQUIRE(popup.value().has_value());
    CHECK(*popup.value() == Catch::Approx(120.0));
    CHECK(popup.handle(makeTouch(gui::touch::kDown, pb.x + 24.0f + 3.0f * (bw + 8.0f) + bw * 0.5f, by), ctx));
    CHECK(popup.closed);
    CHECK(commitCount == 1);
    REQUIRE(committed.has_value());
    CHECK(*committed == Catch::Approx(120.0));

    // CANCEL button, Back key, X tap, SelectorPush (also exercises state == nullptr).
    sm::SceneBpmPopup pCancel(110.0, 120.0, [&](std::optional<double>) { ++commitCount; });
    CHECK(pCancel.handle(makeTouch(gui::touch::kDown, pb.x + 24.0f + 2.0f * (bw + 8.0f) + bw * 0.5f, by), ctx));
    CHECK(pCancel.closed);
    CHECK(commitCount == 1);

    sm::SceneBpmPopup pBack(110.0, 120.0, [&](std::optional<double>) { ++commitCount; });
    CHECK(pBack.handle({Kind::Press, hal::Control::Back, 1}, ctx));
    CHECK(pBack.closed);
    CHECK(commitCount == 1);

    sm::SceneBpmPopup pCloseX(110.0, 120.0, [&](std::optional<double>) { ++commitCount; });
    CHECK(pCloseX.handle(makeTouch(gui::touch::kDown, pb.x + pb.w - 16.0f, pb.y + 16.0f), ctx));
    CHECK(pCloseX.closed);
    CHECK(commitCount == 1);

    sm::SceneBpmPopup pPush(140.0, 120.0,
                            [&](std::optional<double> v)
                            {
                                committed = v;
                                ++commitCount;
                            });
    CHECK(pPush.handle({Kind::Turn, hal::Control::Selector, 1}, ctx)); // coarse with state == nullptr -> 141.0
    CHECK(pPush.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    CHECK(pPush.closed);
    CHECK(commitCount == 2);
    CHECK(*committed == Catch::Approx(141.0));

    // Via kSlot4 callback writing scene.bpm (set to 125.0, then OFF clears to 0.0f).
    static_cast<gui::RailOwner*>(&body)->railActivate(0, sm::kTabs[0], -1.0f, -1.0f);
    host.params.set("project.tempo", 0, 120.0f);
    host.popups.clear();
    CHECK(body.handle(makeTouch(gui::touch::kDown, sm::kSlot4.x + 40.0f, sm::kSlot4.y + 40.0f), ctx));
    REQUIRE(host.popups.size() == 1);
    CHECK(host.popups[0]->handle({Kind::Turn, hal::Control::Selector, 5}, ctx));
    CHECK(host.popups[0]->handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    CHECK(host.params.get("scene.bpm", sm::sceneScope(0)) == Catch::Approx(125.0f));

    host.popups.clear();
    CHECK(body.handle(makeTouch(gui::touch::kDown, sm::kSlot4.x + 40.0f, sm::kSlot4.y + 40.0f), ctx));
    REQUIRE(host.popups.size() == 1);
    CHECK(host.popups[0]->handle(makeTouch(gui::touch::kDown, pb.x + 24.0f + bw * 0.5f, by), ctx)); // OFF
    CHECK(host.popups[0]->handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
    CHECK(host.params.get("scene.bpm", sm::sceneScope(0)) == Catch::Approx(0.0f));
}

TEST_CASE("COV3 SceneManager: null-state, null-view, and missing-spec defensive paths",
          "[gui][cov3][scenemanager][defensive]")
{
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);

    // Both shell_ and state_ null.
    {
        gui::ScreenRegistry screens;
        gui::BodyRegistry bodies;
        gui::screens::registerSceneManager(screens, bodies);
        auto factory = bodies.find("SceneManager");
        REQUIRE(factory != nullptr);
        const auto* spec = screens.find("sceneManager");
        REQUIRE(spec != nullptr);
        auto body = factory(*spec, gui::BodyArgs{{}, {}, nullptr});
        REQUIRE(body != nullptr);
        CHECK(body->bounds().w == Catch::Approx(1248.0f));
        gui::DrawList dl;
        body->build(dl, ctx);
        CHECK(dl.commands().empty());
        CHECK_FALSE(body->dirty(0.0));
        CHECK_FALSE(body->handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
        CHECK_FALSE(body->handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
        CHECK_FALSE(body->handle(makeTouch(gui::touch::kDown, 300.0f, 300.0f), ctx));
        auto* rail = dynamic_cast<gui::RailOwner*>(body.get());
        REQUIRE(rail != nullptr);
        CHECK_FALSE(rail->railActivate(0, sm::kTabs[0], -1.0f, -1.0f));
        CHECK(rail->railDraw(0, sm::kTabs[0], {}, dl, ctx));
        auto* strip = dynamic_cast<gui::StripOwner*>(body.get());
        REQUIRE(strip != nullptr);
        gui::ParamColumnModel col{};
        strip->stripColumn(sm::kNameColumn, col);
        gui::ColumnSpec dummy{};
        CHECK_FALSE(strip->stripTurn(sm::kNameColumn, dummy, 1, false));
    }

    // Valid host, null view, missing ParamSource specs.
    {
        FakeScreenHost host;
        host.viewPtr = nullptr;
        host.params.exposeSpecs = false;
        host.uiState.scene = 1;
        host.uiState.pattern = 1;
        host.uiState.playing = true;
        sm::SceneManagerBody body({{}, {}, &host});
        gui::DrawList dl;
        body.build(dl, ctx);
        CHECK_FALSE(body.dirty(100.0));
        static_cast<gui::RailOwner*>(&body)->railActivate(1, sm::kTabs[1], -1.0f, -1.0f);
        body.build(dl, ctx);
        static_cast<gui::RailOwner*>(&body)->railActivate(2, sm::kTabs[2], -1.0f, -1.0f);
        body.build(dl, ctx);
        static_cast<gui::RailOwner*>(&body)->railActivate(0, sm::kTabs[0], -1.0f, -1.0f);
        CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
        CHECK(body.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
        CHECK_FALSE(body.dirty(100.0));
        gui::ColumnSpec dummy{};
        CHECK(static_cast<gui::StripOwner*>(&body)->stripTurn(sm::kNameColumn, dummy, 1, false));
        REQUIRE(host.dialogs.size() == 1);
        host.dialogs[0].onResult(1, "NoView");
    }
}

// =====================================================================================================================
// Group 2: RingView & TakeStrip
// =====================================================================================================================

TEST_CASE("COV3 RingView: P1 peakAt before update, empty ring, and non-finite ppq", "[gui][cov3][ringview][p1]")
{
    gui::RingView rv;
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);
    gui::DrawList dl;

    // P1 regression: peakAt() before update() (fpc_ <= 0) must return -1.0f.
    CHECK(rv.peakAt(0) == Catch::Approx(-1.0f));
    CHECK(rv.peakAt(1000) == Catch::Approx(-1.0f));
    CHECK(rv.peakAt(-10) == Catch::Approx(-1.0f));

    // Null ring update/build.
    rv.update();
    CHECK(rv.columnsBuilt() == 0);
    rv.build(dl, ctx);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Fill) == 1);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Stroke) == 1);

    // Unallocated ring (capacity == 0).
    base::capture::CaptureRing emptyRing;
    gui::LiveSamplingFeed feed{};
    feed.ring = &emptyRing;
    feed.bpm = 0.0; // falls back to 120.0
    feed.sampleRate = 4000.0;
    rv.setFeed(feed);
    CHECK(rv.framesPerColumn() == Catch::Approx(8.0 * 4.0 * 60.0 / 120.0 * 4000.0 / gui::RingView::kColumns));
    rv.update();
    CHECK(rv.columnsBuilt() == 0);

    // Non-finite ppq (NaN, +inf, -inf): no bar lines emitted, no crash.
    base::capture::CaptureRing ring;
    REQUIRE(ring.allocate(16384));
    std::array<float, 1024> l{};
    std::array<float, 1024> r{};
    l.fill(0.5f);
    r.fill(-0.5f);
    ring.write(l.data(), r.data(), 1024);

    for (double badPpq : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                          -std::numeric_limits<double>::infinity()})
    {
        feed.ring = &ring;
        feed.bpm = 120.0;
        feed.ppq = badPpq;
        feed.playing = true;
        rv.setFeed(feed);
        rv.update();
        dl.clear();
        rv.build(dl, ctx);
        CHECK(hasDrawText(dl, "NOW"));
        CHECK_FALSE(hasDrawText(dl, "-1"));
        CHECK_FALSE(hasDrawText(dl, "+1"));
    }

    // Out-of-range / unwritten peakAt queries return -1.0f.
    CHECK(rv.peakAt(-100) == Catch::Approx(-1.0f));
    CHECK(rv.peakAt(1000000) == Catch::Approx(-1.0f));
}

TEST_CASE("COV3 RingView: live CaptureRing, playing vs frozen, tempo rebuild, wraparound, LiveStates, TakeStrip",
          "[gui][cov3][ringview]")
{
    base::capture::CaptureRing ring;
    REQUIRE(ring.allocate(65536));
    std::array<float, 2048> l{};
    std::array<float, 2048> r{};
    for (std::size_t i = 0; i < l.size(); ++i)
    {
        l[i] = (i % 2 == 0) ? 0.75f : -0.25f;
        r[i] = (i % 2 == 0) ? 0.30f : -0.90f;
    }
    for (int k = 0; k < 3; ++k)
        ring.write(l.data(), r.data(), 2048);

    gui::RingView rv;
    gui::LiveSamplingFeed feed{};
    feed.ring = &ring;
    feed.sampleRate = 4000.0;
    feed.bpm = 120.0;
    feed.ppq = 1.0;
    feed.playing = true;
    feed.state = static_cast<int>(base::capture::LiveState::Idle);
    feed.bars = 0.5f;
    feed.colour = 0xFF3DDC84u;
    rv.setFeed(feed);
    rv.update();
    CHECK(rv.columnsBuilt() > 0);
    CHECK(rv.nowFrame() == 6144);
    CHECK(rv.peakAt(100) == Catch::Approx(0.90f).margin(0.01f));
    CHECK(rv.xOf(6144) == Catch::Approx(304.0f + 675.0f));
    CHECK(rv.xOf(5000) < rv.xOf(6144));
    CHECK(rv.xOf(7000) > rv.xOf(6144));

    // Stopped (playing = false): view freezes even as new frames enter the ring.
    feed.playing = false;
    rv.setFeed(feed);
    ring.write(l.data(), r.data(), 2048);
    rv.update();
    CHECK(rv.columnsBuilt() == 0);
    CHECK(rv.nowFrame() == 6144);

    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);
    gui::DrawList dl;
    rv.build(dl, ctx);
    CHECK(hasDrawText(dl, "STARTS WITH PLAY"));
    CHECK(hasDrawText(dl, "0.5 BAR"));

    // Resume playing + tempo change rebuilds cache; Armed (frac > 0 and frac == 0), bars = 1 and 2.
    feed.playing = true;
    feed.bpm = 150.0;
    feed.state = static_cast<int>(base::capture::LiveState::Armed);
    feed.bars = 1.0f;
    rv.setFeed(feed);
    rv.update();
    CHECK(rv.nowFrame() == 8192);
    CHECK(rv.columnsBuilt() > 0);
    dl.clear();
    rv.build(dl, ctx);
    CHECK(hasDrawTextContaining(dl, "REC IN"));
    CHECK(hasDrawText(dl, "1 BAR"));

    feed.ppq = 4.0;
    feed.bars = 2.0f;
    rv.setFeed(feed);
    dl.clear();
    rv.build(dl, ctx);
    CHECK(hasDrawText(dl, "REC IN 0.0 BAR"));
    CHECK(hasDrawText(dl, "2 BARS"));

    // Recording state with takeStart/takeLength inside written frames.
    feed.state = static_cast<int>(base::capture::LiveState::Recording);
    feed.takeStart = 2000;
    feed.takeLength = 8000;
    rv.setFeed(feed);
    dl.clear();
    rv.build(dl, ctx);
    CHECK(hasDrawTextContaining(dl, "REC "));

    // Looping and LoopPending states draw filled region without dashed outline.
    feed.state = static_cast<int>(base::capture::LiveState::Looping);
    rv.setFeed(feed);
    dl.clear();
    rv.build(dl, ctx);
    CHECK(hasDrawText(dl, "NOW"));

    feed.state = static_cast<int>(base::capture::LiveState::LoopPending);
    rv.setFeed(feed);
    dl.clear();
    rv.build(dl, ctx);
    CHECK(hasDrawText(dl, "NOW"));

    // Wraparound past both ring capacity (65536) and circular column cache (kCache = 512).
    l.fill(1.4f);
    r.fill(-1.4f);
    feed.state = static_cast<int>(base::capture::LiveState::Idle);
    feed.playing = true;
    rv.setFeed(feed);
    for (int k = 0; k < 64; ++k)
    {
        ring.write(l.data(), r.data(), 2048);
        rv.update();
    }
    CHECK(rv.nowFrame() == ring.head());
    CHECK(rv.peakAt(100) == Catch::Approx(-1.0f));
    CHECK(rv.peakAt(ring.head() - 500) == Catch::Approx(1.4f).margin(0.01f));
    dl.clear();
    rv.build(dl, ctx);
    CHECK(hasDrawText(dl, "NOW"));

    // TakeStrip empty and populated.
    dl.clear();
    gui::TakeStrip::draw(dl, ctx, {});
    CHECK(hasDrawText(dl, "LAST TAKE"));
    dl.clear();
    gui::TakeStripModel tsm;
    tsm.hasTake = true;
    tsm.take0 = -0.1;
    tsm.take1 = 1.2;
    tsm.nudge = 0.02;
    tsm.caption = "NUDGE +12 ms";
    tsm.colour = 0xFF3DDC84u;
    gui::TakeStrip::draw(dl, ctx, tsm);
    CHECK(hasDrawText(dl, "NUDGE +12 ms"));
}

// =====================================================================================================================
// Group 3: ModuleCard
// =====================================================================================================================

TEST_CASE("COV3 ModuleCard: connector, states, and every thumbnail variant", "[gui][cov3][modulecard]")
{
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);
    gui::DrawList dl;

    // Connectors 0..4.
    for (int slot = 0; slot < 5; ++slot)
        gui::ModuleCard::connector(dl, ctx, slot);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Fill) == 5);

    // Empty state.
    dl.clear();
    gui::ModuleCardModel empty;
    empty.slot = 0;
    empty.state = gui::ModuleCardModel::State::Empty;
    gui::ModuleCard::draw(dl, ctx, empty);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Fill) > 0);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Text) == 0);

    // Disabled state (suppresses thumb).
    dl.clear();
    gui::ModuleCardModel disabled;
    disabled.slot = 1;
    disabled.title = "PLAYBACK";
    disabled.thumb = gui::ModuleCardModel::Thumb::Keys;
    disabled.state = gui::ModuleCardModel::State::Disabled;
    gui::ModuleCard::draw(dl, ctx, disabled);
    CHECK(hasDrawText(dl, "PLAYBACK"));

    // Wave overview with waveTo > waveFrom, waveTo <= waveFrom, and null wave.
    const std::array<float, 4> mn{-0.5f, -0.8f, -0.2f, -0.4f};
    const std::array<float, 4> mx{0.5f, 0.9f, 0.3f, 0.4f};
    const std::array<gui::WaveOverview::Level, 1> lv{{{mn.data(), mx.data(), 4, 4.0}}};
    gui::WaveOverview wave{lv, 16, nullptr, nullptr, 0};

    gui::ModuleCardModel waveCard;
    waveCard.slot = 2;
    waveCard.title = "WAVE";
    waveCard.thumb = gui::ModuleCardModel::Thumb::Wave;
    waveCard.colour = 0xFFFF7E72u;
    waveCard.wave = &wave;
    waveCard.waveFrom = 0.0;
    waveCard.waveTo = 16.0;
    waveCard.playhead = 0.5f;
    waveCard.state = gui::ModuleCardModel::State::Focused;
    waveCard.locked = true;
    waveCard.bypassable = true;
    dl.clear();
    gui::ModuleCard::draw(dl, ctx, waveCard);
    CHECK(hasDrawText(dl, "WAVE"));
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Stroke) >= 1);

    waveCard.waveTo = 0.0;
    gui::ModuleCard::draw(dl, ctx, waveCard);
    waveCard.wave = nullptr;
    gui::ModuleCard::draw(dl, ctx, waveCard);

    // Envelope thumb.
    gui::ModuleCardModel envCard;
    envCard.slot = 3;
    envCard.title = "AMP";
    envCard.thumb = gui::ModuleCardModel::Thumb::Envelope;
    envCard.colour = 0xFF3DDC84u;
    gui::ModuleCard::draw(dl, ctx, envCard);

    // Effect thumb: empty, "none", real effect ("delay"), and bypassed.
    gui::ModuleCardModel fxCard;
    fxCard.slot = 4;
    fxCard.title = "FX";
    fxCard.thumb = gui::ModuleCardModel::Thumb::Effect;
    fxCard.effect = "";
    gui::ModuleCard::draw(dl, ctx, fxCard);
    fxCard.effect = "none";
    gui::ModuleCard::draw(dl, ctx, fxCard);
    fxCard.effect = "delay";
    fxCard.bypassed = true;
    dl.clear();
    gui::ModuleCard::draw(dl, ctx, fxCard);
    CHECK(hasDrawText(dl, "BYPASS"));

    // LFO, Keys, Port (0 and 2), and None thumbs.
    gui::ModuleCardModel lfoCard;
    lfoCard.slot = 0;
    lfoCard.title = "LFO";
    lfoCard.thumb = gui::ModuleCardModel::Thumb::Lfo;
    lfoCard.colour = 0xFF56B6C2u;
    gui::ModuleCard::draw(dl, ctx, lfoCard);

    gui::ModuleCardModel keysCard;
    keysCard.slot = 1;
    keysCard.title = "KEYS";
    keysCard.thumb = gui::ModuleCardModel::Thumb::Keys;
    gui::ModuleCard::draw(dl, ctx, keysCard);

    gui::ModuleCardModel portCard;
    portCard.slot = 2;
    portCard.title = "MIDI";
    portCard.thumb = gui::ModuleCardModel::Thumb::Port;
    portCard.port = 0;
    gui::ModuleCard::draw(dl, ctx, portCard);
    portCard.port = 2;
    dl.clear();
    gui::ModuleCard::draw(dl, ctx, portCard);
    CHECK(hasDrawText(dl, "2"));

    gui::ModuleCardModel noneCard;
    noneCard.slot = 5;
    noneCard.title = "NONE";
    noneCard.thumb = gui::ModuleCardModel::Thumb::None;
    gui::ModuleCard::draw(dl, ctx, noneCard);
}

// =====================================================================================================================
// Group 4: WaveformEditor
// =====================================================================================================================

TEST_CASE("COV3 WaveformEditor: window math, empty/null buffers, zoom gauge/rail, flags", "[gui][cov3][waveform]")
{
    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);
    gui::DrawList dl;

    gui::WaveformModel empty;
    empty.frames = 0;
    empty.zoomX = 0.5;
    CHECK(gui::WaveformEditor::windowLength(empty) == Catch::Approx(0.0));
    CHECK(gui::WaveformEditor::windowStart(empty) == Catch::Approx(0.0));
    const gui::RectF plot{200.0f, 128.0f, 1004.0f, 360.0f};
    CHECK(gui::WaveformEditor::xOf(empty, plot, 0) == Catch::Approx(plot.x));
    CHECK(gui::WaveformEditor::frameAt(empty, plot, 500.0f) == 0);

    gui::WaveformEditor::drawEditor(dl, ctx, gui::WaveformEditor::kEditor, empty);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Fill) == 1);
    dl.clear();
    gui::WaveformEditor::drawOverview(dl, ctx, gui::WaveformEditor::kOverview, empty);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Text) == 2);

    // Guard branches in drawColumns.
    gui::WaveOverview noLevels{};
    gui::WaveformEditor::drawColumns(dl, noLevels, 0.0, 100.0, 0, 0.0f, 2.0f, 1.0f, 50.0f, 20.0f, 0, 100, 0xFFFFFFFFu);
    gui::WaveformEditor::drawColumns(dl, noLevels, 100.0, 50.0, 10, 0.0f, 2.0f, 1.0f, 50.0f, 20.0f, 0, 100,
                                     0xFFFFFFFFu);
    gui::WaveformEditor::drawColumns(dl, noLevels, 0.0, 100.0, 10, 0.0f, 2.0f, 1.0f, 50.0f, 20.0f, 0, 100, 0xFFFFFFFFu);

    // ZoomGauge (0, partial, >1) and ZoomRail (0 and active).
    dl.clear();
    gui::WaveformEditor::drawZoomGauge(dl, ctx, gui::WaveformEditor::kGaugeX, gui::WaveformEditor::kGaugeY, 0.0f);
    gui::WaveformEditor::drawZoomGauge(dl, ctx, gui::WaveformEditor::kGaugeX, gui::WaveformEditor::kGaugeY, 0.5f);
    gui::WaveformEditor::drawZoomGauge(dl, ctx, gui::WaveformEditor::kGaugeX, gui::WaveformEditor::kGaugeY, 1.5f);
    gui::WaveformEditor::drawZoomRail(dl, ctx, gui::WaveformEditor::kZoomRail, 0.0f, 0.0f);
    gui::WaveformEditor::drawZoomRail(dl, ctx, gui::WaveformEditor::kZoomRail, 0.7f, 1.0f);
    CHECK(hasDrawText(dl, "H"));
    CHECK(hasDrawText(dl, "V"));
    CHECK(hasDrawText(dl, "Z"));

    // Flag helper (solid/outline, left/right).
    gui::WaveformEditor::flag(dl, ctx, 100.0f, 100.0f, "S", 0xFF333333u, 0xFFFFFFFFu, true, false);
    gui::WaveformEditor::flag(dl, ctx, 200.0f, 100.0f, "E", 0xFF333333u, 0xFFFFFFFFu, false, false);
    gui::WaveformEditor::flag(dl, ctx, 300.0f, 100.0f, "L", 0xFF3DDC84u, 0xFF3DDC84u, true, true);
}

TEST_CASE("COV3 WaveformEditor: float/int16 stereo & mono pyramids, fallback, loop, slices, ghosts, cursors",
          "[gui][cov3][waveform]")
{
    constexpr std::int64_t kFrames = 100; // non-multiple of 4 & 16 exercises ragged edges
    std::array<float, static_cast<std::size_t>(kFrames)> fL{};
    std::array<float, static_cast<std::size_t>(kFrames)> fR{};
    std::array<std::int16_t, static_cast<std::size_t>(kFrames)> iL{};
    std::array<std::int16_t, static_cast<std::size_t>(kFrames)> iR{};
    for (std::size_t i = 0; i < static_cast<std::size_t>(kFrames); ++i)
    {
        const float v = std::sin(static_cast<float>(i) * 0.25f);
        fL[i] = v;
        fR[i] = -0.5f * v;
        iL[i] = static_cast<std::int16_t>(v * 20000.0f);
        iR[i] = static_cast<std::int16_t>(-v * 15000.0f);
    }

    auto makeLevels = [&](std::int64_t frames, std::int64_t fpb, std::vector<float>& mn, std::vector<float>& mx)
    {
        const std::int64_t bins = (frames + fpb - 1) / fpb;
        mn.assign(static_cast<std::size_t>(bins), -0.8f);
        mx.assign(static_cast<std::size_t>(bins), 0.8f);
        return bins;
    };
    std::vector<float> mn0, mx0, mn1, mx1;
    const auto b0 = makeLevels(kFrames, 4, mn0, mx0);
    const auto b1 = makeLevels(b0, 4, mn1, mx1);
    const std::array<gui::WaveOverview::Level, 2> pyramidLevels{
        {{mn0.data(), mx0.data(), b0, 4.0}, {mn1.data(), mx1.data(), b1, 16.0}}};

    const float* floatStereo[2] = {fL.data(), fR.data()};
    const float* floatMono[1] = {fL.data()};
    const std::int16_t* intStereo[2] = {iL.data(), iR.data()};
    const std::int16_t* intMono[1] = {iL.data()};

    gui::WaveOverview ovFloatStereo{pyramidLevels, kFrames, floatStereo, nullptr, 2};
    gui::WaveOverview ovFloatMono{pyramidLevels, kFrames, floatMono, nullptr, 1};
    gui::WaveOverview ovIntStereo{pyramidLevels, kFrames, nullptr, intStereo, 2};
    gui::WaveOverview ovIntMono{pyramidLevels, kFrames, nullptr, intMono, 1};
    gui::WaveOverview ovLevelsOnly{pyramidLevels, kFrames, nullptr, nullptr, 0};

    // Malformed pyramid levels (hit pyramidOf early breaks).
    const std::array<gui::WaveOverview::Level, 1> badFpb{{{mn0.data(), mx0.data(), b0, 1.5}}};
    const std::array<gui::WaveOverview::Level, 1> badBins{{{mn0.data(), mx0.data(), b0 + 1, 4.0}}};
    const std::array<gui::WaveOverview::Level, 2> badRatio{
        {{mn0.data(), mx0.data(), b0, 4.0}, {mn1.data(), mx1.data(), b1, 6.0}}};
    gui::WaveOverview ovBad1{badFpb, kFrames, floatStereo, nullptr, 2};
    gui::WaveOverview ovBad2{badBins, kFrames, floatStereo, nullptr, 2};
    gui::WaveOverview ovBad3{badRatio, kFrames, floatStereo, nullptr, 2};

    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);
    gui::DrawList dl;

    gui::WaveformModel m;
    m.frames = kFrames;
    m.start = 10;
    m.loopStart = 30;
    m.end = 90;
    m.play = 45;
    m.loop = true;
    m.reverse = true;
    m.gridSnap = true;
    m.gridCount = 8;
    m.zoomX = 4.0;
    m.zoomY = 1.5;
    m.zoomCentre = 0.5;
    m.colour = 0xFF3DDC84u;
    m.ghostMask = 0x7;
    m.lockGhosts = {5, 35, 85};
    CHECK(gui::WaveformEditor::windowLength(m) == Catch::Approx(25.0));
    CHECK(gui::WaveformEditor::windowStart(m) == Catch::Approx(37.5));

    const std::array<const gui::WaveOverview*, 8> overviews{&ovFloatStereo, &ovFloatMono, &ovIntStereo, &ovIntMono,
                                                            &ovLevelsOnly,  &ovBad1,      &ovBad2,      &ovBad3};
    for (const auto* ov : overviews)
    {
        m.overview = ov;
        dl.clear();
        gui::WaveformEditor::drawEditor(dl, ctx, gui::WaveformEditor::kEditor, m);
        CHECK(countDrawOp(dl, gui::DrawCmd::Op::Fill) > 10);
    }

    // Active cursor 0, 1 (loop on/off), 2, -1, zoomX = 1.0.
    m.overview = &ovFloatStereo;
    m.zoomX = 1.0;
    m.gridSnap = false;
    for (int ac : {0, 1, 2, -1})
    {
        m.activeCursor = ac;
        m.loop = (ac != -1);
        dl.clear();
        gui::WaveformEditor::drawEditor(dl, ctx, gui::WaveformEditor::kEditor, m);
        gui::WaveformEditor::drawOverview(dl, ctx, gui::WaveformEditor::kOverview, m);
        CHECK(hasDrawText(dl, "S\xE2\x86\xA4"));
        CHECK(hasDrawText(dl, "E"));
        if (m.loop)
            CHECK(hasDrawText(dl, "L"));
    }

    // High zoom on int16 mono (triggers b1 <= b0 rawSpan int16 branch).
    m.overview = &ovIntMono;
    m.zoomX = 25.0;
    m.zoomCentre = 0.25;
    dl.clear();
    gui::WaveformEditor::drawEditor(dl, ctx, gui::WaveformEditor::kEditor, m);
    CHECK(countDrawOp(dl, gui::DrawCmd::Op::Fill) > 10);

    // PLAYBACK grid with explicit slicePoints (slices == 0).
    std::vector<std::int64_t> pts;
    for (int k = 0; k <= 18; ++k)
        pts.push_back(std::min<std::int64_t>(kFrames, static_cast<std::int64_t>(k) * 5));
    m.overview = &ovFloatStereo;
    m.zoomX = 1.0;
    m.slices = 0;
    m.slicePoints = pts;
    m.gridSnap = true;
    dl.clear();
    gui::WaveformEditor::drawEditor(dl, ctx, gui::WaveformEditor::kEditor, m);

    // SET SLICE mode with explicit slicePoints (>16 slices, firstBox=1, edited & current flags, playhead).
    m.slices = 18;
    m.firstBox = 1;
    m.currentSlice = 3;
    m.slicesEdited = (std::uint64_t{1} << 2) | (std::uint64_t{1} << 4);
    m.play = 20;
    dl.clear();
    gui::WaveformEditor::drawEditor(dl, ctx, gui::WaveformEditor::kEditor, m);
    gui::WaveformEditor::drawOverview(dl, ctx, gui::WaveformEditor::kOverview, m);
    CHECK(hasDrawText(dl, "3"));
    CHECK_FALSE(hasDrawText(dl, "1"));

    // SET SLICE mode with equal slices (slicePoints empty).
    m.slicePoints = {};
    m.slices = 4;
    m.currentSlice = 2;
    dl.clear();
    gui::WaveformEditor::drawEditor(dl, ctx, gui::WaveformEditor::kEditor, m);
    gui::WaveformEditor::drawOverview(dl, ctx, gui::WaveformEditor::kOverview, m);
    CHECK(hasDrawText(dl, "2"));
}

// =====================================================================================================================
// Group 5: PresetBrowser
// =====================================================================================================================

TEST_CASE("COV3 PresetBrowser: helpers, empty/unlisted sources, scroll, render, openPresetBrowser, stepPreset",
          "[gui][cov3][presetbrowser]")
{
    CHECK(gui::presetCaption({}) == "PRESET");
    CHECK(gui::presetCaption({"DELAY", "", gui::PresetKind::User, false, ""}) == "PRESET \xC2\xB7 DELAY");
    CHECK(gui::presetDisplayName({"", "", gui::PresetKind::User, false, ""}) == "No preset");
    CHECK(gui::presetDisplayName({"", "", gui::PresetKind::User, true, ""}) == "No preset *");
    CHECK(gui::presetDisplayName({"", "Echo", gui::PresetKind::User, false, ""}) == "Echo");
    CHECK(gui::presetDisplayName({"", "Echo", gui::PresetKind::User, true, ""}) == "Echo *");

    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);
    gui::DrawList dl;

    // Null source.
    {
        gui::PresetBrowser pb(nullptr);
        CHECK(pb.selectedItem() == -1);
        for (int a = 0; a < gui::PresetBrowser::kActions; ++a)
            CHECK_FALSE(pb.enabled(static_cast<gui::PresetBrowser::Action>(a)));
        pb.build(dl, ctx);
        CHECK(hasDrawText(dl, "Nothing here has presets"));
        CHECK(hasDrawText(dl, "No preset"));
    }

    // Empty listed source.
    {
        FakePresetSource emptySrc;
        emptySrc.currentInfo.name.clear();
        gui::PresetBrowser pb(&emptySrc);
        CHECK_FALSE(pb.enabled(gui::PresetBrowser::Action::Load));
        CHECK_FALSE(pb.enabled(gui::PresetBrowser::Action::Save));
        CHECK(pb.enabled(gui::PresetBrowser::Action::SaveAs));
        CHECK_FALSE(pb.enabled(gui::PresetBrowser::Action::Rename));
        CHECK_FALSE(pb.enabled(gui::PresetBrowser::Action::Delete));
        dl.clear();
        pb.build(dl, ctx);
        CHECK(hasDrawTextContaining(dl, "No presets yet"));
        CHECK(hasDrawText(dl, "The slot's own settings"));
    }

    // Populated overflowing list (6 USER + 10 FACTORY + 1 INIT -> 19 rows > 536 lpx).
    FakePresetSource src;
    for (int i = 0; i < 6; ++i)
        src.listItems.push_back({"User " + std::to_string(i + 1), gui::PresetKind::User, i == 4});
    for (int i = 0; i < 10; ++i)
        src.listItems.push_back({"Factory " + std::to_string(i + 1), gui::PresetKind::Factory, false});
    src.listItems.push_back({"Init", gui::PresetKind::Init, false});
    src.currentInfo = {"DELAY", "User 5", gui::PresetKind::User, true, ""};

    gui::PresetBrowser pb(&src);
    CHECK(pb.selectedItem() == 4);
    gui::TextMeasure fakeMeasure = [](gui::TextStyleId, std::string_view s)
    { return 8.0f * static_cast<float>(s.size()); };
    auto mCtx = makeCtx(focus, 100.0, fakeMeasure);
    dl.clear();
    pb.build(dl, mCtx);
    CHECK(hasDrawText(dl, "USER"));
    CHECK(hasDrawText(dl, "FACTORY"));
    CHECK(hasDrawText(dl, "*"));
    CHECK(hasDrawTextContaining(dl, "MODIFIED"));
    CHECK(hasDrawText(dl, "6 USER \xC2\xB7 10 FACTORY"));

    // Scroll to bottom (Init row) and verify firstVisibleRow() > 0 and "defaults" text rendered.
    pb.select(16);
    CHECK(pb.firstVisibleRow() > 0);
    src.currentInfo = {"DELAY", "Factory 1", gui::PresetKind::Factory, true, ""};
    dl.clear();
    pb.build(dl, ctx);
    CHECK(hasDrawText(dl, "defaults"));
    CHECK(hasDrawTextContaining(dl, "SAVE AS"));

    // openPresetBrowser helper.
    FakeScreenHost host;
    gui::openPresetBrowser(host, nullptr);
    CHECK(host.toasts.back() == "Nothing here has presets");
    src.infoOk = false;
    gui::openPresetBrowser(host, &src);
    CHECK(host.toasts.back() == "Nothing here has presets");
    src.infoOk = true;
    gui::openPresetBrowser(host, &src);
    CHECK(host.popups.size() == 1);

    // stepPreset helper (empty, load failure, wrap forward & backward, no current).
    FakePresetSource stepEmpty;
    CHECK_FALSE(gui::stepPreset(host, stepEmpty, 1));
    CHECK(host.toasts.back() == "No presets");

    src.loadOk = false;
    src.errorMessage = "Disk error";
    CHECK_FALSE(gui::stepPreset(host, src, 1));
    CHECK(host.toasts.back() == "Disk error");
    src.errorMessage.clear();
    CHECK_FALSE(gui::stepPreset(host, src, 1));
    CHECK(host.toasts.back() == "Could not load the preset");

    src.loadOk = true;
    for (auto& it : src.listItems)
        it.current = false;
    CHECK(gui::stepPreset(host, src, -1)); // wraps to last (Init)
    CHECK(host.toasts.back() == "Init");
    CHECK(gui::stepPreset(host, src, 1)); // wraps to 0 (User 1)
    CHECK(host.toasts.back() == "User 1");
}

TEST_CASE("COV3 PresetBrowser: scrolling, textKey, touch, save/replace/rename/delete/load, alive guard",
          "[gui][cov3][presetbrowser][crud]")
{
    FakeScreenHost host;
    FakePresetSource src;
    src.listItems = {
        {"Alpha", gui::PresetKind::User, true},    {"Beta", gui::PresetKind::User, false},
        {"FacA", gui::PresetKind::Factory, false}, {"FacB", gui::PresetKind::Factory, false},
        {"Init", gui::PresetKind::Init, false},
    };
    src.currentInfo = {"DELAY", "Alpha", gui::PresetKind::User, false, ""};

    gui::FocusState focus;
    auto ctx = makeCtx(focus, 100.0);

    {
        gui::PresetBrowser pb(&src);
        pb.host = &host;
        pb.state = &host.uiState;

        // Encoder scrolling (skipping headers, clamping) & SHIFT+turn group jump.
        CHECK(pb.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
        CHECK(pb.selectedItem() == 1);
        CHECK(pb.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
        CHECK(pb.selectedItem() == 2);
        CHECK(pb.handle({Kind::Turn, hal::Control::Selector, -10}, ctx));
        CHECK(pb.selectedItem() == 0);
        host.uiState.shift = true;
        CHECK(pb.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
        CHECK(pb.selectedItem() == 2);
        CHECK(pb.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
        CHECK(pb.selectedItem() == 2);
        CHECK(pb.handle({Kind::Turn, hal::Control::Selector, -1}, ctx));
        CHECK(pb.selectedItem() == 0);
        host.uiState.shift = false;

        // textKey navigation.
        CHECK(pb.textKey(gui::TextKey::Down));
        CHECK(pb.selectedItem() == 1);
        CHECK(pb.textKey(gui::TextKey::Up));
        CHECK(pb.selectedItem() == 0);
        CHECK(pb.textKey(gui::TextKey::PageDown));
        CHECK(pb.selectedItem() == 2);
        CHECK(pb.textKey(gui::TextKey::PageUp));
        CHECK(pb.selectedItem() == 0);
        CHECK(pb.textKey(gui::TextKey::Right));
        CHECK(pb.focusedButton() == 0);
        CHECK(pb.textKey(gui::TextKey::Tab));
        CHECK(pb.focusedButton() == 1);
        CHECK(pb.textKey(gui::TextKey::Down));
        CHECK(pb.focusedButton() == 2);
        CHECK(pb.textKey(gui::TextKey::Up));
        CHECK(pb.focusedButton() == 1);
        CHECK(pb.textKey(gui::TextKey::Return)); // Save overwrites Alpha
        CHECK(src.saveCalls == 1);
        CHECK(pb.handle({Kind::Turn, hal::Control::Selector, 1}, ctx));
        CHECK(pb.focusedButton() == 2);
        CHECK(pb.handle({Kind::Press, hal::Control::Back, 1}, ctx));
        CHECK(pb.focusedButton() == -1);
        CHECK_FALSE(pb.closed);
        CHECK(pb.textKey(gui::TextKey::Right));
        CHECK(pb.textKey(gui::TextKey::Left));
        CHECK(pb.focusedButton() == -1);
        CHECK_FALSE(pb.textKey(gui::TextKey::Backspace));

        // Return / Push loads; SHIFT+Push opens SAVE AS.
        CHECK(pb.textKey(gui::TextKey::Return));
        CHECK(src.loadCalls == 1);
        host.uiState.shift = true;
        CHECK(pb.handle({Kind::Press, hal::Control::SelectorPush, 1}, ctx));
        host.uiState.shift = false;
        REQUIRE(host.dialogs.size() == 1);
        CHECK(host.dialogs[0].title == "SAVE PRESET");

        // SaveAs dialog: validate, cancel, Done, Failed, Exists -> Replace (cancel & confirm).
        CHECK_FALSE(host.dialogs[0].validate("").empty());
        CHECK(host.dialogs[0].validate("Gamma").empty());
        host.dialogs[0].onResult(0, "Gamma");
        CHECK(src.saveCalls == 1);
        src.saveResult = gui::PresetSource::Saved::Done;
        host.dialogs[0].onResult(1, "Gamma");
        CHECK(host.toasts.back() == "Saved Gamma");

        src.saveResult = gui::PresetSource::Saved::Failed;
        src.errorMessage.clear();
        host.dialogs[0].onResult(1, "FailOne");
        CHECK(host.toasts.back() == "Could not save the preset");

        src.saveResult = gui::PresetSource::Saved::Exists;
        host.messages.clear();
        host.dialogs[0].onResult(1, "Alpha");
        REQUIRE(host.messages.size() == 1);
        CHECK(host.messages[0].title == "REPLACE PRESET");
        src.saveResult = gui::PresetSource::Saved::Done;
        host.messages[0].onResult(0);
        host.messages[0].onResult(1);
        CHECK(src.lastSaveReplace);

        // Rename flow: Done, Exists, Failed, and vanished source item.
        pb.select(0);
        host.dialogs.clear();
        pb.act(gui::PresetBrowser::Action::Rename);
        REQUIRE(host.dialogs.size() == 1);
        CHECK(host.dialogs[0].title == "RENAME PRESET");
        src.renameResult = gui::PresetSource::Saved::Exists;
        host.dialogs[0].onResult(1, "Beta");
        CHECK(host.toasts.back() == "A preset named Beta exists");
        src.renameResult = gui::PresetSource::Saved::Failed;
        src.errorMessage.clear();
        host.dialogs[0].onResult(1, "BadName");
        CHECK(host.toasts.back() == "Could not rename the preset");
        src.renameResult = gui::PresetSource::Saved::Done;
        host.dialogs[0].onResult(1, "RenamedA");
        CHECK(host.toasts.back() == "Renamed to RenamedA");
        host.dialogs[0].onResult(1, "GhostName"); // original "Gamma" no longer present -> Failed
        CHECK(host.toasts.back() == "Could not rename the preset");

        // Delete flow: cancel, failure, success.
        pb.select(0);
        host.messages.clear();
        pb.act(gui::PresetBrowser::Action::Delete);
        REQUIRE(host.messages.size() == 1);
        CHECK(host.messages[0].title == "DELETE PRESET");
        host.messages[0].onResult(0);
        CHECK(src.removeCalls == 0);
        src.removeOk = false;
        src.errorMessage.clear();
        host.messages[0].onResult(1);
        CHECK(host.toasts.back() == "Could not delete the preset");
        src.removeOk = true;
        host.messages[0].onResult(1);
        CHECK(host.toasts.back() == "Deleted RenamedA");

        // Touch row tap (loads), touch button tap, tap X closes, tap outside closes, unhandled returns false.
        CHECK_FALSE(pb.handle({Kind::Press, hal::Control::Play, 1}, ctx));
        const auto rr = pb.rowRect(1);
        CHECK(pb.handle(makeTouch(gui::touch::kDown, rr.x + 20.0f, rr.y + 10.0f), ctx));
        const auto lb = pb.buttonRect(gui::PresetBrowser::Action::Load);
        CHECK(pb.handle(makeTouch(gui::touch::kDown, lb.x + 20.0f, lb.y + 10.0f), ctx));
        const auto b = pb.bounds();
        CHECK(pb.handle(makeTouch(gui::touch::kDown, b.x + b.w - 20.0f, b.y + 20.0f), ctx));
        CHECK(pb.closed);
        pb.closed = false;
        CHECK(pb.handle(makeTouch(gui::touch::kDown, 2.0f, 2.0f), ctx));
        CHECK(pb.closed);
        pb.closed = false;
        CHECK(pb.textKey(gui::TextKey::Escape));
        CHECK(pb.closed);
    }

    // Alive guard: invoke saved dialog/message callbacks AFTER PresetBrowser destruction.
    {
        host.dialogs.clear();
        host.messages.clear();
        {
            gui::PresetBrowser temp(&src);
            temp.host = &host;
            temp.state = &host.uiState;
            temp.select(0);
            temp.act(gui::PresetBrowser::Action::SaveAs);
            temp.act(gui::PresetBrowser::Action::Rename);
            temp.act(gui::PresetBrowser::Action::Delete);
        }
        const int prevSave = src.saveCalls;
        const int prevRename = src.renameCalls;
        const int prevRemove = src.removeCalls;
        REQUIRE(host.dialogs.size() == 2);
        REQUIRE(host.messages.size() == 1);
        host.dialogs[0].onResult(1, "AfterDestroy");
        host.dialogs[1].onResult(1, "AfterDestroy");
        host.messages[0].onResult(1);
        CHECK(src.saveCalls == prevSave);
        CHECK(src.renameCalls == prevRename);
        CHECK(src.removeCalls == prevRemove);
    }
}
