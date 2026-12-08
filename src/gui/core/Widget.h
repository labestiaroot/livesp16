// The component contract (v1 ui/widgets/Widget.h, 07-ui-design/components/): a component appends to a DrawList in
// canvas lpx, handles logical control events and reports when it must be redrawn. Components receive plain models
// (props) and callbacks, never feature objects (plan §12.2: no ShellApi*, UiState* or EngineFeeds* in a widget); every
// colour, size and duration comes from the theme tokens (UID-050).
#pragma once

#include "gui/render/DrawList.h"
#include "gui/theme/Theme.h"
#include "hal/Controls.h"

#include <functional>
#include <initializer_list>
#include <string_view>

namespace gui
{
// Measures text in canvas lpx (backed by the glyph atlas).
using TextMeasure = std::function<float(TextStyleId, std::string_view)>;

// The first of `styles` (largest first) in which `text` fits `maxW` lpx; the last one when none does (or without a
// measure). Large text where there is room, the smaller style before it would leave its box.
inline TextStyleId fitStyle(const TextMeasure& m, std::initializer_list<TextStyleId> styles, std::string_view text,
                            float maxW)
{
    if (m)
        for (const auto s : styles)
            if (m(s, text) <= maxW)
                return s;
    return *(styles.end() - 1);
}

// Focus and two-tap state of the current screen (UID-150…181).
struct FocusState
{
    std::string_view screen {};
    int focused = -1;        // focus ring index, −1 = none
    bool stripBound = false; // first tap bound the knob strip (two-tap model)
};

struct UiContext
{
    const tokens::Palette& palette;
    const TextMeasure& measure;
    double nowMs;
    FocusState& focus;
    const ThemeStyle& style = theme::defaultStyle();
};

class Widget
{
public:
    virtual ~Widget() = default;
    virtual RectF bounds() const noexcept = 0;
    virtual void build(DrawList&, const UiContext&) const = 0; // append only; no allocation after warm-up
    virtual bool handle(const hal::ControlEvent&, UiContext&) { return false; } // encoder, push, touch
    virtual bool dirty(double nowMs) const
    {
        (void) nowMs;
        return false;
    }
};
} // namespace gui
