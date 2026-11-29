// A circular arc of round dots (v1 ui/widgets/ChannelStrip::arc): from angle a0 to a1 (radians, 0 = 3 o'clock,
// clockwise on the canvas) at radius r around (cx, cy), `width` lpx thick, one dot per 1.5 lpx of arc length. Used by
// the ring widgets (MIXER rings, the ⊘ NONE effect glyph, the MIDI port thumbnail).
#pragma once

#include "gui/render/DrawList.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace gui::draw
{
inline void arc(DrawList& dl, float cx, float cy, float r, float a0, float a1, float width, std::uint32_t c)
{
    if (a1 < a0)
        std::swap(a0, a1);
    const float len = (a1 - a0) * r, h = width * 0.5f;
    const int n = std::max(1, static_cast<int>(std::ceil(len / 1.5f)));
    for (int i = 0; i <= n; ++i)
    {
        const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(n);
        dl.fill({cx + r * std::cos(a) - h, cy + r * std::sin(a) - h, width, width}, c, h);
    }
}
} // namespace gui::draw
