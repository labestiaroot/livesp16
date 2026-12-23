// Unified device FX editor screen (`device.fx`): full-width EffectPanel body.
#include "gui/screens/Screens.h"
#include "gui/screens/effects/EffectPanel.h"

#include <memory>

namespace gui::screens
{
namespace
{
std::unique_ptr<Widget> makeEffectPanel(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<effects_detail::EffectPanel>(a, FxSlot::Fx1, false, true);
}
} // namespace

void registerEffects(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("EffectPanel", &makeEffectPanel);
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
