// app/views/SystemArea: the views "utility" and "utility.touchStrip" and their commands. TOUCH STRIP SETTING's
// SELECT PARAMETER lists the catalogue's strip targets and assigns / deletes places in the project (undoable); MIDI
// channel mapping reset; the library locations preference (ADD LOCATION, REMOVE); AUDIO INTERFACE without an external
// audio host refuses. Without platform, MIDI or audio hosts the view shows its empty state. The strip's live marker,
// KEYBOARD MAP from the platform's bindings.
#include "app/SettingsValues.h"
#include "app/StripLive.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "hal/Input.h"
#include "hal/Platform.h"
#include "gui/screens/utility/UtilityView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace
{
using gui::screens::touchstrip::TouchStripView;
using gui::screens::utility::UtilityView;

struct Fixture
{
    edit::CommandBus bus;
    app::SettingsValues settings;
    app::AppContext context;
    app::UiRouter router;
    Fixture()
    {
        settings.attachProject(&bus);
        context.bus = &bus;
        context.settings = &settings;
        app::registerSystemArea(router, context);
    }
    const TouchStripView& strip() const
    {
        return *static_cast<const TouchStripView*>(router.view(gui::screens::touchstrip::kTouchStripView));
    }
    const UtilityView& utility() const
    {
        return *static_cast<const UtilityView*>(router.view(gui::screens::utility::kUtilityView));
    }
};
} // namespace

TEST_CASE("SystemArea: TOUCH STRIP SETTING assigns and deletes the USER places")
{
    Fixture f;
    const auto& v0 = f.strip();
    REQUIRE_FALSE(v0.targets.empty());
    for (const auto& t : v0.targets)
        CHECK(params::find(t.key)->has(params::kStripTarget));
    // Grouped: a group never comes back after another one started.
    for (std::size_t i = 1; i < v0.targets.size(); ++i)
        if (v0.targets[i].group != v0.targets[i - 1].group)
            for (std::size_t j = 0; j < i; ++j)
                CHECK(v0.targets[j].group != v0.targets[i].group);

    CHECK(f.router.command({"ribbon.selectPlace", 1, 3}));
    CHECK(f.strip().selectedSet == 1);
    CHECK(f.strip().selectedPlace == 3);

    const int pick = 0;
    const auto key = std::string(v0.targets[pick].key);
    CHECK(f.router.command({"ribbon.assignItem", 1, 0, pick}));
    CHECK(f.bus.project().ribbon.user[1][0].target == key);
    const auto& place = f.strip().user[1][0];
    CHECK(place.target == key);
    CHECK(place.path.find(std::string(v0.targets[pick].label)) != std::string::npos);
    CHECK_FALSE(f.router.command({"ribbon.assignItem", 1, 1, static_cast<int>(v0.targets.size())})); // no such target

    CHECK(f.router.command({"ribbon.deleteItem", 1, 0}));
    CHECK(f.strip().user[1][0].target.empty());
    f.bus.undo();
    CHECK(f.strip().user[1][0].target == key);

    // The live marker follows the strip's events.
    CHECK_FALSE(f.strip().contact);
    app::StripLive live;
    f.context.strip = &live;
    live.observe({hal::ControlEvent::Kind::Touch, hal::Control::Strip, 90});
    CHECK(f.strip().contact);
    CHECK(f.strip().position == 90);
    live.observe({hal::ControlEvent::Kind::Value, hal::Control::Strip, 200});
    CHECK(f.strip().position == 127);
    live.observe({hal::ControlEvent::Kind::Press, hal::Control::Play});
    live.observe({hal::ControlEvent::Kind::Release, hal::Control::Strip, 127});
    CHECK_FALSE(f.strip().contact);
}

