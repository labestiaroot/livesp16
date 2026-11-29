// The SOURCE button: the input in use as a small control that opens the SOURCE picker (gui/popups/SourcePicker.h).
// Reused where a screen offers its source: LIVE SAMPLING's rail item.
//
//   tall (h ≥ 56, a rail item)   SOURCE                ˅      the caption, the chevron
//                                [USB] USB 3/4                the side's tag (INT / USB), the short source text
//   short (a chip)               [USB] USB 3/4  ˅
// A source the running devices lack is in the warn colour with ⚠ (its stroke too); disabled = 45 % (a take records);
// focused = the focus ring (the rotary's rail focus).
#pragma once

#include "gui/core/Widget.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"

#include <cstdio>
#include <string_view>

namespace gui::popups
{
struct SourceButtonModel
{
    int code = kSourceLine;
    SourceUse use = SourceUse::Thru;
    bool present = true; // the running devices deliver it
    bool enabled = true;
    bool focused = false;
};

inline void drawSourceButton(DrawList& dl, const UiContext& ctx, const RectF& r, const SourceButtonModel& m)
{
    namespace tk = ::gui::tokens;
    const auto& p = ctx.palette;
    const auto measure = [&](TextStyleId s, std::string_view t)
    { return ctx.measure ? ctx.measure(s, t) : 8.0f * static_cast<float>(t.size()); };
    const auto dim = [&](std::uint32_t c) { return m.enabled ? c : theme::withOpacity(c, 0.45f); };
    const bool usb = sourceDevice(m.code) == SourceDevice::External;
    char value[24];
    const int n = sourceShort(m.code, value, sizeof value, m.use);
    const std::string_view text(value, static_cast<std::size_t>(n < 0 ? 0 : n));
    const std::string_view tag = usb ? "USB" : "INT";
    const float tagW = measure(TextStyleId::Caption, tag) + 12;

    dl.fill(r, p.surface2, tk::radiusS);
    dl.stroke(r, m.present ? p.borderStrong : p.warn, 1, tk::radiusS);
    const bool tall = r.h >= 56;
    const float x0 = r.x + 12;
    const float cy = tall ? r.y + r.h - 24 : r.y + r.h / 2; // the value line
    if (tall)
    {
        dl.text(x0, r.y + 20, Align::Left, TextStyleId::Caption, dim(p.text2), "SOURCE");
        glyph::draw(dl, glyph::Kind::ChevronDown, r.right() - 26, r.y + 12, tk::sizeIconS, dim(p.text2));
    }
    float x = x0;
    dl.fill({x, cy - 8, tagW, 16}, usb ? p.accentWeak : p.surface3, tk::radiusXs);
    dl.text(x + tagW / 2, cy, Align::Centre, TextStyleId::Caption, dim(usb ? p.accent : p.text2), tag);
    x += tagW + 8;
    if (! m.present)
    {
        glyph::draw(dl, glyph::Kind::Caution, x, cy - 8, tk::sizeIconS, dim(p.warn));
        x += 22;
    }
    dl.text(x, cy, Align::Left, TextStyleId::BodyStrong, dim(m.present ? p.text1 : p.warn), text);
    if (! tall)
        glyph::draw(dl, glyph::Kind::ChevronDown, r.right() - 24, cy - 8, tk::sizeIconS, dim(p.text2));
    if (m.focused)
        draw::focusRing(dl, p, r, tk::radiusS);
}

// The width a short button needs for `code` (its tag, ⚠, text, chevron).
inline float sourceButtonWidth(const UiContext& ctx, const SourceButtonModel& m)
{
    const auto measure = [&](TextStyleId s, std::string_view t)
    { return ctx.measure ? ctx.measure(s, t) : 8.0f * static_cast<float>(t.size()); };
    char value[24];
    const int n = sourceShort(m.code, value, sizeof value, m.use);
    const std::string_view tag = sourceDevice(m.code) == SourceDevice::External ? "USB" : "INT";
    return 12 + measure(TextStyleId::Caption, tag) + 12 + 8 + (m.present ? 0.0f : 22.0f) +
           measure(TextStyleId::BodyStrong, std::string_view(value, static_cast<std::size_t>(n < 0 ? 0 : n))) + 8 +
           16 + 12;
}
} // namespace gui::popups
