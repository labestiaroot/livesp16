// app/ControllerProfiles + app/ControllerHost: MIDI controllers drive the logical controls (UI-130…136). The
// profiles' bindings (pads with the pad response and trim, relative and absolute encoders, buttons, the strip,
// realtime transport); a port set to CONTROLLER on the CONTROLLERS page is tapped (its input leaves the engine's MIDI
// IN), its messages arrive as hal::ControlEvents; MIDI LEARN binds a message to a control; the settings persist.
#include "app/ControllerHost.h"
#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/utility/UtilityView.h"
#include "platform/shared/midi/LoopbackMidi.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

namespace
{
namespace ctl = app::controllers;
using Kind = hal::ControlEvent::Kind;

midi::TapMessage msg(std::initializer_list<std::uint8_t> bytes)
{
    midi::TapMessage m;
    for (auto b : bytes)
        m.bytes[m.size++] = b;
    return m;
}

std::vector<hal::ControlEvent> feed(ctl::Mapper& m, std::initializer_list<std::uint8_t> bytes)
{
    std::vector<hal::ControlEvent> out;
    m.map(msg(bytes), hal::kSourceMidi, out);
    return out;
}

class FakeMidi final : public hal::MidiSystem
{
public:
    void add(std::string id, std::string name)
    {
        hal::MidiPortInfo p;
        p.id = std::move(id);
        p.name = std::move(name);
        p.input = p.output = true;
        infos.push_back(p);
        ++changes;
    }
    std::vector<hal::MidiPortInfo> list() override { return infos; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string& id) override
    {
        for (const auto& p : infos)
            if (p.id == id)
                return std::unique_ptr<hal::MidiPort>(std::make_unique<platform::shared::LoopbackMidiPort>(p));
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("MIDI port not found", id);
    }
    std::uint64_t changeCount() noexcept override { return changes; }
    std::vector<hal::MidiPortInfo> infos;
    std::uint64_t changes = 0;
};
} // namespace

TEST_CASE("controller profiles: pads, encoders, buttons, the strip, realtime")
{
    const auto* generic = ctl::findProfile("generic-16-8");
    const auto* reference = ctl::findProfile("reference-sampler-midi-out");
    REQUIRE(generic != nullptr);
    REQUIRE(reference != nullptr);
    CHECK(ctl::builtinProfiles().size() == 2);

    ctl::Mapper m;
    m.setProfile(generic);
    auto e = feed(m, {0x99, 37, 100}); // channel 10, pad 2
    REQUIRE(e.size() == 1);
    CHECK(e[0].kind == Kind::Press);
    CHECK(e[0].control == hal::pad(2));
    CHECK(e[0].value == 100); // LINEAR, neutral sensitivity
    CHECK(feed(m, {0x99, 37, 90}).empty()); // already down
    e = feed(m, {0x89, 37, 0});
    REQUIRE(e.size() == 1);
    CHECK(e[0].kind == Kind::Release);
    CHECK(feed(m, {0x90, 37, 100}).empty()); // channel 1: not this profile's

    e = feed(m, {0xB9, 71, 1});
    REQUIRE(e.size() == 1);
    CHECK(e[0].kind == Kind::Turn);
    CHECK(e[0].control == hal::knob(2));
    CHECK(e[0].value == 1);
    CHECK(feed(m, {0xB9, 71, 126})[0].value == -2);
    e = feed(m, {0xB9, 77, 2}); // MAIN VOLUME: relative × 8 on an absolute control
    CHECK(e[0].kind == Kind::Value);
    CHECK(e[0].value == 16);

    CHECK(feed(m, {0xB9, 115, 127})[0].kind == Kind::Press);
    CHECK(feed(m, {0xB9, 115, 127}).empty());
    CHECK(feed(m, {0xB9, 115, 0})[0].kind == Kind::Release);
    CHECK(feed(m, {0x99, 53, 64})[0].control == hal::Control::Back);

    e = feed(m, {0xE9, 0, 0x50}); // pitch bend off centre: the strip is touched
    REQUIRE(e.size() == 1);
    CHECK(e[0].kind == Kind::Touch);
    CHECK(e[0].value == 0x50);
    CHECK(feed(m, {0xE9, 0, 0x60})[0].kind == Kind::Value);
    CHECK(feed(m, {0xE9, 0, 0x40})[0].kind == Kind::Release); // centre

    // The pad response: threshold, curve, FIXED, trim.
    m.setResponse({3, 16, 8, 100});
    CHECK(feed(m, {0x99, 36, 40}).empty()); // below PAD THRESHOLD 16
    m.setResponse({7, 1, 8, 77});
    CHECK(feed(m, {0x99, 36, 5})[0].value == 77);
    feed(m, {0x89, 36, 0});
    m.setResponse({0, 1, 8, 100}); // HARD 3
    const int hard = feed(m, {0x99, 36, 64})[0].value;
    feed(m, {0x89, 36, 0});
    CHECK(hard < 64);
    m.setResponse({});
    m.setTrim(0, 5);
    CHECK(feed(m, {0x99, 36, 64})[0].value == 69);

    // Reference profile: any channel, absolute CCs by difference, realtime transport.
    ctl::Mapper r;
    r.setProfile(reference);
    CHECK(feed(r, {0x93, 61, 100})[0].control == hal::pad(2));
    CHECK(feed(r, {0xB0, 7, 40}).empty()); // the first value only sets the reference
    e = feed(r, {0xB0, 7, 43});
    REQUIRE(e.size() == 1);
    CHECK(e[0].control == hal::knob(3));
    CHECK(e[0].value == 3);
    e = feed(r, {0xFA});
    REQUIRE(e.size() == 2);
    CHECK(e[0].control == hal::Control::Play);
    CHECK(e[0].kind == Kind::Press);
    CHECK(e[1].kind == Kind::Release);

    // Learnt bindings win over the profile.
    ctl::Learned l;
    REQUIRE(ctl::learnable(msg({0xB0, 7, 9}), l));
    CHECK(ctl::describe(l) == "CC 7  CH 1");
    r.setLearned({ctl::bindingOf(l, hal::Control::Rec)});
    CHECK(feed(r, {0xB0, 7, 127})[0].control == hal::Control::Rec);
    CHECK(feed(r, {0xB1, 7, 50}).size() == 1); // channel 2: still the profile's (enc.3)
    CHECK_FALSE(ctl::learnable(msg({0x80, 36, 0}), l));
}

