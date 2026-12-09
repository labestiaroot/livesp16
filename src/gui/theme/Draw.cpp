#include "gui/theme/Draw.h"

#include "gui/theme/Glyphs.h"

namespace gui::draw
{
void panel(DrawList& dl, const tk::Palette& p, const ThemeStyle& style, RectF r)
{
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusL));
    const float borderW = std::max(style.focusOutlineWidth, static_cast<float>(tk::elevation2Border));
    // Elevation 2: crisp drop shadow + rigid surface-1 body + strong 2 lpx industrial border (PR-D2 D-18).
    dl.fill({r.x - 1, r.y + tk::elevation2OffsetY - 1, r.w + 2, r.h + 2},
            theme::withOpacity(tk::elevation2Shadow, (p.bg >> 24) / 255.0f), rad);
    dl.fill(r, p.surface1, rad);
    dl.stroke(r, p.borderStrong, borderW, rad);
}

void panel(DrawList& dl, const tk::Palette& p, RectF r)
{
    panel(dl, p, theme::defaultStyle(), r);
}

void titleBand(DrawList& dl, const tk::Palette& p, const ThemeStyle& style, RectF r, float bandH,
               std::string_view title, bool centred, bool close, bool hairline)
{
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusL));
    dl.fill({r.x, r.y, r.w, bandH}, p.surface2, rad);
    if (rad > 0.0f)
        dl.fill({r.x, r.y + bandH - rad, r.w, rad}, p.surface2);
    // Rigid 2 lpx top accent cap strip on modal/dialog title band for instant Pioneer hierarchy.
    dl.fill({r.x, r.y, r.w, std::clamp(style.tabAccentHeight, 2.0f, 3.0f)}, p.accent);
    if (hairline)
        dl.fill({r.x, r.y + bandH - 1.0f, r.w, 1.5f}, p.borderStrong);
    const float cy = r.y + bandH / 2;
    if (centred)
        dl.text(r.x + r.w / 2, cy, Align::Centre, TextStyleId::Title, p.text1, title);
    else
        dl.text(r.x + tk::space[5], cy, Align::Left, TextStyleId::Title, p.text1, title);
    if (close) // ✕ centred at x + w − 28 (a 44 × 44 hit area around it)
        glyph::draw(dl, glyph::Kind::Close, r.x + r.w - 28 - 12, cy - 12, tk::sizeIcon, p.text2);
}

void titleBand(DrawList& dl, const tk::Palette& p, RectF r, float bandH, std::string_view title, bool centred,
               bool close, bool hairline)
{
    titleBand(dl, p, theme::defaultStyle(), r, bandH, title, centred, close, hairline);
}

void captionLine(DrawList& dl, const tk::Palette& p, float x, float y, float w, std::string_view caption,
                 float captionW, std::uint32_t background)
{
    hline(dl, x, x + w, y, p.border);
    const float cw = captionW + 20;
    dl.fill({x + w / 2 - cw / 2, y - 8, cw, 16}, background);
    dl.text(x + w / 2, y, Align::Centre, TextStyleId::Caption, p.text2, caption);
}
} // namespace gui::draw
