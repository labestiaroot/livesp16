// PR-B4A Pass 2 (Wave A): TouchScroll executable Catch2 tests covering all 12 screens/popups modified in 990a9dc2.
// Verifies vertical swipe (|dy| > 12 lpx) scrolls offset/selection (where scrollable) and cancels item activation
// on kUp, while a clean tap (|dy| <= 12 lpx) preserves selection/activation without scrolling.
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Popup.h"
#include "gui/core/Presets.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/Screens.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/PresetBrowser.h"
#include "gui/widgets/SettingPopup.h"
#include "hal/Controls.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
struct RecordedCmd
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

class RecordingParams final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override { return gui::columns::find(key); }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        vals_[{std::string(key), scope}] = value;
        ++setCount_;
        lastSetKey_ = std::string(key);
        lastSetValue_ = value;
    }

    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}

    void resetCounters() noexcept
    {
        setCount_ = 0;
        lastSetKey_.clear();
        lastSetValue_ = 0.0f;
    }

    int setCount() const noexcept { return setCount_; }
    const std::string& lastSetKey() const noexcept { return lastSetKey_; }
    float lastSetValue() const noexcept { return lastSetValue_; }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
    int setCount_ = 0;
    std::string lastSetKey_;
    float lastSetValue_ = 0.0f;
};

struct UiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    RecordingParams values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<RecordedCmd> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    UiRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back({std::string(c.id), c.a, c.b, c.c});
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~UiRig() { shell.reset(); }

    void frame(int count = 1, double dtMs = 100.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void touchEvent(float x, float y, int phase)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = static_cast<std::int16_t>(phase);
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        shell->dispatch(e, now += 10.0);
    }

    void swipe(float x, float y0, float y1)
    {
        touchEvent(x, y0, gui::touch::kDown);
        touchEvent(x, y1, gui::touch::kDrag);
        touchEvent(x, y1, gui::touch::kUp);
        frame();
    }

    void cleanTapDrift(float x, float y, float dy = 8.0f)
    {
        touchEvent(x, y, gui::touch::kDown);
        touchEvent(x, y + dy, gui::touch::kDrag);
        touchEvent(x, y + dy, gui::touch::kUp);
        frame();
    }

    void tap(float x, float y)
    {
        touchEvent(x, y, gui::touch::kDown);
        touchEvent(x, y, gui::touch::kUp);
        frame();
    }
};

bool hasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    return false;
}

bool hasTextContaining(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    return false;
}

class FakeProjectSource final : public gui::screens::ProjectSource
{
public:
    std::string current = "Proj_00";
    std::vector<gui::screens::ProjectEntry> entries;

    std::vector<gui::screens::ProjectEntry> list(gui::screens::ProjectSort) override { return entries; }
    const std::string& currentName() const override { return current; }
    bool dirty() const override { return false; }
    bool hasFile() const override { return true; }
    bool exists(std::string_view) override { return false; }
    std::string validateName(std::string_view) const override { return {}; }
    void create(const std::string&, std::function<void(bool, std::string)> done) override { done(true, {}); }
    void open(const gui::screens::ProjectEntry&, std::function<void(float)>,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        done(true, {}, {});
    }
    void save(gui::screens::SaveTarget, const std::string&, std::function<void(float)>,
              std::function<void(bool, std::string)> done) override
    {
        done(true, {});
    }
    bool remove(const gui::screens::ProjectEntry&, std::string&) override { return true; }
    bool rename(const gui::screens::ProjectEntry&, const std::string&, std::string&) override { return true; }
    bool duplicate(const gui::screens::ProjectEntry&, std::string&) override { return true; }
};

class FakePresetSource final : public gui::PresetSource
{
public:
    std::vector<gui::PresetItem> presetItems;
    int loadCalls = 0;
    std::size_t lastLoadedIndex = 0;

    bool info(gui::PresetInfo& out) const override
    {
        out.target = "DELAY";
        out.name = presetItems.empty() ? "" : presetItems.front().name;
        out.origin = gui::PresetKind::User;
        return true;
    }

    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override
    {
        out = presetItems;
        token = 1u;
        return true;
    }

