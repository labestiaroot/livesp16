#include "gui/widgets/ListTable.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Scrollbar.h"

#include <algorithm>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kX = 224, kW = 1040;

float textW(const UiContext& ctx, TextStyleId s, std::string_view t)
{
    return ctx.measure ? ctx.measure(s, t) : 8.6f * static_cast<float>(t.size());
}

// 1.5 lpx line icons on a 20 lpx grid (browse.py folder_icon / file_icon).
void folderIcon(DrawList& dl, float x, float y, bool open, std::uint32_t c)
{
    if (open)
    {
        glyph::line(dl, x, y + 4, x + 7, y + 4, 1.5f, c);
        glyph::line(dl, x + 7, y + 4, x + 9, y + 6, 1.5f, c);
        glyph::line(dl, x + 9, y + 6, x + 18, y + 6, 1.5f, c);
        glyph::line(dl, x, y + 4, x, y + 17, 1.5f, c);
        glyph::line(dl, x, y + 17, x + 16, y + 17, 1.5f, c);
        glyph::line(dl, x + 16, y + 17, x + 19, y + 8, 1.5f, c);
        glyph::line(dl, x + 19, y + 8, x + 3, y + 8, 1.5f, c);
        glyph::line(dl, x + 3, y + 8, x, y + 17, 1.5f, c);
        return;
    }
    glyph::line(dl, x, y + 4, x + 7, y + 4, 1.5f, c);
    glyph::line(dl, x + 7, y + 4, x + 9, y + 6, 1.5f, c);
    glyph::line(dl, x + 9, y + 6, x + 19, y + 6, 1.5f, c);
    glyph::line(dl, x + 19, y + 6, x + 19, y + 17, 1.5f, c);
    glyph::line(dl, x + 19, y + 17, x, y + 17, 1.5f, c);
    glyph::line(dl, x, y + 17, x, y + 4, 1.5f, c);
}

void fileIcon(DrawList& dl, float x, float y, std::uint32_t c)
{
    glyph::line(dl, x + 2, y, x + 12, y, 1.5f, c);
    glyph::line(dl, x + 12, y, x + 17, y + 5, 1.5f, c);
    glyph::line(dl, x + 17, y + 5, x + 17, y + 20, 1.5f, c);
    glyph::line(dl, x + 17, y + 20, x + 2, y + 20, 1.5f, c);
    glyph::line(dl, x + 2, y + 20, x + 2, y, 1.5f, c);
    glyph::line(dl, x + 5, y + 12, x + 7, y + 8, 1.5f, c);
    glyph::line(dl, x + 7, y + 8, x + 9, y + 14, 1.5f, c);
    glyph::line(dl, x + 9, y + 14, x + 11, y + 9, 1.5f, c);
    glyph::line(dl, x + 11, y + 9, x + 13, y + 12, 1.5f, c);
}
} // namespace

int ListTable::scrollFor(int focused, int first, int count) noexcept
{
    const int maxFirst = std::max(0, count - kVisible);
    if (focused < 0)
        return std::clamp(first, 0, maxFirst);
    if (focused < first + 1)
        first = focused - 1;
    if (focused > first + kVisible - 2)
        first = focused - kVisible + 2;
    return std::clamp(first, 0, maxFirst);
}

void ListTable::drawRow(DrawList& dl, const UiContext& ctx, float ry, int zebra, const TreeRowModel& r, bool focused,
                        bool previewing)
{
    drawRow(dl, ctx, kPanel, ry, zebra, r, focused, previewing);
}

