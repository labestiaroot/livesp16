#include "gui/widgets/ScaleMap.h"

#include "params/Display.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
int floorMod(int a, int n) noexcept
{
    return ((a % n) + n) % n;
}
float flash(double nowMs, double sinceMs) noexcept // pad-flash: 1 → 0 over motion.pad-flash
{
    const double t = nowMs - sinceMs;
    return t >= 0 && t < tk::motionPadFlashMs ? static_cast<float>(1.0 - t / tk::motionPadFlashMs) : 0.0f;
}
} // namespace

namespace sc = ::params::display::scales;
constexpr int kRows = sc::kMapDegrees / ScaleMap::kColumns;

namespace
{
struct ScaleGridMetrics
{
    float x0, y0, cw, ch, gap, pitch;
};
constexpr ScaleGridMetrics scaleMetrics(RectF panel) noexcept
{
    constexpr float gap = 4.0f;
    const float cw = layout::floor4((panel.w - 32.0f - 3.0f * gap) / static_cast<float>(ScaleMap::kColumns));
    const float ch = layout::floor4((panel.h - 24.0f - static_cast<float>(kRows - 1) * gap) / static_cast<float>(kRows));
    const float gridW = cw * static_cast<float>(ScaleMap::kColumns) + 3.0f * gap;
    const float gridH = ch * static_cast<float>(kRows) + static_cast<float>(kRows - 1) * gap;
    const float x0 = panel.x + layout::floor4((panel.w - gridW) * 0.5f);
    const float y0 = panel.y + layout::floor4((panel.h - gridH) * 0.5f);
    return {x0, y0, cw, ch, gap, ch + gap};
}
struct PadGridMetrics
{
    float cw, ch, gap;
};
constexpr PadGridMetrics padMetrics(RectF panel) noexcept
{
    const float gap = panel.w >= 580.0f ? 16.0f : 12.0f;
    const float cw = layout::floor4((panel.w - 3.0f * gap) / 4.0f);
    const float ch = layout::floor4((panel.h - 3.0f * gap) / 4.0f);
    return {cw, ch, gap};
}
} // namespace

RectF ScaleMap::cell(int degree, RectF panel) noexcept
{
    const auto g = scaleMetrics(panel);
    const int i = degree - sc::kMinWindow, r = kRows - 1 - i / kColumns, c = i % kColumns;
    return {g.x0 + static_cast<float>(c) * (g.cw + g.gap), g.y0 + static_cast<float>(r) * g.pitch, g.cw, g.ch};
}

int ScaleMap::degreeAt(float x, float y, RectF panel) noexcept
{
    const auto g = scaleMetrics(panel);
    const int c = static_cast<int>(std::floor((x - g.x0) / (g.cw + g.gap)));
    const int r = static_cast<int>(std::floor((y - g.y0) / g.pitch));
    if (c < 0 || c >= kColumns || r < 0 || r >= kRows)
        return sc::kNoDegree;
    return sc::kMinWindow + (kRows - 1 - r) * kColumns + c;
}

void ScaleMap::draw(DrawList& dl, const UiContext& ctx, const ScaleMapModel& m, RectF panel)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(panel, p.surface1, rad);
    dl.stroke(panel, p.borderStrong, ctx.style.outlineWidth, rad);
    const int n = sc::degreeCount(m.mask);
    const float f = flash(ctx.nowMs, m.flashSinceMs);
    for (int d = sc::kMinWindow; d < sc::kMinWindow + sc::kMapDegrees; ++d)
    {
        const RectF cell = ScaleMap::cell(d, panel);
        if (d == m.selectedDegree)
            dl.fill(cell, p.text1, rad);
        else if (floorMod(d, n) == 0)
            dl.fill(cell, m.colour, rad);
        else
            dl.fill(cell, theme::withOpacity(m.colour, 0.35f), rad);
        if (d == 0) // the root's dog-ear
            for (int k = 0; k < 8; ++k)
                dl.fill({cell.x, cell.y + static_cast<float>(k), 8.0f - static_cast<float>(k), 1}, p.accent);
        if (d == m.flashDegree && f > 0)
            dl.fill(cell, theme::withOpacity(p.text1, 0.6f * f), rad);
        if (d >= m.area && d < m.area + sc::kPads) // the pads' degrees
            dl.stroke(cell, p.text1, ctx.style.focusOutlineWidth, rad);
    }
}