    std::string validateName(std::string_view) const override { return {}; }
    Saved save(std::uint64_t, const std::string&, bool, std::string&) override { return Saved::Done; }

    bool load(std::uint64_t, std::size_t index, std::string&) override
    {
        ++loadCalls;
        lastLoadedIndex = index;
        return true;
    }
};
} // namespace

TEST_CASE("b4a TouchScroll: BrowseScreen scrolls rows & cancels tap on swipe, clean tap focuses/activates",
          "[gui][touchscroll][browse]")
{
    std::vector<std::string> names;
    std::vector<gui::TreeRowModel> rows;
    std::vector<gui::screens::BrowseRowInfo> info;
    names.reserve(14);
    for (int i = 0; i < 14; ++i)
        names.push_back("ROW_" + (i < 10 ? std::string("0") : std::string()) + std::to_string(i));
    for (const auto& name : names)
    {
        rows.push_back({0, gui::TreeRowModel::Kind::ClosedFolder, name});
        info.push_back({});
    }
    gui::screens::BrowseView bv{};
    bv.rows = rows;
    bv.info = info;

    UiRig rig;
    rig.views["browse"] = &bv;
    REQUIRE(rig.shell->open("track.browse"));
    rig.frame(2, 500.0);
    REQUIRE(hasText(rig.dl, "ROW_00"));
    CHECK_FALSE(hasText(rig.dl, "ROW_10"));

    // Vertical swipe UP (dy = -96 lpx) scrolls 2 rows and emits zero focus/toggle commands.
    rig.cmds.clear();
    rig.swipe(500.0f, 424.0f, 328.0f);
    CHECK(rig.cmds.empty());
    CHECK_FALSE(hasText(rig.dl, "ROW_00"));
    CHECK(hasText(rig.dl, "ROW_10"));

    // Clean tap with small drift (dy = 8 <= 12) on visible slot 0 (now ROW_02) focuses row 2.
    rig.cmds.clear();
    rig.cleanTapDrift(500.0f, 256.0f, 8.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == "browse.focus");
    CHECK(rig.cmds[0].a == 2);

    // Fresh open: clean tap on already-focused ROW_00 activates browse.toggle.
    rig.shell->home();
    rig.frame();
    REQUIRE(rig.shell->open("track.browse"));
    rig.frame(2, 500.0);
    rig.cmds.clear();
    rig.cleanTapDrift(500.0f, 256.0f, 8.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == "browse.toggle");
    CHECK(rig.cmds[0].a == 0);
}

TEST_CASE("b4a TouchScroll: DeviceMatrix scrolls Tab 0 tracks & cancels tap, clean tap opens slot",
          "[gui][touchscroll][devicematrix]")
{
    gui::screens::DeviceMatrixView mv{};
    UiRig rig;
    rig.views["device.matrix"] = &mv;
    REQUIRE(rig.shell->open("device.matrix"));
    rig.frame(2, 500.0);
    REQUIRE(rig.shell->state().deviceMatrixScroll == 0);
    REQUIRE(rig.shell->state().selectedTrack == 1);

    // Vertical swipe UP (dy = -104 lpx, pitch 48 lpx -> deltaRows = 2 -> +96 scroll), no selection/open.
    rig.cmds.clear();
    rig.swipe(352.0f, 440.0f, 336.0f);
    CHECK(rig.shell->state().deviceMatrixScroll == 96);
    CHECK(rig.shell->state().selectedTrack == 1);
    CHECK(rig.cmds.empty());

    // Reset scroll and verify clean tap (dy = 8 <= 12) on Track 3 slot 0 selects track 3 & emits open.
    rig.shell->state().deviceMatrixScroll = 0;
    rig.frame();
    rig.cmds.clear();
    rig.cleanTapDrift(248.0f, 326.0f, 8.0f);
    CHECK(rig.shell->state().deviceMatrixScroll == 0);
    CHECK(rig.shell->state().selectedTrack == 3);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == "device.matrix.open");
    CHECK(rig.cmds[0].b == 2);
    CHECK(rig.cmds[0].c == 0);
}

