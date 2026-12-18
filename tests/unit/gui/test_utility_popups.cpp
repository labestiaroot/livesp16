// gui/popups/UtilityPopups: the popups UTILITY, TOUCH STRIP SETTING and CONTROLLERS open by id. Each one reads its
// subject from the views and answers with the app's command (SELECT PARAMETER → ribbon.assignItem / deleteItem,
// DELETE, CHANNEL MAPPING RESET, REMOVE LOCATION, PROFILE, LOGICAL CONTROL); without its subject it opens a plain
// "Not available" message instead of an empty list.
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/SettingPopup.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <string>
#include <vector>

namespace
{
class Values final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view) const override { return nullptr; }
    float get(std::string_view, std::uint16_t) const override { return 0; }
    void set(std::string_view, std::uint16_t, float) override {}
};

struct Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    Values values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> commands;
    std::vector<std::string> ids; // the commands' ids (UiCommand keeps a view)
    std::unique_ptr<gui::Shell> shell;
    double now = 1000;

    Rig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.commands = [this](const gui::UiCommand& c) {
            commands.push_back(c);
            ids.emplace_back(c.id);
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~Rig() { shell.reset(); }
    void push()
    {
        shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, now += 50);
        shell->dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush}, now += 50);
    }
};
} // namespace

TEST_CASE("utility popups: TOUCH STRIP SETTING's SELECT PARAMETER and DELETE")
{
    Rig r;
    gui::screens::touchstrip::TouchStripView strip;
    strip.targets = {{"playback.start", "START", "PLAYBACK"}, {"playback.pitch", "PITCH", "PLAYBACK"},
                     {"fx1.cutoff", "CUT OFF", "FX1"}};
    strip.selectedSet = 1;
    strip.selectedPlace = 2;
    strip.user[1][2] = {"playback.pitch", "PLAYBACK \xE2\x80\xBA PITCH"};
    r.views["utility.touchStrip"] = &strip;

    REQUIRE(r.shell->open("utility.touchStrip.select"));
    REQUIRE(r.shell->topPopup() != nullptr);
    r.push(); // the current target (PITCH) is focused
    REQUIRE(r.ids.size() == 1);
    CHECK(r.ids[0] == "ribbon.assignItem");
    CHECK(r.commands[0].a == 1);
    CHECK(r.commands[0].b == 2);
    CHECK(r.commands[0].c == 1);

    REQUIRE(r.shell->open("utility.touchStrip.delete"));
    r.push(); // DELETE is the focused button
    REQUIRE(r.ids.size() == 2);
    CHECK(r.ids[1] == "ribbon.deleteItem");

    // An empty place: DELETE has no subject.
    strip.user[1][2] = {};
    REQUIRE(r.shell->open("utility.touchStrip.delete"));
    r.push();
    CHECK(r.ids.size() == 2);
}

TEST_CASE("utility popups: channel reset, library remove, controller profile and learn")
{
    Rig r;
    REQUIRE(r.shell->open("utility.channelMapReset.out"));
    r.push();
    REQUIRE(r.ids.size() == 1);
    CHECK(r.ids[0] == "midi.resetChannels");
    CHECK(r.commands[0].a == 1);

    gui::screens::utility::UtilityView u;
    u.savedLocations = {"/media/a", "/media/b"};
    u.selectedLocation = 1;
    r.views["utility"] = &u;
    REQUIRE(r.shell->open("utility.library.remove"));
    r.push();
    REQUIRE(r.ids.size() == 2);
    CHECK(r.ids[1] == "library.removeLocation");
    CHECK(r.commands[1].a == 1);

    gui::screens::controllers::ControllersView c;
    c.ports.resize(2);
    c.ports[1].profileAuto = false;
    c.ports[1].profileName = "Second";
    c.profiles = {"First", "Second"};
    c.selectedPort = 1;
    c.logicalControls = {"pad.1", "play"};
    r.views["utility.controllers"] = &c;
    REQUIRE(r.shell->open("utility.controllers.profile"));
    r.push();
    REQUIRE(r.ids.size() == 3);
    CHECK(r.ids[2] == "controllers.setProfile");
    CHECK(r.commands[2].a == 1);
    CHECK(r.commands[2].b == 2);
    REQUIRE(r.shell->open("utility.controllers.learnControl"));
    r.push();
    REQUIRE(r.ids.size() == 4);
    CHECK(r.ids[3] == "controllers.assignLearned");
}

