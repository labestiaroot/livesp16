#include "gui/widgets/Button.h"

#include "gui/theme/Draw.h"

#include <algorithm>

namespace gui
{
namespace tk = ::gui::tokens;

void Button::draw(DrawList& dl, const UiContext& ctx, RectF r, const ButtonModel& m)
{
    const auto& p = ctx.palette;
    const auto& style = ctx.style;
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    const bool primary = m.style == ButtonStyle::Primary && ! m.disabled;
    const auto fill = m.disabled ? p.surface1 : (primary ? p.accent : (m.pressed ? p.surface3 : p.surface2));
    dl.fill(r, fill, rad);
    const auto border = m.disabled ? p.border : (primary ? p.accent : (m.pressed ? p.borderStrong : p.borderStrong));
    dl.stroke(r, border, m.pressed || primary ? style.focusOutlineWidth : style.outlineWidth, rad);
    const auto ink =
        m.disabled ? p.text3 : (primary ? p.onAccent : (m.style == ButtonStyle::Destructive ? p.rec : p.text1));
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2 + 1;
    if (m.line2.empty())
        dl.text(cx, cy, Align::Centre, TextStyleId::Label, ink, m.label);
    else
    {
        dl.text(cx, cy - 9, Align::Centre, TextStyleId::Label, ink, m.label);
        dl.text(cx, cy + 9, Align::Centre, TextStyleId::Label, ink, m.line2);
    }
    if (m.focused)
        draw::focusRing(dl, p, r, rad);
}

RectF hitArea(RectF v) noexcept
{
    const float min = tk::sizeHitMin;
    const float w = std::max(v.w, min), h = std::max(v.h, min);
    return {v.x - (w - v.w) / 2, v.y - (h - v.h) / 2, w, h};
}
} // namespace gui