TEST_CASE("b4a TouchScroll: ArrangerScreen scrolls rows & cancels popup on swipe, clean tap opens rack popup",
          "[gui][touchscroll][arranger]")
{
    std::array<gui::screens::ArrangerRow, 14> arrRows{};
    for (int i = 0; i < 14; ++i)
        arrRows[static_cast<std::size_t>(i)].bpm = 100.0f + static_cast<float>(i);
    gui::screens::ArrangerView av{};
    av.rows = arrRows;

    UiRig rig;
    rig.views["arranger"] = &av;
    REQUIRE(rig.shell->open("arranger"));
    rig.frame(2, 500.0);
    REQUIRE(hasText(rig.dl, "100.0"));
    CHECK_FALSE(hasText(rig.dl, "110.0"));

    // Vertical swipe UP on col 3 (SCENE) scrolls 2 rows and does not open the rack-mask popup.
    rig.cmds.clear();
    rig.swipe(672.0f, 424.0f, 328.0f);
    CHECK(rig.shell->popupDepth() == 0);
    CHECK(rig.cmds.empty());
    CHECK_FALSE(hasText(rig.dl, "101.0")); // row 0's 100.0 remains shown on KnobStrip BPM for focused row 0
    CHECK(hasText(rig.dl, "110.0"));

    // Fresh open: clean tap (dy = 8 <= 12) on focused row 0 col 3 opens ROW RACKS popup.
    rig.shell->home();
    rig.frame();
    REQUIRE(rig.shell->open("arranger"));
    rig.frame(2, 500.0);
    rig.cleanTapDrift(672.0f, 192.0f, 8.0f);
    CHECK(rig.shell->popupDepth() == 1);
}

TEST_CASE("b4a TouchScroll: ProjectList cancels card run on swipe, clean tap opens project.open",
          "[gui][touchscroll][project]")
{
    UiRig rig;
    REQUIRE(rig.shell->open("project"));
    rig.frame(2, 500.0);
    REQUIRE(rig.shell->current().id == "project");

    // Swipe on card 1 (OPEN: {104, 296, 528, 84}) cancels activation.
    rig.swipe(368.0f, 336.0f, 248.0f);
    CHECK(rig.shell->current().id == "project");

    // Clean tap (dy = 8 <= 12) on card 1 opens project.open.
    rig.cleanTapDrift(368.0f, 336.0f, 8.0f);
    CHECK(rig.shell->current().id == "project.open");
}

TEST_CASE("b4a TouchScroll: ProjectTable scrolls rows & cancels open dialog on swipe, clean tap focuses/opens",
          "[gui][touchscroll][projecttable]")
{
    FakeProjectSource src;
    for (int i = 0; i < 15; ++i)
    {
        gui::screens::ProjectEntry e{};
        e.name = "Proj_" + (i < 10 ? std::string("0") : std::string()) + std::to_string(i);
        e.modified = "Today";
        e.modifiedKey = 1000 - i;
        e.scenes = 1;
        src.entries.push_back(std::move(e));
    }
    gui::screens::ProjectView pv{&src};

    UiRig rig;
    rig.views["project"] = &pv;
    REQUIRE(rig.shell->open("project.open"));
    rig.frame(2, 500.0);
    REQUIRE(hasText(rig.dl, "Proj_00"));
    CHECK_FALSE(hasText(rig.dl, "Proj_11"));

    // Vertical swipe UP (dy = -96 lpx) scrolls 2 rows without opening confirmation popup.
    rig.swipe(400.0f, 424.0f, 328.0f);
    CHECK(rig.shell->popupDepth() == 0);
    CHECK_FALSE(hasText(rig.dl, "Proj_00"));
    CHECK(hasText(rig.dl, "Proj_11"));

    // Clean tap (dy = 8 <= 12) on visible slot 0 (Proj_02) focuses it; second tap opens confirmation popup.
    rig.cleanTapDrift(400.0f, 248.0f, 8.0f);
    CHECK(rig.shell->popupDepth() == 0);
    rig.cleanTapDrift(400.0f, 248.0f, 8.0f);
    CHECK(rig.shell->popupDepth() == 1);
    CHECK(hasTextContaining(rig.dl, "Proj_02"));
}

