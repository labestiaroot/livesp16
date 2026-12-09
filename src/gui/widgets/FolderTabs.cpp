#include "gui/widgets/FolderTabs.h"

#include "gui/theme/Draw.h"

#include <algorithm>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
} // namespace

int FolderTabs::hitTest(const FolderTabsModel& m, float x, float y) noexcept
{
    const int n = static_cast<int>(m.tabs.size());
    for (int i = 0; i < n; ++i)
    {
        if (! m.tabs[static_cast<std::size_t>(i)].enabled)
            continue;
        const auto r = tabRect(m, i);
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
            return i;
    }
    return -1;
}

bool FolderTabs::isOnGrid(const FolderTabsModel& m) noexcept
{
    if (! L::onGrid(m.container) || ! L::onGrid(bodyRect(m)))
        return false;
    const int n = static_cast<int>(m.tabs.size());
    for (int i = 0; i < n; ++i)
        if (! L::onGrid(tabRect(m, i)))
            return false;
    return true;
}

void FolderTabs::draw(DrawList& dl, const UiContext& ctx, const FolderTabsModel& m)
{
    const auto& p = ctx.palette;
    const auto& style = ctx.style;
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusL));
    const float borderW = std::clamp(style.focusOutlineWidth, 1.5f, 2.5f);
    const float accentH = std::clamp(style.tabAccentHeight, 2.0f, 3.0f);
    const std::uint32_t bodyBg = m.bodyFill != 0 ? m.bodyFill : p.surface1;
    const int n = static_cast<int>(m.tabs.size());
    const RectF body = bodyRect(m);

    // 1. Inactive tabs sit recessed behind the body container's top border.
    for (int i = 0; i < n; ++i)
    {
        if (i == m.active)
            continue;
        const auto& tab = m.tabs[static_cast<std::size_t>(i)];
        const auto tr = tabRect(m, i);
        const float insetTop = 4.0f;
        const RectF recessed {tr.x, tr.y + insetTop, tr.w, std::max(0.0f, tr.h - insetTop)};
        const std::uint32_t fill = ! tab.enabled ? p.bg : (m.pressed == i ? p.surface3 : p.surface2);
        dl.fill(recessed, fill, rad);
        dl.stroke(recessed, p.border, std::clamp(style.outlineWidth, 1.0f, 2.0f), rad);
        const auto labelStyle =
            fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, tab.label, recessed.w - 12.0f);
        dl.text(recessed.x + recessed.w / 2, recessed.y + recessed.h / 2 + 1.0f, Align::Centre, labelStyle,
                tab.enabled ? p.text2 : p.text3, tab.label);
    }

    // 2. Main S1 body container with strong 2 lpx industrial border.
    dl.fill(body, bodyBg, rad);
    dl.stroke(body, p.borderStrong, borderW, rad);

    // 3. Active tab fuses seamlessly into the S1 container (no bottom divider line) with a 3 lpx top accent cap.
    if (m.active >= 0 && m.active < n)
    {
        const auto& tab = m.tabs[static_cast<std::size_t>(m.active)];
        const auto tr = tabRect(m, m.active);
        const std::uint32_t cap = tab.accentColour != 0 ? tab.accentColour : p.accent;

        // Extend down across the body container's top border so active tab & container share one continuous S1 surface.
        dl.fill({tr.x, tr.y, tr.w, tr.h + borderW + 1.0f}, bodyBg, rad);
        // Side walls in borderStrong joining seamlessly into the container's top border.
        dl.fill({tr.x, tr.y, borderW, tr.h + borderW}, p.borderStrong);
        dl.fill({tr.x + tr.w - borderW, tr.y, borderW, tr.h + borderW}, p.borderStrong);
        // Strong 3 lpx top accent bar across the active tab.
        dl.fill({tr.x, tr.y, tr.w, accentH}, cap);

        const auto labelStyle =
            fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, tab.label, tr.w - 12.0f);
        dl.text(tr.x + tr.w / 2, tr.y + (tr.h + accentH) / 2, Align::Centre, labelStyle,
                tab.enabled ? p.text1 : p.text3, tab.label);
    }
}
} // namespace gui