TEST_CASE("utility popups: USB MASS STORAGE MODE confirmation defaults to CANCEL (0) and dispatches "
          "system.massStorage only on SWITCH (1)")
{
    Rig r;

    // 1. Direct popup contract: defaultButton == 0 ("CANCEL"), cancelButton == 0.
    REQUIRE(r.shell->open("utility.confirm.massStorage"));
    REQUIRE(r.shell->topPopup() != nullptr);
    auto* msg = dynamic_cast<gui::Message*>(r.shell->topPopup());
    REQUIRE(msg != nullptr);
    CHECK(msg->focusedButton() == 0);
    r.push(); // push default button (0 = CANCEL) -> closes without dispatching system.massStorage
    CHECK(r.ids.empty());

    // BACK (cancelButton == 0) also closes without dispatching system.massStorage.
    REQUIRE(r.shell->open("utility.confirm.massStorage"));
    r.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::Back}, r.now += 50);
    r.shell->dispatch({hal::ControlEvent::Kind::Release, hal::Control::Back}, r.now += 50);
    CHECK(r.ids.empty());

    // Turning selector +1 selects SWITCH (button 1); push dispatches system.massStorage.
    REQUIRE(r.shell->open("utility.confirm.massStorage"));
    msg = dynamic_cast<gui::Message*>(r.shell->topPopup());
    REQUIRE(msg != nullptr);
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, r.now += 50);
    CHECK(msg->focusedButton() == 1);
    r.push();
    REQUIRE(r.ids.size() == 1);
    CHECK(r.ids[0] == "system.massStorage");

    // 2. Triggering action:system.massStorage in UTILITY > SYSTEM (SettingsList) opens utility.confirm.massStorage
    //    instead of directly invoking system.massStorage.
    gui::screens::utility::UtilityView u;
    u.massStorage = true;
    r.views[std::string(gui::screens::utility::kUtilityView)] = &u;
    REQUIRE(r.shell->open("utility.system"));
    gui::DrawList dl;
    r.shell->frame(dl, r.now += 50);

    // Rows on utility.system with standby=false, keyboard=false, massStorage=true, bootmenu=false:
    // 0: RESUME, 1: AUTOSAVE, 2: LIBRARY LOCATIONS, 3: SIXTEEN EXTENSIONS, 4: USB MASS STORAGE MODE.
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 4}, r.now += 50);
    r.push();
    CHECK(r.shell->popupDepth() == 1);
    CHECK(r.ids.size() == 1); // still only the previous explicit SWITCH, no direct dispatch!

    msg = dynamic_cast<gui::Message*>(r.shell->topPopup());
    REQUIRE(msg != nullptr);
    CHECK(msg->focusedButton() == 0);
    r.push(); // CANCEL closes modal without dispatching
    r.shell->frame(dl, r.now += 50);
    CHECK(r.shell->popupDepth() == 0);
    CHECK(r.ids.size() == 1);

    // Trigger again and select SWITCH -> dispatches system.massStorage.
    r.push();
    CHECK(r.shell->popupDepth() == 1);
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, r.now += 50);
    r.push();
    r.shell->frame(dl, r.now += 50);
    CHECK(r.shell->popupDepth() == 0);
    REQUIRE(r.ids.size() == 2);
    CHECK(r.ids[1] == "system.massStorage");
}