TEST_CASE("b4a TouchScroll: ControllerPages scrolls rows & cancels command on swipe, clean tap focuses/captures",
          "[gui][touchscroll][controllers]")
{
    std::vector<std::string> labels;
    labels.reserve(15);
    gui::screens::controllers::KeyboardMapView kv{};
    for (int i = 0; i < 15; ++i)
        labels.push_back("ctrl." + (i < 10 ? std::string("0") : std::string()) + std::to_string(i));
    for (int i = 0; i < 15; ++i)
        kv.rows.push_back({labels[static_cast<std::size_t>(i)], "K" + std::to_string(i)});

    UiRig rig;
    rig.views[std::string(gui::screens::controllers::kKeyboardMapView)] = &kv;
    REQUIRE(rig.shell->open("utility.keyboardMap"));
    rig.frame(2, 500.0);
    REQUIRE(hasText(rig.dl, "ctrl.00"));
    CHECK_FALSE(hasText(rig.dl, "ctrl.10"));

    // Vertical swipe UP (dy = -96 lpx) scrolls 2 rows without emitting keyboard.capture.
    rig.cmds.clear();
    rig.swipe(400.0f, 424.0f, 328.0f);
    CHECK(rig.cmds.empty());
    CHECK_FALSE(hasText(rig.dl, "ctrl.00"));
    CHECK(hasText(rig.dl, "ctrl.10"));

    // Clean tap on visible slot 1 (ctrl.03, avoiding one-row context auto-scroll) focuses without command;
    // second tap emits keyboard.capture(3).
    rig.cmds.clear();
    rig.cleanTapDrift(400.0f, 264.0f, 8.0f);
    CHECK(rig.cmds.empty());
    rig.cleanTapDrift(400.0f, 264.0f, 8.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == "keyboard.capture");
    CHECK(rig.cmds[0].a == 3);
}

TEST_CASE("b4a TouchScroll: TouchStripScreen moves place on swipe without popup, clean tap opens selector",
          "[gui][touchscroll][touchstrip]")
{
    gui::screens::touchstrip::TouchStripView tv{};
    tv.targets.push_back({"playback.pitch", "PITCH", "PLAYBACK", 0});

    UiRig rig;
    rig.views[std::string(gui::screens::touchstrip::kTouchStripView)] = &tv;
    REQUIRE(rig.shell->open("utility.touchStrip.user1"));
    rig.frame(2, 500.0);

    // Swipe UP (dy = -96 lpx, rowH = 44) moves focus from place 0 to place 2 without opening popup.
    rig.cmds.clear();
    rig.swipe(400.0f, 432.0f, 336.0f);
    CHECK(rig.shell->popupDepth() == 0);
    CHECK(rig.cmds.empty());

    // Because place_ is now 2, a single clean tap (dy = 8 <= 12) on row 2 opens SELECT PARAMETER immediately.
    rig.cleanTapDrift(400.0f, 344.0f, 8.0f);
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->topPopup()->stripTitle() == "SELECT PARAMETER \xC2\xB7 TRACK");

    // Fresh open: clean tap on row 0 opens SELECT PARAMETER directly.
    rig.shell->home();
    rig.frame();
    REQUIRE(rig.shell->open("utility.touchStrip.user1"));
    rig.frame(2, 500.0);
    rig.cleanTapDrift(400.0f, 256.0f, 8.0f);
    CHECK(rig.shell->popupDepth() == 1);
}

