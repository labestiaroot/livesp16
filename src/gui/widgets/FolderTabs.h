// FolderTabs (PR-D2 D-18, ADR-TWL-06): real hardware/Chrome container folder tabs on a strict 4 lpx grid.
// Draws an S1 content container with strong 2 lpx industrial border, recessed inactive tabs behind the container's top
// border, and the active tab fused seamlessly with the S1 body fill (no bottom divider beneath the active tab) topped
// by a 3 lpx accent cap. Zero heap allocations per frame.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace gui
{
struct FolderTabItem
{
    std::string_view label {};
    std::uint32_t accentColour = 0; // 0 = palette.accent
    bool enabled = true;
};

struct FolderTabsModel
{
    RectF container {};        // full outer rect (tab row at top + container body below), 4 lpx aligned
    float tabHeight = 40.0f;   // tab bar height (multiple of 4 lpx)
    float tabWidth = 0.0f;     // > 0 = fixed width per tab (multiple of 4); 0 = auto equal width across tabStripW
    float tabStripW = 0.0f;    // > 0 = left-aligned tab strip width (leaves rightSlotRect for actions); 0 = full width
    float tabGap = 4.0f;       // horizontal gap between tabs (multiple of 4 lpx)
    std::span<const FolderTabItem> tabs {};
    int active = 0;            // 0-based active tab index
    int pressed = -1;          // 0-based pressed tab index, -1 = none
    std::uint32_t bodyFill = 0; // 0 = palette.surface1
};

class FolderTabs final : public Widget
{
public:
    FolderTabs() noexcept = default;
    explicit FolderTabs(FolderTabsModel m) noexcept : model_(m) {}

    FolderTabsModel& model() noexcept { return model_; }
    const FolderTabsModel& model() const noexcept { return model_; }
    void set(const FolderTabsModel& m) noexcept { model_ = m; }

    RectF bounds() const noexcept override { return model_.container; }
    void build(DrawList& dl, const UiContext& ctx) const override { draw(dl, ctx, model_); }

    static constexpr RectF bodyRect(const FolderTabsModel& m) noexcept
    {
        const float th = m.tabHeight > 0.0f ? m.tabHeight : 40.0f;
        const float bh = m.container.h > th ? m.container.h - th : 0.0f;
        return {m.container.x, m.container.y + th, m.container.w, bh};
    }

    static constexpr RectF tabRect(const FolderTabsModel& m, int index) noexcept
    {
        const int n = static_cast<int>(m.tabs.size());
        if (n <= 0 || index < 0 || index >= n)
            return {};
        const float th = m.tabHeight > 0.0f ? m.tabHeight : 40.0f;
        const float stripW = (m.tabStripW > 0.0f && m.tabStripW <= m.container.w) ? m.tabStripW : m.container.w;
        const float gap = m.tabGap >= 0.0f ? m.tabGap : 0.0f;
        float w = m.tabWidth;
        if (w <= 0.0f)
        {
            const float avail = stripW - gap * static_cast<float>(n - 1);
            w = layout::floor4(avail > 0.0f ? avail / static_cast<float>(n) : 0.0f);
        }
        const float x = m.container.x + (w + gap) * static_cast<float>(index);
        // Last auto-sized tab absorbs any 4 lpx remainder so the strip aligns flush with stripW.
        if (m.tabWidth <= 0.0f && index == n - 1)
        {
            const float right = m.container.x + stripW;
            if (right > x)
                w = layout::floor4(right - x);
        }
        return {x, m.container.y, w, th};
    }

    static constexpr RectF rightSlotRect(const FolderTabsModel& m) noexcept
    {
        const float th = m.tabHeight > 0.0f ? m.tabHeight : 40.0f;
        if (m.tabStripW <= 0.0f || m.tabStripW >= m.container.w)
            return {};
        return {m.container.x + m.tabStripW, m.container.y, m.container.w - m.tabStripW, th};
    }

    static int hitTest(const FolderTabsModel& m, float x, float y) noexcept;
    static bool isOnGrid(const FolderTabsModel& m) noexcept;
    static void draw(DrawList& dl, const UiContext& ctx, const FolderTabsModel& m);

    int hitTest(float x, float y) const noexcept { return hitTest(model_, x, y); }

private:
    FolderTabsModel model_ {};
};
} // namespace gui
