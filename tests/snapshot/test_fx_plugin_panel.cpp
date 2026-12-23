// The effect panel for a PLUGIN slot (gui/screens/effects/EffectScreens.cpp, view "fx.plugin"; freesp16 PR #16's
// panel): the header names the hosted plug-in, or says PLUGIN UNAVAILABLE; the PAGE cell names the encoders' page and
// steps it; a plug-in with a screen gets EDITOR | SLOT MIX, and its EDITOR takes the selector and the touches in the
// screen's zone (scaled to the screen's pixels) while the header stays the panel's (SLOT MIX closes it). SELECT
// FX's PLUGIN opens SELECT EFFECT PLUGIN, whose choice is the command fx.pluginSelect. PRESETS (touch, or its focus
// slot after BYPASS) opens the tracks' PRESETS list over the slot's source; a load from it reaches that source.
#include "snapshot/Fixture.h"
#include "snapshot/Snapshot.h"

#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/plugin/PluginPresets.h"
#include "gui/widgets/PresetBrowser.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

struct Panel
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::DeviceSlotView dv;
    gui::screens::FxPluginView plugin;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> sent;
    std::deque<std::string> sentIds; // the ids of `sent` (string_views into these)
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    Panel()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        dv.scope = 2; // Track
        dv.rack = 0;
        dv.bus = 0;
        dv.unit = 0;
        dv.capacity = base::kTrackChainMax;
        dv.globalSlot = 0;
        dv.activeInMode = true;
        auto& s = dv.slot;
        s.effect = "plugin";
        s.name = "PLUGIN";
        s.visual = "meters";
        dv.changes = 1;
        views["fx.deviceSlot"] = &dv;
        views["fx.plugin"] = &plugin;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c)
        {
            sentIds.emplace_back(c.id);
            sent.push_back(c);
            sent.back().id = sentIds.back();
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~Panel() { shell.reset(); }
    Panel(const Panel&) = delete;
    Panel& operator=(const Panel&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void changed()
    {
        ++plugin.changes;
        settle();
    }
    void send(hal::ControlEvent e)
    {
        now += 1;
        shell->dispatch(e, now);
        settle();
    }
    void touch(float x, float y, std::int16_t phase)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        send({Kind::Touch, Control::Screen, phase, 0, 0, lx, ly});
    }
    void tap(float x, float y)
    {
        touch(x, y, gui::touch::kDown);
        touch(x, y, gui::touch::kUp);
    }
    const gui::DrawCmd* image() const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Image)
                return &c;
        return nullptr;
    }
    bool drew(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    const gui::UiCommand* last(std::string_view id) const
    {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it)
            if (it->id == id)
                return &*it;
        return nullptr;
    }
    std::size_t count(std::string_view id) const
    {
        return static_cast<std::size_t>(
            std::count_if(sent.begin(), sent.end(), [id](const auto& c) { return c.id == id; }));
    }
};
} // namespace

TEST_CASE("fx plugin panel: the header names the plug-in or says it is unavailable; the PAGE cell",
          "[snapshot][fx][plugin]")
{
    Panel p;
    REQUIRE(p.shell->open("device.fx"));
    p.settle();
    CHECK(p.drew("PLUGIN UNAVAILABLE")); // no plug-in loaded
    CHECK(p.drew("PLUGIN"));
    CHECK(p.drew("+ ADD"));
    CHECK(p.drew("DEL"));
    CHECK_FALSE(p.drew("EDITOR"));

    auto& v = p.plugin.device;
    v.name = "Stereo gain";
    v.loaded = true;
    v.page = "Main";
    v.pageIndex = 0;
    v.pageCount = 2;
    p.changed();
    CHECK(p.drew("Stereo gain"));
    CHECK_FALSE(p.drew("PLUGIN UNAVAILABLE"));
    CHECK(p.drew("TRACK 01 \xC2\xB7 SLOT 1/3"));
    CHECK(p.drew("PAGE"));
    CHECK(p.drew("Main  1/2"));
    CHECK_FALSE(p.drew("EDITOR"));
    p.tap(120, 270); // the PAGE cell
    const auto* page = p.last("device.plugin.page");
    REQUIRE(page != nullptr);
    CHECK(page->a == 0);
    CHECK(page->c == 1);
    // Rotary: SELECT FX → BYPASS → PRESETS → PAGE; push steps the page.
    p.send({Kind::Turn, Control::Selector, 17});
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(std::count_if(p.sent.begin(), p.sent.end(), [](const auto& c) { return c.id == "device.plugin.page"; }) == 2);

    v.loaded = false; // taken down (not installed after a rescan)
    p.changed();
    CHECK(p.drew("PLUGIN UNAVAILABLE"));
    CHECK(p.drew("Stereo gain"));
}

