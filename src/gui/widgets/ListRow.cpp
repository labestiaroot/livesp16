#include "gui/widgets/ListRow.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"

namespace gui
{
namespace tk = ::gui::tokens;

void ListRow::draw(DrawList& dl, const UiContext& ctx, RectF r, const ListRowModel& m)
{
    const auto& p = ctx.palette;
    const float cy = r.y + r.h / 2;
    if (m.header)
    {
        dl.fill(r, p.surface3);
        dl.text(r.x + tk::space[4], cy, Align::Left, TextStyleId::Caption, p.text2, m.label);
        return;
    }
    dl.fill(r, m.zebra % 2 == 0 ? p.surface2 : p.surface1);
    if (m.focused)
    {
        dl.fill(r, p.accentWeak);
        dl.fill({r.x, r.y, 3, r.h}, p.accent);
    }
    const auto ink = m.disabled ? p.text3 : (m.current ? p.accent : p.text1);
    dl.text(r.x + m.labelX + m.indent, cy, Align::Left, m.focused ? TextStyleId::BodyStrong : TextStyleId::Body, ink,
            m.label);
    const float vx = r.x + (m.valueX >= 0 ? m.valueX : r.w / 2);
    if (m.editing)
    {
        const RectF cell{vx - 8, r.y + 4, r.x + r.w - (vx - 8) - 8, r.h - 8};
        dl.fill(cell, p.surface1, tk::radiusS);
        dl.stroke(cell, p.accent, 1.5f, tk::radiusS);
        dl.text(cell.x + 16, cy, Align::Centre, TextStyleId::Title, p.accent, "\xE2\x80\xB9");
        dl.text(cell.x + 40, cy, Align::Left, TextStyleId::BodyStrong, p.text1, m.value);
        dl.text(cell.x + cell.w - 16, cy, Align::Centre, TextStyleId::Title, p.accent, "\xE2\x80\xBA");
    }
    else if (! m.value.empty())
        dl.text(vx, cy, Align::Left, TextStyleId::Body, m.disabled ? p.text3 : p.text2, m.value);
    if (m.current)
        glyph::draw(dl, glyph::Kind::Check, r.x + r.w - 32 - 10, cy - 10, 20, p.accent);
    else if (m.opens)
        dl.text(r.x + r.w - 24, cy, Align::Centre, TextStyleId::Title, p.text3, "\xE2\x80\xBA");
}
} // namespace gui
