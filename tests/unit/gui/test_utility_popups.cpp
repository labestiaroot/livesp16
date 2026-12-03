// gui/popups/UtilityPopups: the popups UTILITY, TOUCH STRIP SETTING and CONTROLLERS open by id. Each one reads its
// subject from the views and answers with the app's command (SELECT PARAMETER → ribbon.assignItem / deleteItem,
// DELETE, CHANNEL MAPPING RESET, REMOVE LOCATION, PROFILE, LOGICAL CONTROL); without its subject it opens a plain
// "Not available" message instead of an empty list.
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/widgets/Message.h"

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
