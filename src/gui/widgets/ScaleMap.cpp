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

RectF ScaleMap::cell(int degree) noexcept
{
    const int i = degree - sc::kMinWindow, r = kRows - 1 - i / kColumns, c = i % kColumns;
    return {kX + static_cast<float>(c) * (kCellW + kGap), kY + static_cast<float>(r) * kPitch, kCellW, kCellH};
}

int ScaleMap::degreeAt(float x, float y) noexcept
{
    const int c = static_cast<int>(std::floor((x - kX) / (kCellW + kGap)));
    const int r = static_cast<int>(std::floor((y - kY) / kPitch));
    if (c < 0 || c >= kColumns || r < 0 || r >= kRows)
        return sc::kNoDegree;
    return sc::kMinWindow + (kRows - 1 - r) * kColumns + c;
}

void ScaleMap::draw(DrawList& dl, const UiContext& ctx, const ScaleMapModel& m)
{
    const auto& p = ctx.palette;
    dl.fill(kPanel, p.surface1, tk::radiusM);
    const int n = sc::degreeCount(m.mask);
    const float f = flash(ctx.nowMs, m.flashSinceMs);
    for (int d = sc::kMinWindow; d < sc::kMinWindow + sc::kMapDegrees; ++d)
    {
        const RectF cell = ScaleMap::cell(d);
        if (d == m.selectedDegree)
            dl.fill(cell, p.text1, tk::radiusXs);
        else if (floorMod(d, n) == 0)
            dl.fill(cell, m.colour, tk::radiusXs);
        else
            dl.fill(cell, theme::withOpacity(m.colour, 0.35f), tk::radiusXs);
        if (d == 0) // the root's dog-ear
            for (int k = 0; k < 8; ++k)
                dl.fill({cell.x, cell.y + static_cast<float>(k), 8.0f - static_cast<float>(k), 1}, p.accent);
        if (d == m.flashDegree && f > 0)
            dl.fill(cell, theme::withOpacity(p.text1, 0.6f * f), tk::radiusXs);
        if (d >= m.area && d < m.area + sc::kPads) // the pads' degrees
            dl.stroke(cell, p.text1, 2, tk::radiusXs);
    }
}

RectF PadMap::cell(int pad) noexcept
{
    const int r = 3 - pad / 4, c = pad % 4;
    return {kPanel.x + static_cast<float>(c) * (kCellW + kGap), kPanel.y + static_cast<float>(r) * (kCellH + kGap),
            kCellW, kCellH};
}

int PadMap::padAt(float x, float y) noexcept
{
    for (int pd = 0; pd < base::kPads; ++pd)
    {
        const auto r = cell(pd);
        if (x >= r.x && x < r.right() && y >= r.y && y < r.bottom())
            return pd;
    }
    return -1;
}

void PadMap::draw(DrawList& dl, const UiContext& ctx, const PadMapModel& m)
{
    const auto& p = ctx.palette;
    static constexpr const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    const float f = flash(ctx.nowMs, m.flashSinceMs);
    for (int pd = 0; pd < base::kPads; ++pd)
    {
        const auto c = cell(pd);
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
        const float cx = c.x + kCellW / 2, cy = c.y + kCellH / 2;
        const int degree = pd + m.area;
        if (degree == m.selectedDegree) // the selected key (the manual's 1.6), white
        {
            dl.fill(c, p.text1, tk::radiusM);
            dl.text(cx, cy, Align::Centre, TextStyleId::Value, p.onAccent, lab);
        }
        else if (params::display::scales::isRootPad(pd, m.mask, m.area))
        {
            dl.fill(c, m.colour, tk::radiusM);
            dl.text(cx, cy, Align::Centre, TextStyleId::Value, p.onAccent, lab);
        }
        else
        {
            dl.fill(c, p.surface2, tk::radiusM);
            dl.fill(c, theme::withOpacity(m.colour, 0.35f), tk::radiusM);
            dl.text(cx, cy, Align::Centre, TextStyleId::Value, p.text1, lab);
        }
        if (degree == 0) // the root key: accent corner triangle (the manual's dog-ear) and its caption
        {
            for (int k = 0; k < 16; ++k) // lint-ok: notch steps
                dl.fill({c.x + (k < 8 ? 8.0f - static_cast<float>(k) : 0.0f), c.y + static_cast<float>(k),
                         24.0f - static_cast<float>(k) - (k < 8 ? 8.0f - static_cast<float>(k) : 0.0f), 1},
                        p.accent);
            dl.text(cx, c.y + kCellH - 16, Align::Centre, TextStyleId::Caption, p.onAccent, "ROOT \xC2\xB7 PAD 1");
        }
        if (pd == m.flashPad && f > 0) // pad-flash like a TrackTile hit (root-octave pads stay solid underneath)
            dl.fill(c, theme::withOpacity(p.text1, 0.3f * f), tk::radiusM);
    }
}
} // namespace gui