TEST_CASE("fx plugin panel: EDITOR | SLOT MIX; the EDITOR takes the screen's input", "[snapshot][fx][plugin]")
{
    Panel p;
    auto& v = p.plugin.device;
    v.name = "Screen fx";
    v.loaded = true;
    v.screen = true;
    v.page = "FILTER";
    v.pageCount = 1;
    p.changed();
    REQUIRE(p.shell->open("device.fx"));
    p.settle();
    CHECK(p.drew("EDITOR"));
    p.tap(1160, 270); // EDITOR
    const auto* open = p.last("device.plugin.editor");
    REQUIRE(open != nullptr);
    CHECK(open->c == 1);

    // The app opened it: the screen's zone, SLOT MIX to go back.
    v.editor = true;
    static const std::uint32_t pixels[780 * 285] = {};
    p.plugin.pixels = pixels;
    p.plugin.width = 780;
    p.plugin.height = 285;
    p.plugin.stride = 780;
    p.plugin.image = {pixels, 780, 285, 780, 1, {}};
    p.changed();
    CHECK(p.drew("SLOT MIX"));
    // The plug-in's picture in the screen's zone {16, 336, 1248, 312} at its own aspect ratio, as large as it fits
    // and centred (780 x 285 is taller than the zone: its full height, narrower); the touches below map from it.
    const auto* img = p.image();
    REQUIRE(img != nullptr);
    CHECK(img->image == &p.plugin.image);
    CHECK(img->rect.y == 336);
    CHECK(img->rect.h == 312);
    CHECK(img->rect.w == Catch::Approx(312.0f * 780.0f / 285.0f));
    CHECK(img->rect.x + img->rect.w / 2 == Catch::Approx(16.0f + 1248.0f / 2));
    const auto r = img->rect;
    CHECK_FALSE(p.drew("PAGE"));
    p.touch(r.x + r.w / 2, r.y + r.h / 2, gui::touch::kDown); // the screen's centre
    const auto* t = p.last("fx.plugin.touch");
    REQUIRE(t != nullptr);
    CHECK(t->a == 0);
    CHECK(std::abs(t->b - 390) <= 1);
    CHECK(std::abs(t->c - 142) <= 1);
    p.touch(r.x + r.w * 0.25f, r.y + r.h * 0.75f, gui::touch::kDrag); // the same scale both ways
    t = p.last("fx.plugin.touch");
    CHECK(std::abs(t->b - 195) <= 1);
    CHECK(std::abs(t->c - 214) <= 1);
    p.touch(16 + 1248, 336 + 312, gui::touch::kDrag); // clamped to the screen
    t = p.last("fx.plugin.touch");
    CHECK(t->a == 1);
    CHECK(t->b == 779);
    CHECK(t->c == 284);
    p.touch(16 + 1248, 336 + 312, gui::touch::kUp);
    CHECK(p.last("fx.plugin.touch")->a == 2);
    const auto touches = p.count("fx.plugin.touch");
    p.tap(r.x / 2 + 8, r.y + r.h / 2); // the band beside it is not the plug-in's
    CHECK(p.count("fx.plugin.touch") == touches);

    // A screen smaller than the zone: scaled up to its height, centred.
    static const std::uint32_t small[64 * 32] = {};
    p.plugin.pixels = small;
    p.plugin.width = 64;
    p.plugin.height = 32;
    p.plugin.stride = 64;
    p.plugin.image = {small, 64, 32, 64, 2, {}};
    p.changed();
    img = p.image();
    REQUIRE(img != nullptr);
    CHECK(img->rect.h == 312);
    CHECK(img->rect.w == Catch::Approx(624.0f));
    CHECK(img->rect.x == Catch::Approx(328.0f));
    p.touch(img->rect.x + img->rect.w / 4, img->rect.y + img->rect.h / 2, gui::touch::kDown);
    t = p.last("fx.plugin.touch");
    CHECK(t->b == 16);
    CHECK(t->c == 16);
    p.touch(img->rect.x + img->rect.w / 4, img->rect.y + img->rect.h / 2, gui::touch::kUp);
    p.send({Kind::Turn, Control::Selector, -2});
    const auto* sel = p.last("fx.plugin.selector");
    REQUIRE(sel != nullptr);
    CHECK(sel->a == 0);
    CHECK(sel->b == -2);
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.last("fx.plugin.selector")->a == 1);
    p.tap(600, 148); // the header is still the panel's: no touch for the plug-in there
    CHECK(p.last("fx.plugin.touch")->a == 2);

    p.tap(1160, 270); // SLOT MIX
    const auto* close = p.last("device.plugin.editor");
    REQUIRE(close != nullptr);
    CHECK(close->c == 0);
}

