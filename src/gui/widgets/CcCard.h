// CcCard (07-ui-design/screens/midi-track.md "MIDI CC1 / CC2", UID-803/806/807): one of six 200 × 344 cards
// over the knob columns (x 20 + 208·i, y 152) — caption PARAMETERn, an inner surface-1 panel with the CC number
// (`CC #7`, value-s) and the controller's name in up to two title lines; the ACTIVE toggle 200 × 88 at y 512 (LED
// accent); focused = accent ring + corner triangle (a second tap / SHIFT + push opens the CC NUMBER list); locked on a
// held step = `mod` outline. An inactive card's knob column is `text-3` but stays editable (the screen's StripOwner).
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"

#include <cstdint>
#include <string_view>

namespace gui
{
struct CcCardModel
{
    int index = 0;                    // 0–5 (the knob column)
    int cc = -1;                      // the CC number, −1 = a fixed message (Pitch Bend, After Touch)
    std::string_view name1 {}, name2 {}; // the controller's name lines
    bool active = false, focused = false, locked = false;
};

class CcCard
{
public:
    // The card from the content top, the toggle 16 below it and 32 above the content bottom (both follow contentH).
    static constexpr float kToggleY = layout::contentBottom - 120, kCardH = kToggleY - 16 - layout::contentTop;
    static constexpr RectF card(int i) noexcept
    {
        return {20 + 208 * static_cast<float>(i), layout::contentTop, 200, kCardH};
    }
    static constexpr RectF toggle(int i) noexcept { return {20 + 208 * static_cast<float>(i), kToggleY, 200, 88}; }
    static constexpr RectF cardIn(RectF area, int i) noexcept
    {
        constexpr float kGap = 8.0f, kToggleH = 80.0f;
        const float w = layout::floor4((area.w - 5.0f * kGap) / 6.0f);
        const float ch = area.h - kToggleH - 16.0f;
        return {area.x + (w + kGap) * static_cast<float>(i), area.y, w, ch};
    }
    static constexpr RectF toggleIn(RectF area, int i) noexcept
    {
        constexpr float kGap = 8.0f, kToggleH = 80.0f;
        const float w = layout::floor4((area.w - 5.0f * kGap) / 6.0f);
        return {area.x + (w + kGap) * static_cast<float>(i), area.y + area.h - kToggleH, w, kToggleH};
    }
    static void draw(DrawList&, const UiContext&, const CcCardModel&);
    static void drawIn(DrawList&, const UiContext&, const CcCardModel&, RectF area);
    // The standard controller names (MIDI 1.0 control change list) split in two lines; empty for unnamed numbers.
    static void nameOf(int cc, std::string_view& line1, std::string_view& line2) noexcept;
};
} // namespace gui