TEST_CASE("gui Message: wraps long body lines at 640 lpx width with TextMeasure and caps at 6 lines",
          "[gui][message][d1.4]")
{
    // Fixed-width synthetic TextMeasure (10 lpx per char): usable body width is 640 - 72 - 24 = 544 lpx (~54 chars).
    const gui::TextMeasure measure = [](gui::TextStyleId, std::string_view s) {
        return static_cast<float>(s.size()) * 10.0f;
    };

    const auto bodyLines = [](const gui::Message& msg, const gui::TextMeasure& m)
    {
        gui::DrawList dl;
        gui::FocusState focus {};
        gui::UiContext ctx {gui::theme::palette(true), m, 0.0, focus};
        msg.build(dl, ctx);
        std::vector<std::string> out;
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && cmd.style == gui::TextStyleId::Body &&
                cmd.align == gui::Align::Left)
                out.emplace_back(dl.textOf(cmd));
        return out;
    };

    SECTION("wraps long sentence at spaces so every wrapped line fits within 544 lpx")
    {
        gui::MessageRequest req;
        req.title = "SAVE TO USB";
        req.lines = {"Projects are already saved on this USB stick. Insert another stick to save a copy."};
        gui::Message msg(req, measure);
        const auto lines = bodyLines(msg, measure);
        REQUIRE(lines.size() == 2);
        for (const auto& l : lines)
            CHECK(measure(gui::TextStyleId::Body, l) <= 544.0f);
        CHECK(lines[0] + " " + lines[1] == req.lines[0]);
        CHECK(msg.bounds().w == Catch::Approx(640.0f));
        CHECK(msg.bounds().h == Catch::Approx(72.0f + 20.0f * 2.0f + 96.0f));
    }

    SECTION("single word wider than popup stays whole and without TextMeasure lines remain unwrapped")
    {
        const std::string hugeWord(70, 'W');
        gui::MessageRequest req;
        req.title = "ERR";
        req.lines = {hugeWord};
        gui::Message wrapped(req, measure);
        const auto wLines = bodyLines(wrapped, measure);
        REQUIRE(wLines.size() == 1);
        CHECK(wLines[0] == hugeWord);

        gui::MessageRequest longReq;
        longReq.title = "PLAIN";
        longReq.lines = {"Projects are already saved on this USB stick. Insert another stick to save a copy."};
        gui::Message unmeasured(longReq);
        const auto uLines = bodyLines(unmeasured, {});
        REQUIRE(uLines.size() == 1);
        CHECK(uLines[0] == longReq.lines[0]);
    }

    SECTION("wrapped output is clamped to kMaxLines = 6")
    {
        gui::MessageRequest req;
        req.title = "CAP";
        std::string many;
        for (int i = 0; i < 40; ++i)
            many += (i == 0 ? "" : " ") + std::string("word1234567890");
        req.lines = {many};
        gui::Message msg(req, measure);
        const auto lines = bodyLines(msg, measure);
        CHECK(lines.size() == 6);
    }
}

