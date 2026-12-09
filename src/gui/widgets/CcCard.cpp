#include "gui/widgets/CcCard.h"

#include "gui/theme/Draw.h"
#include "gui/widgets/ModuleCard.h"

#include <algorithm>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
struct Name
{
    int cc;
    std::string_view a, b;
};
// The MIDI 1.0 control change names the cards show (a subset; others read `Controller`; instrument profiles
// replace them later, UID-810).
constexpr Name kNames[] = {{0, "Bank", "Select"},        {1, "Modulation", {}},       {2, "Breath", "Controller"},
                           {4, "Foot", "Controller"},    {5, "Portamento", "Time"},   {6, "Data", "Entry"},
                           {7, "Channel", "Volume"},     {8, "Balance", {}},          {10, "Pan", {}},
                           {11, "Expression", {}},       {12, "Effect", "Control 1"}, {13, "Effect", "Control 2"},
                           {64, "Sustain", "Pedal"},     {65, "Portamento", {}},      {66, "Sostenuto", {}},
                           {67, "Soft", "Pedal"},        {68, "Legato", {}},          {69, "Hold 2", {}},
                           {70, "Sound", "Variation"},   {71, "Harmonic", "Intensity"}, {72, "Release", "Time"},
                           {73, "Attack", "Time"},       {74, "Brightness", {}},      {75, "Decay", "Time"},
                           {76, "Vibrato", "Rate"},      {77, "Vibrato", "Depth"},    {78, "Vibrato", "Delay"},
                           {84, "Portamento", "Control"}, {91, "Reverb", "Send"},     {92, "Tremolo", "Depth"},
                           {93, "Chorus", "Send"},       {94, "Detune", {}},          {95, "Phaser", "Depth"}};
} // namespace

void CcCard::nameOf(int cc, std::string_view& line1, std::string_view& line2) noexcept
{
    line1 = {};
    line2 = {};
    if (cc == -1)
    {
        line1 = "Pitch";
        line2 = "Bend";
        return;
    }
    if (cc == -2)
    {
        line1 = "After";
        line2 = "Touch";
        return;
    }
    for (const auto& n : kNames)
        if (n.cc == cc)
        {
            line1 = n.a;
            line2 = n.b;
            return;
        }
    line1 = "Controller";
}

namespace
{
void drawCardRects(DrawList& dl, const UiContext& ctx, const CcCardModel& m, RectF r, RectF t)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const float cx = r.x + r.w * 0.5f;
    dl.fill(r, p.surface2, rad);
    dl.stroke(r, m.locked ? p.mod : p.borderStrong, ctx.style.outlineWidth, rad);
    char text[24];
    std::snprintf(text, sizeof text, "PARAMETER%d", (m.index & 7) + 1);
    dl.text(cx, r.y + 20, Align::Centre, TextStyleId::Caption, p.text2, text);
    const RectF inner {r.x + 10, r.y + 38, r.w - 20, r.h - 48};
    dl.fill(inner, p.surface1, rad);
    dl.stroke(inner, p.border, 1.0f, rad);
    if (m.cc >= 0)
    {
        std::snprintf(text, sizeof text, "CC #%d", m.cc & 127);
        dl.text(cx, inner.y + 52, Align::Centre, TextStyleId::ValueS, p.text1, text);
    }
    const float nameY = inner.y + inner.h * 0.52f;
    dl.text(cx, nameY, Align::Centre, TextStyleId::Title, p.text1, m.name1);
    if (! m.name2.empty())
        dl.text(cx, nameY + 24, Align::Centre, TextStyleId::Title, p.text1, m.name2);
    if (m.focused)
    {
        draw::focusRing(dl, p, r, rad);
        ModuleCard::cornerTriangle(dl, r, p.accent);
    }
    // ACTIVE toggle: rigid surface-2, LED bar, outline.
    dl.fill(t, p.surface2, rad);
    dl.stroke(t, m.active ? p.accent : p.borderStrong, ctx.style.outlineWidth, rad);
    dl.fill({t.x + 12, t.y + 8, t.w - 24, 4}, m.active ? p.accent : p.borderStrong, 1);
    dl.text(t.x + t.w / 2, t.y + t.h / 2 + 4, Align::Centre, TextStyleId::Label, p.text1, "ACTIVE");
}
} // namespace

void CcCard::draw(DrawList& dl, const UiContext& ctx, const CcCardModel& m)
{
    drawCardRects(dl, ctx, m, card(m.index), toggle(m.index));
}

void CcCard::drawIn(DrawList& dl, const UiContext& ctx, const CcCardModel& m, RectF area)
{
    drawCardRects(dl, ctx, m, cardIn(area, m.index), toggleIn(area, m.index));
}
} // namespace gui
