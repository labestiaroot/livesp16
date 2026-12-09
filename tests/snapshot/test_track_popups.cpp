// The Track area's popups (gui/popups/TrackScreenPopups.cpp) in the real shell: each id opens; the lists show the
// app's views (GRID SLICE's count, the LFO destinations, ADD PARAMETER's free slots) and their choices become the
// UiCommands the app's Track area handles; the enum lists write their parameter.
#include "snapshot/Fixture.h"

#include "gui/popups/PluginSelectView.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/SettingPopup.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <string>
#include <vector>

namespace
{
struct PopupFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent; // "id a b c"
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    PopupFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~PopupFixture() { shell.reset(); }
    PopupFixture(const PopupFixture&) = delete;
    PopupFixture& operator= (const PopupFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void selector(hal::ControlEvent::Kind kind, int value = 0)
    {
        hal::ControlEvent e;
        e.kind = kind;
        e.control = kind == hal::ControlEvent::Kind::Turn ? hal::Control::Selector : hal::Control::SelectorPush;
        e.value = static_cast<std::int16_t>(value);
        shell->dispatch(e, now);
        settle();
    }
    gui::ListPopup* list() { return dynamic_cast<gui::ListPopup*>(shell->topPopup()); }
};
} // namespace

TEST_CASE("track popups: every id the Track screens open is registered and opens", "[popups]")
{
    PopupFixture fx;
    for (const std::string_view id : {"scale.type", "midi.scale.type", "lfo.shape", "env.setting", "lfo.setting",
                                      "slice.grid", "lfo.destination", "motion.addParameter", "browse.filterType",
                                      "browse.setting", "sampling.discard", "sampling.editList",
                                      "sampling.saveSelection"})
    {
        INFO(id);
        REQUIRE(fx.shell->open(id));
        fx.settle();
        CHECK(fx.shell->popupDepth() == 1);
        fx.shell->back();
        fx.settle();
        CHECK(fx.shell->popupDepth() == 0);
    }
}

TEST_CASE("track popups: GRID SLICE asks before discarding edited points, then sends slice.setCount", "[popups]")
{
    PopupFixture fx;
    gui::screens::SliceView slices;
    slices.gridCount = 16;
    fx.views["slices"] = &slices;
    REQUIRE(fx.shell->open("slice.grid"));
    fx.settle();
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 3); // 16
    fx.selector(hal::ControlEvent::Kind::Turn, 1);
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "slice.setCount 0 32 0");

    slices.edited = 0b110; // two moved points: the question first
    REQUIRE(fx.shell->open("slice.grid"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, -1);
    fx.selector(hal::ControlEvent::Kind::Press);
    CHECK(fx.sent.size() == 1);
    REQUIRE(fx.shell->popupDepth() == 1); // "Reset 2 moved slice points?"
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // CANCEL → RESET
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "slice.setCount 0 8 0");
}

TEST_CASE("track popups: DESTINATION and ADD PARAMETER choose through the app's commands", "[popups]")
{
    PopupFixture fx;
    const std::vector<gui::screens::LfoTarget> targets {{"NONE", -1}, {"PITCH", 7}, {"VOLUME", 3}};
    gui::screens::LfoTargetsView lfo;
    lfo.targets = targets;
    lfo.current = 1;
    lfo.none = false;
    fx.views["lfo.targets"] = &lfo;
    REQUIRE(fx.shell->open("lfo.destination"));
    fx.settle();
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 1);
    fx.selector(hal::ControlEvent::Kind::Turn, 1);
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "lfo.setDestination 0 3 0");

    const std::vector<gui::screens::MotionSlot> slots {{0, "track.volume", "MIXER"}, {4, "playback.pitch", "PLAYBACK"}};
    gui::screens::MotionView motion;
    motion.slots = slots;
    motion.lanes = 1; // VOLUME has a lane: only PITCH is offered
    fx.views["motion"] = &motion;
    REQUIRE(fx.shell->open("motion.addParameter"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "motion.addLane 0 4 0");
}