TEST_CASE("ProjectScreen: SAVE TO USB opens SAVE TO chooser for multiple sticks and respects existsAt REPLACE check",
          "[gui][project][usb][d1.4]")
{
    class FakeProjectSource final : public gui::screens::ProjectSource
    {
    public:
        std::vector<gui::screens::ProjectEntry> list(gui::screens::ProjectSort) override { return {}; }
        const std::string& currentName() const override { return name_; }
        bool dirty() const override { return false; }
        bool hasFile() const override { return true; }
        bool exists(std::string_view) override { return false; }
        bool existsAt(gui::screens::SaveTarget target, std::string_view name) override
        {
            return target == gui::screens::SaveTarget::SaveTo && chosen == 1 && name == "LiveSet_2";
        }
        std::vector<std::string> usbTargets(std::string&) override { return {"STICK A", "STICK B"}; }
        void chooseUsbTarget(int index) override { chosen = index; }
        std::string validateName(std::string_view) const override { return {}; }
        void create(const std::string&, std::function<void(bool, std::string)> done) override { done(true, {}); }
        void open(const gui::screens::ProjectEntry&, std::function<void(float)>,
                  std::function<void(bool, std::string, std::vector<std::string>)> done) override
        {
            done(true, {}, {});
        }
        void save(gui::screens::SaveTarget target, const std::string& name, std::function<void(float)>,
                  std::function<void(bool, std::string)> done) override
        {
            savedTarget = target;
            savedName = name;
            ++saveCount;
            done(true, {});
        }
        bool rename(const gui::screens::ProjectEntry&, const std::string&, std::string&) override { return true; }
        bool duplicate(const gui::screens::ProjectEntry&, std::string&) override { return true; }
        bool remove(const gui::screens::ProjectEntry&, std::string&) override { return true; }

        std::string name_ = "LiveSet";
        int chosen = -1;
        int saveCount = 0;
        gui::screens::SaveTarget savedTarget = gui::screens::SaveTarget::Save;
        std::string savedName;
    };

    Rig r;
    FakeProjectSource src;
    gui::screens::ProjectView pv {&src};
    r.views["project"] = &pv;

    REQUIRE(r.shell->open("project"));
    gui::DrawList dl;
    r.shell->frame(dl, r.now += 50);

    // Row 3 is SAVE AS: open nameDialog with [CANCEL, SAVE, SAVE TO USB].
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 3}, r.now += 50);
    r.push();
    r.shell->frame(dl, r.now += 50);
    auto* dlg = dynamic_cast<gui::Dialog*>(r.shell->topPopup());
    REQUIRE(dlg != nullptr);

    // Trigger button 2 ("SAVE TO USB") -> opens "SAVE TO" chooser list with STICK A & STICK B.
    dlg->finish(2);
    r.shell->frame(dl, r.now += 50);
    REQUIRE(r.shell->topPopup() != nullptr);

    // Choose index 1 ("STICK B") -> existsAt(SaveTo, "LiveSet") is true -> opens REPLACE confirmation!
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, r.now += 50);
    r.push();
    r.shell->frame(dl, r.now += 50);
    CHECK(src.chosen == 1);
    CHECK(src.saveCount == 0); // waiting for REPLACE confirmation

    auto* replaceMsg = dynamic_cast<gui::Message*>(r.shell->topPopup());
    REQUIRE(replaceMsg != nullptr);
    CHECK(replaceMsg->focusedButton() == 0); // CANCEL by default
    r.shell->dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, r.now += 50);
    r.push(); // REPLACE
    r.shell->frame(dl, r.now += 50);
    CHECK(src.saveCount == 1);
    CHECK(src.savedTarget == gui::screens::SaveTarget::SaveTo);
    CHECK(src.savedName == "LiveSet_2");
}

TEST_CASE("utility popups: BROWSE SETTING row 0 Preview Monitor is enabled, reads browse.previewMonitor, and commits browse.setting(4,1)",
          "[gui][popup][browse][pr2]")
{
    class BrowseValues final : public gui::ParamSource
    {
    public:
        const gui::ColumnSpec* spec(std::string_view key) const override
        {
            if (key == "browse.previewVolume")
            {
                static constexpr gui::ColumnSpec kVol {"PREVIEW VOLUME", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f};
                return &kVol;
            }
            return nullptr;
        }
        float get(std::string_view key, std::uint16_t) const override
        {
            const auto it = vals.find(std::string(key));
            return it == vals.end() ? 0.0f : it->second;
        }
        void set(std::string_view key, std::uint16_t, float v) override { vals[std::string(key)] = v; }
        std::map<std::string, float> vals;
    };

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    BrowseValues values;
    values.set("browse.previewMonitor", 0, 0.0f);
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    std::vector<gui::UiCommand> commands;
    gui::Shell* shellPtr = nullptr;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.commands = [&](const gui::UiCommand& c) {
        commands.push_back(c);
        if (c.id == "scene.focus" && shellPtr != nullptr)
            shellPtr->state().focusedScene = c.a;
        return true;
    };
    gui::Shell shell(std::move(cfg));
    shellPtr = &shell;

    REQUIRE(shell.open("browse.setting"));
    REQUIRE(shell.topPopup() != nullptr);
    auto* sp = dynamic_cast<gui::SettingPopup*>(shell.topPopup());
    REQUIRE(sp != nullptr);

    REQUIRE(sp->focusedRow() == 0);
    CHECK_FALSE(sp->row(0).disabled);
    CHECK(sp->row(0).label == "PREVIEW MONITOR");
    CHECK(sp->row(0).current == 0);

    double now = 1000.0;
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush}, now += 50);

    CHECK(values.get("browse.previewMonitor", 0) == 1.0f);
    REQUIRE_FALSE(commands.empty());
    const auto& last = commands.back();
    CHECK(last.id == "browse.setting");
    CHECK(last.a == 4);
    CHECK(last.b == 1);
}

