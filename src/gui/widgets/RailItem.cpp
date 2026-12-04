#include "gui/widgets/RailItem.h"

#include "gui/core/Layout.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/OptionSelector.h"
#include "gui/widgets/Toggle.h"

namespace gui
{
RectF RailItem::bounds() const noexcept
{
    return layout::railItemOf(index_, count_, width_);
}

void RailItem::build(DrawList& dl, const UiContext& ctx) const
{
    if (spec_ == nullptr || spec_->label.empty()) // an empty label is a hole (ui/shell/RailOwner.h)
        return;
    const auto r = bounds();
    switch (spec_->kind)
    {
    case RailItemSpec::Kind::Button:
        Button::draw(dl, ctx, r,
                     {spec_->label, state_.destructive ? ButtonStyle::Destructive : ButtonStyle::Plain, state_.disabled,
                      state_.pressed, state_.focused});
        break;
    case RailItemSpec::Kind::Toggle:
        Toggle::draw(dl, ctx, r,
                     {spec_->label, state_.on, state_.disabled, state_.pressed, state_.focused, state_.onColour});
        break;
    case RailItemSpec::Kind::Option:
        OptionSelector::draw(dl, ctx, r, {spec_->label, state_.value, state_.disabled, state_.pressed, state_.focused});
        break;
    }
}
} // namespace gui
