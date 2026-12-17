#pragma once

#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"
#include "hal/Controls.h"

namespace gui::screens::xyfx
{
class XyFxBody final : public Widget
{
public:
    explicit XyFxBody(const BodyArgs& a) noexcept : host_(a.host) {}
    RectF bounds() const noexcept override { return {0.0f, 0.0f, 1280.0f, 768.0f}; }
    void build(DrawList&, const UiContext&) const override {}
    bool handle(const hal::ControlEvent&, UiContext&) override { return false; }

private:
    ScreenHost* host_ = nullptr;
};

std::unique_ptr<Widget> makeXyFx(const ScreenSpec&, const BodyArgs&);
} // namespace gui::screens::xyfx

namespace gui::screens
{
void registerXyFx(gui::ScreenRegistry&, gui::BodyRegistry&);
} // namespace gui::screens