TEST_CASE("ControllerHost: a CONTROLLER port is tapped and drives the logical controls; MIDI LEARN; persistence")
{
    FakeMidi system;
    system.add("loop:pads", "Pads");
    app::EngineHost engine(2, 0, 44100.0);
    base::threads::ThreadMap map;
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::MidiHost midi(system, engine, map, settings, &bus);
    std::vector<hal::ControlEvent> events;
    auto host = std::make_unique<app::ControllerHost>(&midi, settings);
    app::AppContext context;
    context.bus = &bus;
    context.settings = &settings;
    context.midi = &midi;
    context.controllers = host.get();
    app::UiRouter router;
    app::registerSystemArea(router, context);
    double now = 0;
    const auto step = [&] {
        host->frame([&](const hal::ControlEvent& e) { events.push_back(e); });
        midi.frame(now += 16);
        engine.engine().processBlock();
    };
    const auto view = [&] {
        return *static_cast<const gui::screens::controllers::ControllersView*>(
            router.view(gui::screens::controllers::kControllersView));
    };
    const auto waitFor = [&](std::size_t count) {
        const auto until = base::os::monotonicNs() + 2'000'000'000;
        while (events.size() < count && base::os::monotonicNs() < until)
        {
            step();
            base::os::sleepForNs(1'000'000);
        }
    };
    step();
    auto v = view();
    REQUIRE(v.ports.size() == 1);
    CHECK(v.ports[0].name == "Pads");
    CHECK(v.ports[0].connected);
    CHECK_FALSE(v.ports[0].controller); // AUTO = instrument
    CHECK(v.connected == 0);
    CHECK(v.profiles.size() == 2);
    CHECK_FALSE(router.command({"controllers.startLearn", 0})); // not a controller

    REQUIRE(router.command({"controllers.setRole", 0, 1}));
    REQUIRE(router.command({"controllers.setThreshold", 0, 2}));
    step();
    step(); // the port re-attached with its tap
    CHECK(midi.tapped() == 1u);
    v = view();
    CHECK(v.ports[0].controller);
    CHECK(v.ports[0].threshold == 2);
    CHECK(v.connected == 1);
    CHECK(static_cast<const gui::screens::utility::UtilityView*>(router.view("utility"))->controllers == 1);

    const std::uint8_t hit[] = {0x99, 36, 100};
    REQUIRE(midi.ports().port(0)->write(hit) == 3);
    waitFor(1);
    REQUIRE(events.size() == 1);
    CHECK(events[0].control == hal::pad(1));
    CHECK(events[0].kind == Kind::Press);
    CHECK(events[0].source == hal::kSourceMidi);
    CHECK(view().ports[0].lastVelocity == events[0].value);

    // MIDI LEARN: CC 20 → play.
    REQUIRE(router.command({"controllers.startLearn", 0}));
    CHECK(view().learn == gui::screens::controllers::ControllersView::Learn::Waiting);
    const std::uint8_t cc[] = {0xB0, 20, 127};
    REQUIRE(midi.ports().port(0)->write(cc) == 3);
    for (int k = 0; k < 200 && view().learn != gui::screens::controllers::ControllersView::Learn::Captured; ++k)
    {
        step();
        base::os::sleepForNs(1'000'000);
    }
    v = view();
    REQUIRE(v.learn == gui::screens::controllers::ControllersView::Learn::Captured);
    CHECK(v.learnedText == "CC 20  CH 1");
    const auto play = std::find(v.logicalControls.begin(), v.logicalControls.end(), "play");
    REQUIRE(play != v.logicalControls.end());
    REQUIRE(router.command({"controllers.assignLearned", static_cast<int>(play - v.logicalControls.begin())}));
    CHECK(view().learn == gui::screens::controllers::ControllersView::Learn::Waiting); // keeps learning
    CHECK(router.command({"controllers.cancelLearn"}));
    CHECK(view().ports[0].profileName.find("LEARNED") != std::string::npos);
    events.clear();
    REQUIRE(midi.ports().port(0)->write(cc) == 3);
    waitFor(1);
    REQUIRE_FALSE(events.empty());
    CHECK(events[0].control == hal::Control::Play);

    // The settings are preferences: a new host reads them back.
    REQUIRE(router.command({"controllers.setProfile", 0, 2}));
    context.controllers = nullptr;
    host = std::make_unique<app::ControllerHost>(&midi, settings);
    const auto ports = host->ports();
    REQUIRE(ports.size() == 1);
    CHECK(ports[0].role == app::ControllerHost::Role::Controller);
    CHECK(ports[0].response.threshold == 2);
    CHECK(ports[0].profile == "reference-sampler-midi-out");
    REQUIRE(ports[0].learned.size() == 1);
    CHECK(ports[0].learned[0].control == hal::Control::Play);
}