TEST_CASE("fx plugin panel: SELECT FX's PLUGIN opens SELECT EFFECT PLUGIN; its choice is fx.pluginSelect",
          "[snapshot][fx][plugin][popup]")
{
    Panel p;
    static constexpr gui::popups::FxChoice kInserts[] = {
        {"NONE", "none"}, {"CHORUS", "chorus"}, {"PLUGIN", "ext", true, true}};
    static constexpr gui::popups::FxPluginChoice kPlugins[] = {{"test.mono", "Mono gain", "test"},
                                                               {"test.stereo", "Stereo gain", "test"}};
    gui::popups::FxSelectView grid{kInserts, {}, {}, {0, 0, 0, 0}};
    gui::popups::FxPluginSelectView list;
    list.plugins = kPlugins;
    list.deviceCurrent = 1;
    p.views["fx.select"] = &grid;
    p.views["fx.pluginSelect"] = &list;
    REQUIRE(p.shell->open("device.fx"));
    p.settle();
    REQUIRE(p.shell->open("fx.select"));
    p.settle();
    p.send({Kind::Turn, Control::Selector, 2}); // NONE → CHORUS → PLUGIN
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(p.last("fx.select") == nullptr); // PLUGIN is not chosen in the grid
    CHECK(p.drew("SELECT EFFECT PLUGIN"));
    CHECK(p.drew("Mono gain \xC2\xB7 test"));
    CHECK(p.drew("Stereo gain \xC2\xB7 test"));
    p.send({Kind::Turn, Control::Selector, -1}); // from the current (Stereo gain) up to Mono gain
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* chosen = p.last("device.pluginSelect");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->a == 2);
    CHECK(chosen->b == 0);
    CHECK(chosen->c == 0);
}

