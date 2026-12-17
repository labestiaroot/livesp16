#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"

#include <memory>

namespace gui::screens::xyfx
{
std::unique_ptr<Widget> makeXyFx(const ScreenSpec&, const BodyArgs&);
} // namespace gui::screens::xyfx

namespace gui::screens
{
void registerXyFx(gui::ScreenRegistry&, gui::BodyRegistry&);
} // namespace gui::screens