RectF PadMap::cell(int pad, RectF panel) noexcept
{
    const auto g = padMetrics(panel);
    const int r = 3 - pad / 4, c = pad % 4;
    return {panel.x + static_cast<float>(c) * (g.cw + g.gap), panel.y + static_cast<float>(r) * (g.ch + g.gap), g.cw,
            g.ch};
}

int PadMap::padAt(float x, float y, RectF panel) noexcept
{
    for (int pd = 0; pd < base::kPads; ++pd)
    {
        const auto r = cell(pd, panel);
        if (x >= r.x && x < r.right() && y >= r.y && y < r.bottom())
            return pd;
    }
    return -1;
}

void PadMap::draw(DrawList& dl, const UiContext& ctx, const PadMapModel& m, RectF panel)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    static constexpr const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const float f = flash(ctx.nowMs, m.flashSinceMs);
    for (int pd = 0; pd < base::kPads; ++pd)
    {
        const auto c = cell(pd, panel);
        char lab[12];
        if (m.midi)
        {
            const int note = params::display::scales::midiPadNote(pd, m.mask, m.rootNote, m.area);
            std::snprintf(lab, sizeof lab, "%s%d", names[note % 12], note / 12);
        }
        else
        {
            const int semi = params::display::scales::padSemitones(pd, m.mask, m.keyShift, m.area);
            std::snprintf(lab, sizeof lab, semi > 0 ? "+%d" : "%d", semi);
        }
        const float cx = c.x + c.w / 2, cy = c.y + c.h / 2;
        const int degree = pd + m.area;
        if (degree == m.selectedDegree) // the selected key (the manual's 1.6), white
        {
            dl.fill(c, p.text1, rad);
            dl.stroke(c, p.accent, ctx.style.focusOutlineWidth, rad);
            dl.text(cx, cy, Align::Centre, TextStyleId::Value, p.onAccent, lab);
        }
        else if (params::display::scales::isRootPad(pd, m.mask, m.area))
        {
            dl.fill(c, m.colour, rad);
            dl.stroke(c, p.borderStrong, ctx.style.outlineWidth, rad);
            dl.text(cx, cy, Align::Centre, TextStyleId::Value, p.onAccent, lab);
        }
        else
        {
            dl.fill(c, p.surface2, rad);
            dl.fill(c, theme::withOpacity(m.colour, 0.35f), rad);
            dl.stroke(c, p.border, ctx.style.outlineWidth, rad);
            dl.text(cx, cy, Align::Centre, TextStyleId::Value, p.text1, lab);
        }
        if (degree == 0) // the root key: accent corner triangle (the manual's dog-ear) and its caption
        {
            for (int k = 0; k < 16; ++k) // lint-ok: notch steps
                dl.fill({c.x + (k < 8 ? 8.0f - static_cast<float>(k) : 0.0f), c.y + static_cast<float>(k),
                         24.0f - static_cast<float>(k) - (k < 8 ? 8.0f - static_cast<float>(k) : 0.0f), 1},
                        p.accent);
            dl.text(cx, c.y + c.h - 14, Align::Centre, TextStyleId::Caption, p.onAccent, "ROOT \xC2\xB7 PAD 1");
        }
        if (pd == m.flashPad && f > 0) // pad-flash like a TrackTile hit (root-octave pads stay solid underneath)
            dl.fill(c, theme::withOpacity(p.text1, 0.3f * f), rad);
    }
}
} // namespace gui
