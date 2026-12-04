// RailItem (components/controls.md "RailItem"; UID-004, 03-layout-grid.md "Rail"): a Button, Toggle or OptionSelector
// at rail size 192 × 108 (compact rail of five: 192 × 84, dense rail of six: 192 × 72; a narrower template rail: its width), placed from a ScreenSpec's RailItemSpec. Fewer items leave the
// bottom empty; nothing stretches.
#pragma once

#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace gui
{
struct RailItemState
{
    bool on = false, disabled = false, pressed = false, focused = false;
    bool destructive = false;   // Button: a destructive action (DELETE…): the label in the alert colour
    std::string_view value{};   // Option: current value text
    std::uint32_t onColour = 0; // Toggle: semantic LED colour (0 = accent)
};

class RailItem final : public Widget
{
public:
    RailItem(const RailItemSpec* spec = nullptr, int index = 0, std::size_t count = 4, float width = 192) noexcept
        : spec_(spec), index_(index), count_(count), width_(width)
    {
    }
    const RailItemSpec* spec() const noexcept { return spec_; }
    RailItemState& state() noexcept { return state_; }
    const RailItemState& state() const noexcept { return state_; }
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;

private:
    const RailItemSpec* spec_;
    int index_;
    std::size_t count_; // the rail's items (layout::railItemOf)
    float width_; // the template's rail width (layout::bodyRects(…).rail.w)
    RailItemState state_;
};
} // namespace gui