TEST_CASE("PR-BL08: browse.setting popup commits previewVolume clamped via spec and BrowseScreen respects ParamSource without shadowing",
          "[gui][popup][browse][pr-bl08]")
{
    class BrowseValues final : public gui::ParamSource
    {
    public:
        bool exposeSpecs = true;
        const gui::ColumnSpec* spec(std::string_view key) const override
        {
            if (! exposeSpecs)
                return nullptr;
            if (key == "browse.preview")
            {
                static constexpr gui::ColumnSpec kPrev {"PREVIEW", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f};
                return &kPrev;
            }
            if (key == "browse.previewVolume")
            {
                static constexpr gui::ColumnSpec kVol {"PREVIEW VOLUME", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f};
                return &kVol;
            }
            if (key == "browse.previewMonitor")
            {
                static constexpr gui::ColumnSpec kMon {"PREVIEW MONITOR", gui::ColumnSpec::Kind::Enum, 0.0f, 1.0f};
                return &kMon;
            }
            return nullptr;
        }
        float get(std::string_view key, std::uint16_t) const override
        {
            const auto it = vals.find(std::string(key));
            return it == vals.end() ? 0.0f : it->second;
        }
        void set(std::string_view key, std::uint16_t, float v) override
        {
            const auto* sp = spec(key);
            vals[std::string(key)] = sp != nullptr ? sp->clamp(v) : v;
        }
        std::map<std::string, float> vals;
    };

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    BrowseValues values;
    values.vals["browse.preview"] = 1.0f;
    values.vals["browse.previewVolume"] = 126.0f;
    values.vals["browse.previewMonitor"] = 0.0f;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    std::vector<gui::UiCommand> commands;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.commands = [&](const gui::UiCommand& c) {
        commands.push_back(c);
        return true;
    };
    gui::Shell shell(std::move(cfg));

    // Row 1 (PREVIEW VOLUME): stepping past 127 clamps cleanly to 127 in both ParamSource and browse.setting command.
    REQUIRE(shell.open("browse.setting"));
    auto* sp = dynamic_cast<gui::SettingPopup*>(shell.topPopup());
    REQUIRE(sp != nullptr);
    REQUIRE(sp->row(1).label == "PREVIEW VOLUME");
    CHECK_FALSE(sp->row(1).disabled);

    double now = 1000.0;
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 1}, now += 50);
    REQUIRE(sp->focusedRow() == 1);
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Turn, hal::Control::Selector, 10}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Press, hal::Control::SelectorPush}, now += 50);
    shell.dispatch({hal::ControlEvent::Kind::Release, hal::Control::SelectorPush}, now += 50);

    CHECK(values.get("browse.previewVolume", 0) == 127.0f);
    REQUIRE_FALSE(commands.empty());
    CHECK(commands.back().id == "browse.setting");
    CHECK(commands.back().a == 3);
    CHECK(commands.back().b == 127);

    // BrowseScreen reads browse.preview directly from ParamSource (no stale local shadowing).
    commands.clear();
    REQUIRE(shell.open("track.browse"));
    gui::DrawList dl;
    shell.frame(dl, now += 50);
    values.vals["browse.preview"] = 0.0f;
    // Rail item 1 is PREVIEW toggle ({104, 188 + 76, 160, 68}).
    const float px = 104.0f + 80.0f;
    const float py = 188.0f + 76.0f + 34.0f;
    for (const auto phase : {gui::touch::kDown, gui::touch::kUp})
    {
        hal::ControlEvent e;
        e.control = hal::Control::Screen;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.value = phase;
        e.x = static_cast<std::int16_t>(px / gui::touch::kToCanvas);
        e.y = static_cast<std::int16_t>(py / gui::touch::kToCanvas);
        shell.dispatch(e, now += 50);
    }
    CHECK(values.get("browse.preview", 0) == 1.0f);
    REQUIRE_FALSE(commands.empty());
    CHECK(commands.back().id == "browse.setting");
    CHECK(commands.back().a == 2);
    CHECK(commands.back().b == 1);
}