TEST_CASE("SystemArea: MIDI channel mapping reset, library locations, the empty state")
{
    Fixture f;
    namespace sys = domain::system;
    const sys::MidiTarget in3 {false, sys::MidiField::Channel, 3};
    REQUIRE(sys::setMidiValue(f.bus, in3, 9));
    CHECK(f.router.command({"midi.resetChannels", 0}));
    CHECK(sys::midiValue(f.bus.project(), in3) != 9);

    const auto& u = f.utility();
    CHECK_FALSE(u.version.empty());
    CHECK(u.audioDevice.empty());     // no external audio host
    CHECK(u.interfaceState.empty());  // AUDIO DEVICE's interface rows hidden
    CHECK(u.midiPorts.empty());
    CHECK_FALSE(f.router.command({"audio.selectInterface", 1}));

    REQUIRE(u.addLocation);
    const auto here = std::filesystem::current_path().string();
    u.addLocation(here + "/");
    u.addLocation(here); // already listed
    u.addLocation("/no/such/folder/anywhere");
    CHECK(f.settings.list("library.locations") == std::vector<std::string> {here, "/no/such/folder/anywhere"});
    const auto& u2 = f.utility();
    CHECK(u2.savedLocations.size() == 2);
    REQUIRE(u2.libraryLocations.size() == 1); // the missing folder is not offered
    CHECK(u2.libraryLocations[0].path == here);
    CHECK(u2.libraryLocations[0].removable);

    CHECK(f.router.command({"library.selectLocation", 1}));
    CHECK(f.utility().selectedLocation == 1);
    CHECK(f.router.command({"library.removeLocation", 1}));
    CHECK(f.settings.list("library.locations") == std::vector<std::string> {here});
    CHECK(f.utility().selectedLocation == -1);
    CHECK_FALSE(f.router.command({"library.removeLocation", 4}));
}

namespace
{
// Two rows; capture binds "K" at once (the platform would wait for the key).
class FakeKeys final : public hal::KeyBindings
{
public:
    std::vector<Row> rows() const override
    {
        return {{hal::pad(1), padKey, padKey != "Z"}, {hal::Control::Play, "SPACE", false}};
    }
    bool capture(hal::Control c) override
    {
        capturing_ = c;
        return true;
    }
    void cancelCapture() override { capturing_ = hal::Control::Count; }
    hal::Control capturing() const override { return capturing_; }
    void reset(hal::Control c) override
    {
        if (c == hal::pad(1))
            padKey = "Z";
    }
    std::string save() const override { return {}; }
    void restore(std::string_view) override {}
    std::uint64_t revision() const noexcept override { return 0; }
    std::string padKey = "K";
    hal::Control capturing_ = hal::Control::Count;
};
} // namespace

TEST_CASE("SystemArea: KEYBOARD MAP from the platform's key bindings; CONTROLLERS without a controller layer")
{
    Fixture f;
    using gui::screens::controllers::KeyboardMapView;
    const auto map = [&] { return *static_cast<const KeyboardMapView*>(f.router.view("utility.keyboardMap")); };
    CHECK(map().rows.empty()); // no keyboard
    CHECK_FALSE(f.router.command({"keyboard.capture", 0}));
    CHECK_FALSE(f.router.command({"controllers.setRole", 0, 1}));
    CHECK(f.utility().controllers == -1);

    FakeKeys keys;
    f.context.keys = &keys;
    auto v = map();
    REQUIRE(v.rows.size() == 2);
    CHECK(v.rows[0].control == "pad.1");
    CHECK(v.rows[0].key == "K");
    CHECK(v.changed == 1);
    CHECK(v.capturing == -1);
    CHECK(f.router.command({"keyboard.capture", 1}));
    CHECK(map().capturing == 1);
    CHECK(f.router.command({"keyboard.cancel"}));
    CHECK(map().capturing == -1);
    CHECK(f.router.command({"keyboard.reset", 0}));
    CHECK(map().changed == 0);
    CHECK_FALSE(f.router.command({"keyboard.reset", 5}));
}

TEST_CASE("SystemArea: EXIT TO BOOTMENU visibility and system.exitBootmenu command")
{
    {
        Fixture f;
        CHECK_FALSE(f.utility().bootmenu);
        CHECK_FALSE(f.router.command({"system.exitBootmenu"}));
    }

    Fixture f;
    int exits = 0;
    f.context.exitToBootmenu = [&exits] { ++exits; };
    CHECK(f.utility().bootmenu);
    CHECK(f.router.command({"system.exitBootmenu"}));
    CHECK(exits == 1);
}

