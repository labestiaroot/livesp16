#include "app/GuiHost.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/widgets/ListPopup.h"
#include "hal/Controls.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>

namespace
{
using gui::screens::FxSlot;

struct Panel
{
    edit::CommandBus bus;
    app::GuiHost host{bus, nullptr, ""};
    gui::Shell& shell = host.shell();
    gui::DrawList draw;
    double now = 1000;
    static constexpr int scene = 1, track = 4; // scene 2, track 5 in the UI

    void tap(int x, int y)
    {
        host.touch({hal::TouchEvent::Kind::Down, x, y}, ++now);
        host.touch({hal::TouchEvent::Kind::Up, x, y}, ++now);
    }

    void turn(int steps)
    {
        host.control({hal::ControlEvent::Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(steps)}, ++now);
    }

    void press(hal::Control control) { host.control({hal::ControlEvent::Kind::Press, control}, ++now); }

    void frame()
    {
        draw.clear();
        shell.frame(draw, now += 250);
    }

    bool shows(std::string_view label) const
    {
        return std::ranges::any_of(draw.commands(), [&](const auto& cmd)
                                   { return cmd.op == gui::DrawCmd::Op::Text && draw.textOf(cmd) == label; });
    }

    void open(FxSlot slot, model::EffectType type)
    {
        shell.state().scene = scene + 1;
        shell.selectTrack(track + 1);
        REQUIRE(domain::selectFxType(bus, static_cast<int>(slot), scene, track, type));
        const int scope = slot == FxSlot::Master ? static_cast<int>(gui::screens::DeviceScope::Master)
                          : slot == FxSlot::Send ? static_cast<int>(gui::screens::DeviceScope::SendA)
                                                 : static_cast<int>(gui::screens::DeviceScope::Track);
        const int unit = slot == FxSlot::Fx2 ? 1 : 0;
        REQUIRE(host.router().command({"device.openSlot", scope, unit, scene + 1}));
        REQUIRE(shell.current().id == "device.fx");
        frame();
    }

    const model::EffectSlot& effect(FxSlot slot) const
    {
        return domain::fxSlotOf(bus.project(), static_cast<int>(slot), scene, track);
    }

    gui::ListPopup& list()
    {
        auto* popup = dynamic_cast<gui::ListPopup*>(shell.topPopup());
        REQUIRE(popup != nullptr);
        return *popup;
    }
};

int panelPixel(float canvasCoord)
{
    return static_cast<int>(canvasCoord / gui::touch::kToCanvas);
}
} // namespace

TEST_CASE("Ducker SOURCE lists all tracks and edits the selected insert", "[app][fx][option-lists]")
{
    const auto slot = GENERATE(FxSlot::Fx1, FxSlot::Fx2);
    CAPTURE(static_cast<int>(slot));
    Panel p;
    p.open(slot, model::EffectType::Ducker);
    p.shell.state().tracks[0].name = "Kick";
    p.tap(205, 175); // SOURCE
    auto& list = p.list();
    REQUIRE(list.rowCount() == base::kTracks);
    CHECK(list.focusedItem() == Panel::track);
    p.frame();
    CHECK(p.shows("R02 T01 Kick"));
    CHECK(p.shows("R02 T02"));

    const auto bounds = list.bounds();
    const int gutter = panelPixel(bounds.right() - 8);
    const int first = panelPixel(bounds.y + gui::layout::popupTitleH + gui::layout::rowH / 2);
    const int last = panelPixel(bounds.bottom() - gui::layout::rowH / 2);
    p.tap(gutter, last);
    p.tap(gutter, last);
    CHECK(list.firstVisibleRow() == base::kTracks - gui::layout::listVisibleRows);
    p.tap(gutter, first);
    p.tap(gutter, first);
    CHECK(list.firstVisibleRow() == 0);
    p.tap(gutter, last);
    p.tap(gutter, last);
    p.tap(400, last - panelPixel(gui::layout::rowH)); // focus track 15
    p.tap(400, last);                                 // focus track 16
    CHECK(list.focusedItem() == base::kTracks - 1);
    CHECK(p.effect(slot).type1 == Panel::track);
    p.tap(400, last); // confirm
    REQUIRE(p.shell.popupDepth() == 0);
    CHECK(p.effect(slot).type1 == base::kTracks - 1);

    p.press(hal::Control::SelectorPush); // SOURCE still has focus
    REQUIRE(p.list().focusedItem() == base::kTracks - 1);
    p.turn(-1);
    p.press(hal::Control::Back);
    CHECK(p.effect(slot).type1 == base::kTracks - 1);
    REQUIRE(p.bus.undo());
    CHECK(p.effect(slot).type1 == Panel::track);

    p.press(hal::Control::SelectorPush);
    REQUIRE(p.list().focusedItem() == Panel::track);
    p.turn(-Panel::track);
    p.press(hal::Control::SelectorPush);
    REQUIRE(p.shell.popupDepth() == 0);
    CHECK(p.effect(slot).type1 == 0);
}

TEST_CASE("2 BAND EQ opens both band type lists in each FX slot", "[app][fx][option-lists]")
{
    const auto slot = GENERATE(FxSlot::Fx1, FxSlot::Fx2, FxSlot::Send, FxSlot::Master);
    const int band = GENERATE(0, 1);
    CAPTURE(static_cast<int>(slot), band);
    Panel p;
    p.open(slot, model::EffectType::ParametricEq2);
    const auto& eq = p.effect(slot);
    const int initial = band == 0 ? eq.type1 : eq.type2;
    p.tap(75 + 130 * band, 175); // band 1 or band 2 TYPE
    REQUIRE(p.list().rowCount() == 5);
    CHECK(p.list().focusedItem() == initial);
    p.frame();
    for (const auto label : {"HPF", "LPF", "PEAK", "HI-SHELF", "LO-SHELF"})
        CHECK(p.shows(label));
    const int selected = initial == 4 ? 0 : 4; // switch between HPF and LO-SHELF
    p.turn(selected - initial);
    p.press(hal::Control::SelectorPush);
    REQUIRE(p.shell.popupDepth() == 0);
    CHECK((band == 0 ? eq.type1 : eq.type2) == selected);
    p.press(hal::Control::SelectorPush);
    CHECK(p.list().focusedItem() == selected);
    p.press(hal::Control::Back);
    REQUIRE(p.bus.undo());
    CHECK((band == 0 ? eq.type1 : eq.type2) == initial);
}
