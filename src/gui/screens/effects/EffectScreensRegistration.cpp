// The effect screens (screens/effects.md "Layout"; 03-ui/screens.md UI-260…268; v1 ui/screens/effects and
// ui/widgets/EffectPanel): FX1 / FX2 insert pages under TRACK MENU, each a full-width EffectPanel body.
#include "gui/screens/Screens.h"
#include "gui/screens/effects/EffectPanel.h"
#include "gui/screens/mixer/MixerView.h"

#include <memory>

namespace gui::screens
{
namespace effects_detail
{
} // namespace effects_detail

namespace
{
std::unique_ptr<Widget> makeEffectPanel(const ScreenSpec& s, const BodyArgs& a)
{
    using namespace effects_detail;
    if (s.id == "device.fx")
        return std::make_unique<EffectPanel>(a, FxSlot::Fx1, false, true);
    if (s.id == "mixer.busFx" && a.host != nullptr) // the page MIXER asked for ("mixer.busPage"), else the last shown
    {
        if (const auto* v = a.host->viewAs<MixerView>("mixer"))
        {
            a.host->state().sessionMemory.effects.busPage = v->busPage == 1 ? FxSlot::Master : FxSlot::Send;
            a.host->state().sessionMemory.effects.sendB = v->busPage == 2;
        }
    }
    const auto slot = s.id == "track.fx2" ? FxSlot::Fx2 : s.id == "mixer.busFx"
                          ? (a.host != nullptr ? a.host->state().sessionMemory.effects.busPage : FxSlot::Send)
                          : FxSlot::Fx1;
    const bool sendB = s.id == "mixer.busFx" && (a.host != nullptr ? a.host->state().sessionMemory.effects.sendB : false);
    return std::make_unique<EffectPanel>(a, slot, sendB, false);
}
} // namespace

void registerEffects(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("EffectPanel", &makeEffectPanel);
    screens.add(ScreenSpec{.id = "track.fx1",
                           .title = "FX1",
                           .parent = "track.menu",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"FX1", {}}});
    screens.add(ScreenSpec{.id = "track.fx2",
                           .title = "FX2",
                           .parent = "track.menu",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::TrackContext,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"FX2", {}}});
    screens.add(ScreenSpec{.id = "mixer.busFx",
                           .title = "MASTER/SEND FX",
                           .parent = "mixer",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"SEND FX", {}}});
    screens.add(ScreenSpec{.id = "device.fx",
                           .title = "DEVICE CHAIN FX",
                           .parent = "home",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "EffectPanel",
                           .strip = {"DEVICE", {}}});
}
} // namespace gui::screens