TEST_CASE("b4a TouchScroll: ListPopup scrolls rows & cancels choose on swipe, clean tap selects/chooses",
          "[gui][touchscroll][listpopup]")
{
    std::vector<std::string> labels;
    labels.reserve(14);
    for (int i = 0; i < 14; ++i)
        labels.push_back("ITEM_" + std::to_string(i));

    int chosen = -1;
    gui::ListRequest req{};
    req.title = "TEST LIST";
    req.current = 0;
    for (int i = 0; i < 14; ++i)
        req.items.push_back({labels[static_cast<std::size_t>(i)], {}, {}, i});
    req.onChoose = [&](int idx, const gui::ListItem&) { chosen = idx; };

    UiRig rig;
    auto* popup = dynamic_cast<gui::ListPopup*>(rig.shell->showPopup(std::make_unique<gui::ListPopup>(std::move(req))));
    REQUIRE(popup != nullptr);
    rig.frame(2, 500.0);
    REQUIRE(popup->firstVisibleRow() == 0);
    REQUIRE(popup->focusedItem() == 0);

    // Vertical swipe UP (dy = -96 lpx) scrolls first_ to 2 without choosing or changing focus.
    rig.swipe(640.0f, 424.0f, 328.0f);
    CHECK(rig.shell->popupDepth() == 1);
    CHECK(chosen == -1);
    CHECK(popup->firstVisibleRow() == 2);
    CHECK(popup->focusedItem() == 0);

    // Clean tap on visible slot 0 (item 2) focuses item 2 without closing; second tap chooses item 2.
    rig.cleanTapDrift(640.0f, 248.0f, 8.0f);
    CHECK(rig.shell->popupDepth() == 1);
    CHECK(chosen == -1);
    CHECK(popup->focusedItem() == 2);
    rig.cleanTapDrift(640.0f, 248.0f, 8.0f);
    CHECK(chosen == 2);
    CHECK(rig.shell->popupDepth() == 0);
}

TEST_CASE("b4a TouchScroll: PresetBrowser scrolls rows & cancels load on swipe, clean tap loads row",
          "[gui][touchscroll][presetbrowser]")
{
    FakePresetSource src;
    for (int i = 0; i < 20; ++i)
        src.presetItems.push_back({"Preset_" + std::to_string(i), gui::PresetKind::User, i == 0});

    UiRig rig;
    auto* browser = dynamic_cast<gui::PresetBrowser*>(rig.shell->showPopup(std::make_unique<gui::PresetBrowser>(&src)));
    REQUIRE(browser != nullptr);
    rig.frame(2, 500.0);
    REQUIRE(browser->firstVisibleRow() == 0);

    // Vertical swipe UP (dy = -96 lpx) scrolls list without triggering load().
    rig.swipe(400.0f, 424.0f, 328.0f);
    CHECK(rig.shell->popupDepth() == 1);
    CHECK(src.loadCalls == 0);
    CHECK(browser->firstVisibleRow() > 0);

    // Clean tap (dy = 8 <= 12) on a visible preset row loads that exact preset item.
    const int targetRow = browser->firstVisibleRow() + 2;
    REQUIRE(targetRow < static_cast<int>(browser->rows().size()));
    const int expectedItem = browser->rows()[static_cast<std::size_t>(targetRow)].item;
    REQUIRE(expectedItem >= 0);
    const auto r = browser->rowRect(targetRow);
    rig.cleanTapDrift(r.x + r.w * 0.5f, r.y + r.h * 0.5f, 8.0f);
    CHECK(src.loadCalls == 1);
    CHECK(src.lastLoadedIndex == static_cast<std::size_t>(expectedItem));
}