void ListTable::drawRow(DrawList& dl, const UiContext& ctx, RectF panel, float ry, int zebra, const TreeRowModel& r,
                        bool focused, bool previewing)
{
    const auto& p = ctx.palette;
    const float rx = panel.x, rw = panel.w;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill({rx, ry, rw, kRowH}, zebra % 2 == 0 ? p.surface2 : p.surface1);
    if (focused)
    {
        dl.fill({rx, ry, rw, kRowH}, p.accentWeak);
        dl.fill({rx, ry, 3, kRowH}, p.accent);
    }
    if (r.kind == TreeRowModel::Kind::Message)
    {
        dl.text(rx + rw / 2, ry + 22, Align::Centre, TextStyleId::Body, r.disabled ? p.text3 : p.text2, r.name);
        return;
    }
    const float ix = rx + 24 + 24 * static_cast<float>(r.level);
    if (r.level > 0)
    {
        draw::vline(dl, ix - 14, ry - (zebra == 0 ? 0 : 8), ry + 22, p.borderStrong);
        draw::hline(dl, ix - 14, ix - 4, ry + 22, p.borderStrong);
    }
    const auto style = focused ? TextStyleId::BodyStrong : TextStyleId::Body;
    if (r.kind == TreeRowModel::Kind::File)
    {
        fileIcon(dl, ix, ry + 12, r.assigned ? p.accent : p.text2);
        dl.text(ix + 28, ry + 22, Align::Left, style, r.assigned ? p.accent : (r.disabled ? p.text3 : p.text1), r.name);
        if (r.assigned)
            glyph::draw(dl, glyph::Kind::Check, rx + rw - 80 - 8, ry + 14, tk::sizeIconS, p.accent);
        if (focused && previewing)
            dl.text(ix + 28 + textW(ctx, style, r.name) + 16, ry + 22, Align::Left, TextStyleId::Caption, p.play,
                    "\xE2\x96\xB6 PREVIEW");
        if (! r.value.empty())
            dl.text(rx + rw * 0.5f, ry + 22, Align::Left, TextStyleId::Body, p.text2, r.value);
        if (r.usb)
            dl.text(rx + rw - 28, ry + 22, Align::Right, TextStyleId::Caption, p.text3, "USB");
        return;
    }
    const bool open = r.kind == TreeRowModel::Kind::OpenFolder;
    dl.text(ix - 2, ry + 22, Align::Right, TextStyleId::Body, p.text3, open ? "\xE2\x96\xBE" : "\xE2\x96\xB8");
    folderIcon(dl, ix + 2, ry + 11, open, p.text2);
    dl.text(ix + 32, ry + 22, Align::Left, style, r.disabled ? p.text3 : p.text1, r.name);
    if (! r.badge.empty())
    {
        const float bx = ix + 32 + textW(ctx, style, r.name) + 12, bw = textW(ctx, TextStyleId::Caption, r.badge) + 16;
        dl.fill({bx, ry + 11, bw, 22}, p.surface3, rad);
        dl.text(bx + bw / 2, ry + 23, Align::Centre, TextStyleId::Caption, p.text2, r.badge);
    }
}

void ListTable::draw(DrawList& dl, const UiContext& ctx, const ListTableModel& m, RectF panel)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const float rx = panel.x, rw = panel.w, hy = panel.y;
    const float rowY0 = hy + kHeaderH;
    const int vis = std::clamp(static_cast<int>((panel.h - kHeaderH) / kRowH), 1, kVisible);
    dl.fill(panel, p.surface1, rad);
    dl.fill({rx, hy, rw, kHeaderH}, p.surface2, rad);
    draw::hline(dl, rx, rx + rw, rowY0, p.borderStrong);
    dl.text(rx + 24, hy + kHeaderH * 0.5f, Align::Left, TextStyleId::Title, p.text1, m.title);
    dl.text(rx + rw - 24, hy + kHeaderH * 0.5f, Align::Right, TextStyleId::Caption, p.text2, m.sort);
    dl.text(rx + rw - 80, hy + kHeaderH * 0.5f, Align::Right, TextStyleId::Caption, p.text3, m.freeSpace);
    const int count = static_cast<int>(m.rows.size());
    for (int i = 0; i < vis; ++i)
    {
        const float ry = rowY0 + kRowH * static_cast<float>(i);
        const int k = m.first + i;
        if (k >= count)
        {
            dl.fill({rx, ry, rw, kRowH}, i % 2 == 0 ? p.surface2 : p.surface1);
            continue;
        }
        drawRow(dl, ctx, panel, ry, i, m.rows[static_cast<std::size_t>(k)], k == m.focused, m.previewing);
        if (k == m.loadingRow && m.loading >= 0) // inline load progress, never blocking (UID-686)
        {
            const float x0 = rx + 24 + 24 * static_cast<float>(m.rows[static_cast<std::size_t>(k)].level) + 28;
            const float barW = std::min(400.0f, rw - (x0 - rx) - 24.0f);
            dl.fill({x0, ry + 36, barW, 4}, p.surface3, 1);
            dl.fill({x0, ry + 36, std::max(4.0f, barW * std::min(1.0f, m.loading)), 4}, p.accent, 1);
        }
    }
    if (count > vis)
        Scrollbar::draw(dl, ctx, {rx + rw - 8, rowY0 + 4, 4, kRowH * static_cast<float>(vis) - 8},
                        {static_cast<float>(count), static_cast<float>(vis), static_cast<float>(m.first)});
    dl.stroke(panel, p.borderStrong, ctx.style.outlineWidth, rad);
}
} // namespace gui
