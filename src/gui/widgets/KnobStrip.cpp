#include "gui/widgets/KnobStrip.h"

#include "base/Limits.h"

#include "gui/core/Layout.h"
#include "gui/core/Timing.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
} // namespace

KnobStrip::KnobStrip() noexcept = default;

RectF KnobStrip::bounds() const noexcept
{
    return L::knobStrip;
}

void KnobStrip::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    dl.fill(L::knobStrip, p.surface1);
    dl.fill({0, L::stripY, L::canvasW, 1.5f}, p.borderStrong);

    // Rigid 20 lpx Pioneer owner bar (PR-D2 D-01 / D-13 / D-18): y = 672..692.
    const bool multiStep = model_.stepHeldCount > 1;
    const bool step = multiStep || model_.stepHeld > 0;
    const RectF ownerBar{0, L::stripY, L::tabW, L::tabH};
    dl.fill(ownerBar, step ? p.mod : p.surface2);
    dl.fill({0, L::stripY, 4.0f, L::tabH}, step ? p.onAccent : p.accent);
    draw::hline(dl, 0, L::canvasW, L::columnTop, p.border);
    draw::vline(dl, L::tabW, L::stripY, L::columnTop, p.borderStrong);

    char tab[16]; // lint-ok: a text buffer ("STEP 16" / "STEPS x16")
    std::string_view label = model_.tab;
    if (multiStep)
    {
        const int n = std::snprintf(tab, sizeof tab, "STEPS x%d", model_.stepHeldCount);
        label = std::string_view(tab, static_cast<std::size_t>(std::clamp(n, 0, static_cast<int>(sizeof tab) - 1)));
    }
    else if (step)
    {
        const int n = std::snprintf(tab, sizeof tab, "STEP %d", model_.stepHeld);
        label = std::string_view(tab, static_cast<std::size_t>(std::clamp(n, 0, static_cast<int>(sizeof tab) - 1)));
    }
    dl.text(tk::space[4], L::stripY + L::tabH / 2 + 1.0f, Align::Left,
            fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, label, L::tabW - 2 * tk::space[4]),
            step ? p.onAccent : p.text1, label);

    for (int n = 1; n < base::kKnobs; ++n)
        if (model_.groupMask & (1u << n))
            draw::vline(dl, L::columnX(n), L::separatorY0, L::separatorY1, p.borderStrong);
    hasScrollingCaption_ = false;
    for (int n = 0; n < base::kKnobs; ++n)
    {
        const auto& col = model_.columns[static_cast<std::size_t>(n)];
        if (col.spec != nullptr && col.scrollNames && ! col.reduceMotion && ctx.measure)
        {
            const float captionRoom = L::columnW - (col.fine && ! col.disabled ? 2 * 48.0f : 2 * 24.0f);
            if (ctx.measure(TextStyleId::Caption, col.spec->label) > captionRoom)
                hasScrollingCaption_ = true;
        }
        ParamColumn::draw(dl, ctx, n, col);
        if (col.spec != nullptr && col.touched && ! col.disabled)
        {
            const float x = L::columnX(n);
            const auto edge = theme::withOpacity(p.accent, 0.35f);
            dl.fill({x + 1.0f, L::columnTop, 2.0f, L::columnH}, edge);
            dl.fill({x + L::columnW - 2.0f, L::columnTop, 2.0f, L::columnH}, edge);
        }
    }
}

bool KnobStrip::dirty(double nowMs) const
{
    return (nowMs - lastTouchMs < timing::recentlyTouchedMs + 20) || hasScrollingCaption_;
}

int KnobStrip::columnAt(float x, float y) const noexcept
{
    if (y < L::columnTop || y >= L::canvasH || x < L::columnX0)
        return -1;
    const int n = static_cast<int>((x - L::columnX0) / L::columnW);
    return n >= 0 && n < base::kKnobs ? n : -1;
}
} // namespace gui