TEST_CASE("b4a TouchScroll: GridPopup moves focus by row on swipe without choosing, clean tap chooses cell",
          "[gui][touchscroll][gridpopup]")
{
    std::vector<std::string> labels;
    labels.reserve(15);
    for (int i = 0; i < 15; ++i)
        labels.push_back("G" + std::to_string(i));

    int chosen = -1;
    gui::GridRequest req{};
    req.title = "TEST GRID";
    req.current = 0;
    for (int i = 0; i < 15; ++i)
        req.items.push_back({labels[static_cast<std::size_t>(i)], {}, true});
    req.onChoose = [&](int idx) { chosen = idx; };

    UiRig rig;
    auto* grid = dynamic_cast<gui::GridPopup*>(rig.shell->showPopup(std::make_unique<gui::GridPopup>(std::move(req))));
    REQUIRE(grid != nullptr);
    rig.frame(2, 500.0);
    REQUIRE(grid->focusedItem() == 0);

    // Vertical swipe UP (dy = -120 lpx, rowH = 88 lpx -> deltaRows = 1 -> focus_ += 5) cancels choose.
    const auto c10 = grid->cell(10);
    rig.swipe(c10.x + c10.w * 0.5f, c10.y + c10.h * 0.5f, c10.y + c10.h * 0.5f - 120.0f);
    CHECK(rig.shell->popupDepth() == 1);
    CHECK(chosen == -1);
    CHECK(grid->focusedItem() == 5);

    // Clean tap (dy = 8 <= 12) on cell 2 selects and chooses item 2.
    const auto c2 = grid->cell(2);
    rig.cleanTapDrift(c2.x + c2.w * 0.5f, c2.y + c2.h * 0.5f, 8.0f);
    CHECK(chosen == 2);
    CHECK(rig.shell->popupDepth() == 0);
}

TEST_CASE("b4a TouchScroll: SourcePopup scrolls channels & cancels choose on swipe, clean tap chooses",
          "[gui][touchscroll][sourcepopup]")
{
    gui::popups::InputSourcesView iv{};
    iv.lineInputs = 2;
    iv.interfaceName = "TestUSB";
    iv.state = gui::popups::InputSourcesView::State::Running;
    iv.usbInputs = 12;
    iv.revision = 1;

    UiRig rig;
    rig.views[std::string(gui::popups::kInputSourcesView)] = &iv;
    const int usb12 = gui::popups::usbPairCode(1);
    rig.values.set("track.input", rig.shell->state().trackScope(), static_cast<float>(usb12));
    REQUIRE(rig.shell->open("track.source"));
    rig.frame(2, 500.0);
    REQUIRE(hasText(rig.dl, "IN 1/2"));
    CHECK_FALSE(hasText(rig.dl, "IN 1"));

    // Vertical swipe UP on right-hand channel list (x = 704 >= 504) scrolls 2 rows without writing track.input.
    rig.values.resetCounters();
    rig.swipe(704.0f, 424.0f, 328.0f);
    CHECK(rig.shell->popupDepth() == 1);
    CHECK(rig.values.setCount() == 0);
    CHECK_FALSE(hasText(rig.dl, "IN 1/2"));
    CHECK(hasText(rig.dl, "IN 1"));

    // Fresh open: clean tap (dy = 8 <= 12) on already-focused IN 1/2 row writes track.input and closes popup.
    rig.shell->back();
    rig.frame();
    REQUIRE(rig.shell->open("track.source"));
    rig.frame(2, 500.0);
    rig.values.resetCounters();
    rig.cleanTapDrift(704.0f, 296.0f, 8.0f);
    CHECK(rig.values.setCount() == 1);
    CHECK(rig.values.lastSetKey() == "track.input");
    CHECK(rig.values.lastSetValue() == Catch::Approx(static_cast<float>(usb12)));
    CHECK(rig.shell->popupDepth() == 0);
}

