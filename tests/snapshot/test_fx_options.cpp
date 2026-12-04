// The effect panel's list options (the Ducker's SOURCE TRACK 1 … 16): a tap on the option opens the list of its values
// with the current one focused, and a choice writes the parameter. No popup is registered per option key, so the panel
// builds the list itself. A catalogue enum stands in for the option here (the fixture knows the catalogue's keys only).
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/widgets/ListPopup.h"
#include "hal/Controls.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

namespace
{
void touch(snapshot::ShellFixture& fx, float x, float y)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(x / gui::touch::kToCanvas);
    e.y = static_cast<std::int16_t>(y / gui::touch::kToCanvas);
    e.value = gui::touch::kDown;
    fx.shell->dispatch(e, fx.now);
    e.value = gui::touch::kUp;
    fx.shell->dispatch(e, fx.now);
    fx.settle();
}
} // namespace

TEST_CASE("fx options: a list option opens its values and the choice is written", "[snapshot][fx]")
{
    snapshot::ShellFixture fx;
    gui::screens::FxSlotsView slots;
    auto& s = slots.slots[0];
    s.effect = "ducker";
    s.name = "DUCKER";
    s.options[1] = {"track.output", gui::screens::FxOptionView::Control::Selector, 1};
    slots.changes = 1;
    fx.views["fx.slots"] = &slots;
    const auto scope = fx.shell->state().trackScope();
    fx.values.set("track.output", scope, 3.0f);
    REQUIRE(fx.shell->open("track.fx1"));
    fx.settle();

    touch(fx, 24 + 208 + 96, 280); // option cell 1 (cell(1) in EffectScreens.cpp)
    auto* list = dynamic_cast<gui::ListPopup*>(fx.shell->topPopup());
    REQUIRE(list != nullptr);
    CHECK(list->rowCount() == 13); // every value of the parameter
    CHECK(list->focusedItem() == 3); // the current one

    hal::ControlEvent turn;
    turn.kind = hal::ControlEvent::Kind::Turn;
    turn.control = hal::Control::Selector;
    turn.value = 2;
    fx.shell->dispatch(turn, fx.now);
    list->choose();
    fx.settle();
    CHECK(fx.values.get("track.output", scope) == 5.0f);
    CHECK(fx.shell->popupDepth() == 0);
}