namespace
{
class FakeMidiSystem final : public hal::MidiSystem
{
public:
    std::vector<hal::MidiPortInfo> list() override { return {}; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string&) override
    {
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("none");
    }
    hal::UsbDeviceMode usbDeviceMode() const override { return mode; }
    base::Result<void> setUsbDeviceMode(hal::UsbDeviceMode next) override
    {
        if (! failReason.empty())
            return base::Result<void>::failure(failReason);
        mode = next;
        return {};
    }
    hal::UsbDeviceMode mode = hal::UsbDeviceMode::Midi;
    std::string failReason;
};

class MassStoragePlatform final : public hal::Platform
{
public:
    explicit MassStoragePlatform(hal::Platform& inner) : inner_(inner) {}
    std::string_view id() const noexcept override { return inner_.id(); }
    std::string describe() const override { return inner_.describe(); }
    hal::Capabilities caps() const noexcept override
    {
        auto c = inner_.caps();
        c.massStorage = allowMassStorage;
        return c;
    }
    const hal::BoardProfile& board() const noexcept override { return inner_.board(); }
    hal::Clock& clock() noexcept override { return inner_.clock(); }
    hal::AudioSystem& audio() noexcept override { return inner_.audio(); }
    hal::MidiSystem& midi() noexcept override { return midi_; }
    hal::Storage& storage() noexcept override { return inner_.storage(); }
    hal::Power& power() noexcept override { return inner_.power(); }
    hal::Sensors& sensors() noexcept override { return inner_.sensors(); }
    hal::SystemTuning& tuning() noexcept override { return inner_.tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return inner_.threadMap(); }

    FakeMidiSystem midi_;
    bool allowMassStorage = true;

private:
    hal::Platform& inner_;
};

class ToastSpyHost final : public gui::ScreenHost
{
public:
    bool open(std::string_view) override { return false; }
    void back() override {}
    void home() override {}
    void selectTrack(int) override {}
    void bindStrip(const gui::StripSpec*) override {}
    using gui::ScreenHost::showToast;
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return state_; }
    const gui::EngineFeeds& feeds() const override { return *feeds_; }
    gui::ParamSource& values() override { return *values_; }
    const gui::ScreenSpec& current() const override { return spec_; }

    std::vector<std::string> toasts;

private:
    gui::UiState state_;
    const gui::EngineFeeds* feeds_ = nullptr;
    gui::ParamSource* values_ = nullptr;
    gui::ScreenSpec spec_ {};
};
} // namespace

TEST_CASE("SystemArea: USB MASS STORAGE MODE visibility without duplicate system.massStorage command (DD-P1-05)")
{
    auto base = hal::createPlatform({{"clock", "virtual"}, {"display", "offscreen"}});
    REQUIRE(base.ok());
    MassStoragePlatform plat(*base.value());
    ToastSpyHost host;

    {
        Fixture f;
        CHECK_FALSE(f.utility().massStorage);
        CHECK_FALSE(f.router.hasCommand("system.massStorage"));
        CHECK_FALSE(f.router.command({"system.massStorage"}));
    }

    {
        Fixture f;
        f.context.platform = &plat;
        f.context.host = &host;
        CHECK(f.utility().massStorage);
        // Bootstrap.cpp is the sole SSOT owner of system.massStorage; SystemArea must not register it.
        CHECK_FALSE(f.router.hasCommand("system.massStorage"));
        CHECK_FALSE(f.router.command({"system.massStorage"}));
        CHECK(plat.midi_.mode == hal::UsbDeviceMode::Midi);
        CHECK(host.toasts.empty());
    }

    {
        // Fresh fixture so utilityView() does not return the cached snapshot from above.
        plat.allowMassStorage = false;
        Fixture f;
        f.context.platform = &plat;
        f.context.host = &host;
        CHECK_FALSE(f.utility().massStorage);
        CHECK_FALSE(f.router.hasCommand("system.massStorage"));
        CHECK_FALSE(f.router.command({"system.massStorage"}));
        CHECK(plat.midi_.mode == hal::UsbDeviceMode::Midi);
        CHECK(host.toasts.empty());
    }
}
