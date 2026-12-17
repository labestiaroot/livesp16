#include "gui/screens/xyfx/XyFxScreen.h"

#include <memory>

#include "gui/core/Layout.h"
#include "gui/screens/Screens.h"

namespace gui::screens::xyfx
{
std::unique_ptr<Widget> makeXyFx(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<XyFxBody>(a);
}
} // namespace gui::screens::xyfx

void registerXyFx(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("XyFx", &gui::screens::xyfx::makeXyFx);
    screens.add(ScreenSpec{.id = "xyfx",
                          .title = "XY FX",
                          .parent = "home",
                          .body = BodyTemplate::Full,
                          .contextBar = ContextBarKind::Menu,
                          .bodyComponent = "XyFx"});
}