TEST_CASE("fx plugin panel: SELECT EFFECT PLUGIN opened while the scan runs lists the plug-ins once it has finished",
          "[snapshot][fx][plugin][popup]")
{
    Panel p;
    static constexpr gui::popups::FxPluginChoice kPlugins[] = {{"test.mono", "Mono gain", "test"}};
    gui::popups::FxPluginSelectView list;
    list.scanning = true;
    list.deviceCurrent = -1;
    p.views["fx.pluginSelect"] = &list;
    REQUIRE(p.shell->open("device.fx"));
    p.settle();
    REQUIRE(p.shell->open("fx.pluginSelect"));
    p.settle();
    CHECK(p.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    CHECK_FALSE(p.drew("Mono gain \xC2\xB7 test"));
    // The scan finishes: the open list shows what it found.
    list.plugins = kPlugins;
    list.scanning = false;
    CHECK(p.shell->dirty(p.now + 1));
    p.settle();
    CHECK_FALSE(p.drew("SCANNING FOR PLUG-INS\xE2\x80\xA6"));
    CHECK(p.drew("Mono gain \xC2\xB7 test"));
    CHECK_FALSE(p.shell->dirty(p.now + 1000));
    p.send({Kind::Turn, Control::Selector, 1}); // NONE → Mono gain
    p.send({Kind::Press, Control::SelectorPush, 1});
    const auto* chosen = p.last("device.pluginSelect");
    REQUIRE(chosen != nullptr);
    CHECK(chosen->a == 2);
    CHECK(chosen->b == 0);
    CHECK(chosen->c == 0);
    CHECK(p.shell->popupDepth() == 0);
}

namespace
{
// A slot's presets as the app lists them: one user preset and INIT.
struct FxDemoPresets final : gui::screens::PluginPresetSource
{
    std::vector<gui::screens::PluginPresetItem> items{
        {"Loud", gui::screens::PluginPresetItem::Kind::User, false},
        {"INIT (parameter defaults)", gui::screens::PluginPresetItem::Kind::Init, false}};
    std::uint64_t token = 7;
    std::vector<std::string> calls;
    bool list(std::vector<gui::screens::PluginPresetItem>& out, std::uint64_t& t) override
    {
        out = items;
        t = ++token;
        calls.push_back("list");
        return true;
    }
    bool info(gui::PresetInfo& out) const override
    {
        out.target = "DEMO";
        out.name = "Soft Pad";
        out.origin = gui::PresetKind::Factory;
        return true;
    }
    std::string validateName(std::string_view) const override { return {}; }
    Saved save(std::uint64_t, const std::string&, bool, std::string&) override { return Saved::Done; }
    bool load(std::uint64_t t, std::size_t index, std::string&) override
    {
        calls.push_back("load " + std::to_string(index) + " " + std::to_string(t));
        return true;
    }
};
} // namespace

TEST_CASE("fx plugin panel: PRESETS opens the plug-in's presets over the slot's source",
          "[snapshot][fx][plugin][presets]")
{
    Panel p;
    FxDemoPresets fx1, send;
    auto& v = p.plugin.device;
    v.name = "Stereo gain";
    v.loaded = true;
    v.presets.source = &fx1;
    p.plugin.slots[2].presets.source = &send;
    p.changed();
    REQUIRE(p.shell->open("device.fx"));
    p.settle();
    CHECK(p.drew("PRESETS"));
    p.tap(952, 270); // PRESETS: the browser over the slot's source
    CHECK(fx1.calls == std::vector<std::string>{"list"});
    CHECK(send.calls.empty());
    auto* browser = dynamic_cast<gui::PresetBrowser*>(p.shell->topPopup());
    REQUIRE(browser != nullptr);
    p.settle();
    CHECK(p.drew("PRESETS \xC2\xB7 DEMO"));
    CHECK(p.drew("Loud"));
    CHECK(p.drew("INIT (parameter defaults)"));
    CHECK(p.drew("SAVE AS\xE2\x80\xA6"));
    CHECK(browser->selectedItem() == 0);             // no current preset: the first
    p.send({Kind::Press, Control::SelectorPush, 1}); // loads Loud; the browser stays to audition
    REQUIRE(fx1.calls.size() == 3);
    CHECK(fx1.calls[1] == "load 0 8");
    CHECK(fx1.calls[2] == "list");
    CHECK(p.shell->popupDepth() == 1);
    p.send({Kind::Press, Control::Back, 1});
    CHECK(p.shell->popupDepth() == 0);

    // Rotary: after PRESETS focus (15), step +16 clamps back to PRESETS (pageCount == 0, screen == false).
    p.settle();
    p.send({Kind::Turn, Control::Selector, 16});
    p.send({Kind::Press, Control::SelectorPush, 1});
    CHECK(fx1.calls.back() == "list");
    CHECK(dynamic_cast<gui::PresetBrowser*>(p.shell->topPopup()) != nullptr);

    // No plug-in host (no source): nothing to browse. Not a PLUGIN slot: no PRESETS.
    Panel q;
    q.plugin.device.name = "Stereo gain";
    q.changed();
    REQUIRE(q.shell->open("device.fx"));
    q.settle();
    q.touch(952, 270, gui::touch::kDown); // (the toast, before the up's frames time it out)
    CHECK(q.shell->popupDepth() == 0);
    CHECK(q.drew("Nothing here has presets"));
    q.touch(952, 270, gui::touch::kUp);
    Panel r;
    r.dv.slot.effect = "chorus";
    r.dv.slot.name = "CHORUS";
    ++r.dv.changes;
    REQUIRE(r.shell->open("device.fx"));
    r.settle();
    CHECK_FALSE(r.drew("PRESETS"));
}
