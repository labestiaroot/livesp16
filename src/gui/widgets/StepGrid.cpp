#include "gui/widgets/StepGrid.h"

#include "gui/theme/Draw.h"

#include <algorithm>
#include <cstdio>
#include <string_view>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr const char* kNumbers[] = {"1", "2",  "3",  "4",  "5",  "6",  "7",  "8",
                                    "9", "10", "11", "12", "13", "14", "15", "16"};
constexpr std::array<std::string_view, 38> kCondLabels{
    "ALWAYS", "1ST", "!1ST", "1:2", "2:2", "1:3", "2:3", "3:3", "1:4", "2:4", "3:4", "4:4", "1:5",
    "2:5",    "3:5", "4:5",  "5:5", "1:6", "2:6", "3:6", "4:6", "5:6", "6:6", "1:7", "2:7", "3:7",
    "4:7",    "5:7", "6:7",  "7:7", "1:8", "2:8", "3:8", "4:8", "5:8", "6:8", "7:8", "8:8"};
} // namespace

int StepGrid::stepAt(float x, float y) noexcept
{
    if (y < kCellY - 8 || y >= kCellY + kCellH + 8 || x < kCellX0 - 8)
        return 0;
    const int n = static_cast<int>((x - kCellX0 + 8) / kPitch) + 1;
    return n >= 1 && n <= kStepsPerBar ? n : 0;
}

void StepGrid::draw(DrawList& dl, const UiContext& ctx, const StepGridModel& m)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(kPanel, p.surface1, rad);
    dl.stroke(kPanel, p.borderStrong, ctx.style.outlineWidth, rad);
    const float dim = m.muted ? 0.4f : 1.0f;
    const float numY = kCellY - 24.0f;
    const int loopStart = std::max(0, m.trackLoopStart);
    const int loopLen = m.trackLoopLen > 0 ? m.trackLoopLen : std::max(1, m.length);
    const bool polymeterActive = loopStart != 0 || loopLen != m.length;
    for (int n = 1; n <= kStepsPerBar; ++n)
    {
        const auto r = cell(n);
        const float cx = r.x + r.w / 2;
        const int absStep = (std::max(1, m.bar) - 1) * kStepsPerBar + (n - 1);
        const bool inLoop = absStep >= loopStart && absStep < loopStart + loopLen;
        const float cellDim = dim * (inLoop ? 1.0f : 0.28f);
        const auto colour = theme::withOpacity(m.colour, cellDim);
        const bool boxed = (n - 1) % 4 == 0; // 1, 5, 9, 13 (UID-751)
        if (boxed)
            dl.stroke({cx - 14, numY - 10, 28, 20}, inLoop ? p.text2 : theme::withOpacity(p.text3, 0.45f), 1.5f, rad);
        dl.text(cx, numY, Align::Centre, TextStyleId::Caption,
                inLoop ? (boxed ? p.text1 : p.text2) : theme::withOpacity(p.text3, 0.45f), kNumbers[n - 1]);
        const bool target = (m.targets >> (n - 1) & 1u) != 0;
        if (target)
            dl.fill({r.x - 4, r.y - 4, r.w + 8, r.h + 8}, p.accentWeak, rad);
        dl.fill(r, theme::withOpacity(p.surface3, cellDim), rad);
        dl.stroke(r, theme::withOpacity(p.border, cellDim), 1.0f, rad);
        const auto& c = m.cells[static_cast<std::size_t>(n - 1)];
        // A locked step (any p-lock) in a lighter tint of the track colour, as on the step keys.
        const auto cellColour =
            c.locked ? theme::withOpacity(0xFF000000u | theme::lockedTint(m.colour), cellDim) : colour;
        switch (c.kind)
        {
        case StepKind::Full:
            dl.fill(r, cellColour, rad);
            break;
        case StepKind::Half: // OQ-09: HALF drawn as the bottom half
            dl.fill({r.x, r.y + r.h / 2, r.w, r.h / 2}, cellColour, rad);
            break;
        case StepKind::Param:
            dl.stroke({r.x + 1, r.y + 1, r.w - 2, r.h - 2}, cellColour, 2, rad);
            dl.fill({cx - 4, r.y + r.h / 2 - 4, 8, 8}, theme::withOpacity(p.mod, cellDim), rad);
            break;
        case StepKind::Empty:
            break;
        }
        if (c.kind != StepKind::Empty && c.retrigCount > 1)
        {
            char buf[16]; // lint-ok: text buffer size
            std::snprintf(buf, sizeof buf, "\xC3\x97%d", c.retrigCount);
            dl.text(cx, r.y + 18, Align::Centre, TextStyleId::Caption, c.kind == StepKind::Param ? p.text1 : p.onAccent,
                    buf);
        }
        if (m.shiftHeld && c.kind != StepKind::Empty)
        {
            const std::uint8_t cond = m.stepCond[static_cast<std::size_t>(n - 1)];
            const std::uint8_t prob = m.stepProb[static_cast<std::size_t>(n - 1)];
            const bool hasCond = cond > 0 && cond < kCondLabels.size();
            const bool hasProb = prob < 100;
            if (hasCond || hasProb)
            {
                const auto drawBadge = [&](float y, std::string_view label, std::uint32_t borderCol)
                {
                    const RectF pill{r.x + 2.0f, y, r.w - 4.0f, 18.0f};
                    dl.fill(pill, theme::withOpacity(p.surface1, 0.88f), rad);
                    dl.stroke(pill, borderCol, 1.0f, rad);
                    dl.text(cx, pill.y + pill.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption, p.text1, label);
                };
                if (hasCond && hasProb)
                {
                    char probBuf[8]; // lint-ok: text buffer size
                    const int len = std::snprintf(probBuf, sizeof probBuf, "%u%%", static_cast<unsigned>(prob));
                    const std::string_view probSv(
                        probBuf, static_cast<std::size_t>(std::clamp(len, 0, static_cast<int>(sizeof probBuf) - 1)));
                    drawBadge(r.y + r.h - 42.0f, probSv, p.warn);
                    drawBadge(r.y + r.h - 22.0f, kCondLabels[cond], p.mod);
                }
                else if (hasCond)
                {
                    drawBadge(r.y + r.h - 22.0f, kCondLabels[cond], p.mod);
                }
                else
                {
                    char probBuf[8]; // lint-ok: text buffer size
                    const int len = std::snprintf(probBuf, sizeof probBuf, "%u%%", static_cast<unsigned>(prob));
                    const std::string_view probSv(
                        probBuf, static_cast<std::size_t>(std::clamp(len, 0, static_cast<int>(sizeof probBuf) - 1)));
                    drawBadge(r.y + r.h - 22.0f, probSv, p.warn);
                }
            }
        }
        if (n == m.playStep)
            dl.stroke({r.x - 3, r.y - 3, r.w + 6, r.h + 6}, p.playhead, ctx.style.focusOutlineWidth, rad);
        const bool held = (n == m.heldStep) || ((m.heldMask >> (n - 1)) & 1u) != 0;
        if (polymeterActive && inLoop && ! held)
            dl.fill({r.x, r.y, r.w, 2.0f}, theme::withOpacity(p.accent, 0.7f), 0.0f);
        if (held)
        {
            dl.fill({r.x - 2.0f, r.y - 2.0f, r.w + 4.0f, r.h + 4.0f}, theme::withOpacity(p.mod, 0.22f), rad);
            draw::focusRing(dl, p, r, rad);
            dl.fill({r.x, r.y, r.w, 3.0f}, p.mod, 0.0f);
        }
    }
}
} // namespace gui