TEST_CASE("track popups: SCALE writes its parameter, the leave question sends DISCARD", "[popups]")
{
    PopupFixture fx;
    REQUIRE(fx.shell->open("scale.type"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, 2);
    fx.selector(hal::ControlEvent::Kind::Press);
    CHECK(fx.values.get("scale.type", fx.shell->state().trackScope()) == 2.0f);

    REQUIRE(fx.shell->open("sampling.discard"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // CANCEL → DISCARD
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "sampling.discard 0 0 0");
}

TEST_CASE("track popups: SAVE SELECTION proposes a name and sends it on the command id", "[popups]")
{
    PopupFixture fx;
    REQUIRE(fx.shell->open("sampling.saveSelection"));
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    fx.selector(hal::ControlEvent::Kind::Press); // the primary: SAVE & REPLACE
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "sampling.saveSelection.SELECTION 0 0 1");
}

TEST_CASE("track popups: SELECT PLUGIN lists NONE and the scanned instruments, then sends plugin.select", "[popups]")
{
    PopupFixture fx;
    const std::vector<gui::popups::PluginChoice> plugins {{"org.a.bass", "Bass", "A"}, {"org.b.pad", "Pad", ""}};
    gui::popups::PluginSelectView view;
    view.plugins = plugins;
    view.current = 1;
    view.currentName = "Pad";
    fx.views["plugin.select"] = &view;
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 2); // NONE, Bass · A, Pad
    fx.selector(hal::ControlEvent::Kind::Turn, -1);
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "plugin.select 0 0 0");

    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, -5);
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "plugin.select 0 0 -1"); // NONE

    // Nothing found (or still scanning): NONE and a row that cannot be chosen.
    view.plugins = {};
    view.current = -1;
    view.folder = "/data/Plugins";
    REQUIRE(fx.shell->open("plugin.select"));
    fx.settle();
    bool hint = false;
    for (const auto& c : fx.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && fx.dl.textOf(c) == "NO .CLAP PLUG-INS IN /data/Plugins")
            hint = true;
    CHECK(hint);
    CHECK(fx.list()->focusedItem() == 0); // NONE: the hint row is not a choice
}

TEST_CASE("track menu: a PLUGIN track shows its instrument and SELECT PLUGIN", "[popups][trackmenu]")
{
    PopupFixture fx;
    const std::vector<gui::popups::PluginChoice> plugins {{"org.b.pad", "Pad", ""}};
    gui::popups::PluginSelectView view;
    view.plugins = plugins;
    view.current = 0;
    view.currentName = "Pad";
    fx.views["plugin.select"] = &view;
    fx.values.set("track.type", fx.shell->state().trackScope(), 4);
    REQUIRE(fx.shell->open("track.menu"));
    fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : fx.dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(fx.dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("PLUGIN INSTRUMENT"));
    CHECK(has("Pad"));
    CHECK(has("SELECT PLUGIN"));
    CHECK(has("DEVICE CHAIN  (0/6)"));
    CHECK(has("+ ADD FX"));
    CHECK(has("PLUG"));
    // Opened with the focus on SELECT PLUGIN: a push opens the list.
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.list() != nullptr);
    CHECK(fx.list()->focusedItem() == 1);
}

TEST_CASE("track popups: GRID SLICE AUTO SLICE and playback.sampleEdit send slice.auto and sample.* commands",
          "[popups][c26]")
{
    PopupFixture fx;
    gui::screens::SliceView slices;
    slices.gridCount = 16;
    fx.views["slices"] = &slices;

    // 1. Clean grid: AUTO SLICE row (last item, index 6) sends slice.auto immediately.
    REQUIRE(fx.shell->open("slice.grid"));
    fx.settle();
    REQUIRE(fx.list() != nullptr);
    fx.selector(hal::ControlEvent::Kind::Turn, 3); // 16 -> 32 -> 64 -> AUTO SLICE
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 1);
    CHECK(fx.sent[0] == "slice.auto 0 0 50");

    // 2. Edited points present: asks "AUTO SLICE" confirmation before sending slice.auto.
    slices.edited = 0b10;
    REQUIRE(fx.shell->open("slice.grid"));
    fx.settle();
    fx.selector(hal::ControlEvent::Kind::Turn, 3);
    fx.selector(hal::ControlEvent::Kind::Press);
    CHECK(fx.sent.size() == 1);
    REQUIRE(fx.shell->popupDepth() == 1);
    fx.selector(hal::ControlEvent::Kind::Turn, 1); // CANCEL -> AUTO SLICE
    fx.selector(hal::ControlEvent::Kind::Press);
    REQUIRE(fx.sent.size() == 2);
    CHECK(fx.sent[1] == "slice.auto 0 0 50");

    // 3. playback.sampleEdit opens and triggers sample.trim .. sample.reverse when track has a sample.
    gui::WaveOverview ov;
    gui::screens::SampleViews sv;
    sv.tracks[0].overview = &ov;
    sv.tracks[0].frames = 1000;
    fx.views["samples"] = &sv;

    const std::string_view expected[5] = {"sample.trim 0 0 0", "sample.normalize 0 0 0", "sample.fadeIn 0 0 0",
                                          "sample.fadeOut 0 0 0", "sample.reverse 0 0 0"};
    for (int row = 0; row < 5; ++row)
    {
        fx.sent.clear();
        REQUIRE(fx.shell->open("playback.sampleEdit"));
        fx.settle();
        REQUIRE(dynamic_cast<gui::SettingPopup*>(fx.shell->topPopup()) != nullptr);
        if (row > 0)
            fx.selector(hal::ControlEvent::Kind::Turn, row);
        fx.selector(hal::ControlEvent::Kind::Press);
        REQUIRE(fx.sent.size() == 1);
        CHECK(fx.sent[0] == expected[row]);
        if (fx.shell->popupDepth() > 0)
        {
            fx.shell->back();
            fx.settle();
        }
    }
}