TEST_CASE("b4a TouchScroll: CopyTargetPopup cancels cell selection on swipe, clean tap selects/toggles",
          "[gui][touchscroll][copytarget]")
{
    UiRig rig;

    // 1. track.copyToTrack (dual 4x4 grid): swipe on R06 cancels dstScene_ change.
    REQUIRE(rig.shell->open("track.copyToTrack"));
    rig.frame(2, 500.0);
    rig.cmds.clear();
    rig.swipe(300.0f, 430.0f, 342.0f); // R06 cell center (300, 430)
    rig.tap(1082.0f, 644.0f);          // COPY commit button
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kTrackCopyTo);
    CHECK(rig.cmds[0].b == 1); // stayed on R01:T02 (default dstTrack = srcTrack + 1), not R06

    REQUIRE(rig.shell->open("track.copyToTrack"));
    rig.frame(2, 500.0);
    rig.cmds.clear();
    rig.cleanTapDrift(300.0f, 430.0f, 8.0f); // selects R06 (dstScene_ = 5)
    rig.tap(1082.0f, 644.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kTrackCopyTo);
    CHECK(rig.cmds[0].b == 5 * base::kTracks + 1);

    // 2. track.copyToScene (multi-select mask): swipe on R06 leaves mask == 0 so commit emits nothing.
    REQUIRE(rig.shell->open("track.copyToScene"));
    rig.frame(2, 500.0);
    rig.cmds.clear();
    rig.swipe(506.0f, 420.0f, 332.0f); // R06 wide cell center (506, 420)
    rig.tap(1082.0f, 644.0f);
    CHECK(rig.cmds.empty());

    rig.cleanTapDrift(506.0f, 420.0f, 8.0f); // toggles R06 bit (1 << 5)
    rig.tap(1082.0f, 644.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kTrackCopyToScenes);
    CHECK(rig.cmds[0].b == (1 << 5));

    // 3. scene.copyToScene (single destination): swipe on R06 leaves default dstScene_ == 1.
    REQUIRE(rig.shell->open("scene.copyToScene"));
    rig.frame(2, 500.0);
    rig.cmds.clear();
    rig.swipe(506.0f, 420.0f, 332.0f);
    rig.tap(1082.0f, 644.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kSceneCopyTo);
    CHECK(rig.cmds[0].b == 1);

    REQUIRE(rig.shell->open("scene.copyToScene"));
    rig.frame(2, 500.0);
    rig.cmds.clear();
    rig.cleanTapDrift(506.0f, 420.0f, 8.0f);
    rig.tap(1082.0f, 644.0f);
    REQUIRE(rig.cmds.size() == 1);
    CHECK(rig.cmds[0].id == gui::cmd::kSceneCopyTo);
    CHECK(rig.cmds[0].b == 5);
}

TEST_CASE("b4a TouchScroll: SettingPopup scrolls rows & cancels focus/edit on swipe, clean tap focuses/edits",
          "[gui][touchscroll][settingpopup]")
{
    std::vector<std::string> labels;
    labels.reserve(14);
    for (int i = 0; i < 14; ++i)
        labels.push_back("ROW_" + (i < 10 ? std::string("0") : std::string()) + std::to_string(i));

    int commitCount = 0;
    gui::SettingRequest req{};
    req.title = "TEST SETTINGS";
    for (int i = 0; i < 14; ++i)
        req.rows.push_back({labels[static_cast<std::size_t>(i)], {"OFF", "ON"}, 0});
    req.onCommit = [&](int, int, float) { ++commitCount; };

    UiRig rig;
    auto* popup =
        dynamic_cast<gui::SettingPopup*>(rig.shell->showPopup(std::make_unique<gui::SettingPopup>(std::move(req))));
    REQUIRE(popup != nullptr);
    rig.frame(2, 500.0);
    REQUIRE(hasText(rig.dl, "ROW_00"));
    CHECK_FALSE(hasText(rig.dl, "ROW_09"));
    REQUIRE(popup->focusedRow() == 0);
    REQUIRE_FALSE(popup->editing());

    // Vertical swipe UP (dy = -96 lpx) scrolls 2 rows without changing focus, entering edit, or committing.
    rig.swipe(640.0f, 424.0f, 328.0f);
    CHECK(rig.shell->popupDepth() == 1);
    CHECK(commitCount == 0);
    CHECK(popup->focusedRow() == 0);
    CHECK_FALSE(popup->editing());
    CHECK_FALSE(hasText(rig.dl, "ROW_00"));
    CHECK(hasText(rig.dl, "ROW_09"));

    // Clean tap (dy = 8 <= 12) on left side of visible slot 1 (ROW_03) focuses row 3 without editing.
    rig.cleanTapDrift(420.0f, 296.0f, 8.0f);
    CHECK(popup->focusedRow() == 3);
    CHECK_FALSE(popup->editing());

    // Clean tap (dy = 8 <= 12) on right value side of focused row 3 enters editing mode.
    rig.cleanTapDrift(750.0f, 296.0f, 8.0f);
    CHECK(popup->editing());
}
