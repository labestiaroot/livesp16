#include "gui/widgets/ParamColumn.h"

#include "gui/core/Layout.h"
#include "gui/core/Marquee.h"
#include "gui/theme/Glyphs.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
} // namespace

RectF ParamColumn::bounds() const noexcept
{
    return L::column(index_);
}

void ParamColumn::build(DrawList& dl, const UiContext& ctx) const
{
    draw(dl, ctx, index_, model_);
}

void ParamColumn::draw(DrawList& dl, const UiContext& ctx, int index0, const ParamColumnModel& c)
{
    if (c.spec == nullptr)
        return; // empty: nothing drawn (UID-003 keeps the column's place, UID-311 keeps the strip)
    const auto& p = ctx.palette;
    const auto& s = *c.spec;
    const float rad = std::clamp(ctx.style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const float x = L::columnX(index0), cx = x + L::columnW / 2;
    const bool grey = c.disabled || c.inactive;
    if (c.touched && ! c.disabled)
    {
        dl.fill({x + 2.0f, L::columnTop + 2.0f, L::columnW - 4.0f, L::columnH - 4.0f},
                theme::withOpacity(p.accent, 0.10f), rad);
        dl.fill({x + 2.0f, L::columnTop, L::columnW - 4.0f, 2.0f}, p.accent, 0.0f);
        dl.fill({x + 2.0f, L::canvasH - 3.0f, L::columnW - 4.0f, 3.0f}, p.accent, 0.0f);
    }
    if (c.locked) // rigid mod outline inset 4 lpx
        dl.stroke({x + 4, L::columnLockY, L::columnW - 8, L::columnLockH}, p.mod, ctx.style.outlineWidth, rad);

    // Caption in Label, Caption when it would reach the mod dot / lock glyph room or the FINE flag.
    const float captionRoom = L::columnW - (c.fine && ! c.disabled ? 2 * 48.0f : 2 * 24.0f);
    const auto captionStyle = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, s.label, captionRoom);
    const float captionW = ctx.measure ? ctx.measure(captionStyle, s.label) : 0;
    if (c.scrollNames && ! c.reduceMotion && ctx.measure && captionW > captionRoom)
    {
        if (s.lockable) // 6 lpx mod dot before the caption (UID-014, UID-165)
            dl.fill({cx - captionRoom * 0.5f - 13.0f, L::columnCaptionY - 3.0f, 6.0f, 6.0f}, p.mod, 3.0f);
        gui::marquee::drawMarqueeText(dl, {cx - captionRoom * 0.5f, L::columnCaptionY - 10.0f, captionRoom, 20.0f},
                                      s.label, captionStyle, grey ? p.text3 : p.text1, ctx.measure,
                                      gui::marquee::toTimeMs(ctx.nowMs), c.scrollNames, c.reduceMotion, Align::Centre);
        if (c.locked) // 12 lpx lock glyph after the caption
            glyph::draw(dl, glyph::Kind::Lock, cx + captionRoom * 0.5f + 10.0f, L::columnCaptionY - 5.5f, 12.0f, p.mod);
    }
    else
    {
        if (s.lockable) // 6 lpx mod dot before the caption (UID-014, UID-165)
            dl.fill({cx - captionW / 2 - 13, L::columnCaptionY - 3, 6, 6}, p.mod, 3);
        dl.text(cx, L::columnCaptionY, Align::Centre, captionStyle, grey ? p.text3 : p.text1, s.label);
        if (c.locked) // 12 lpx lock glyph after the caption
            glyph::draw(dl, glyph::Kind::Lock, cx + captionW / 2 + 10, L::columnCaptionY - 5.5f, 12, p.mod);
    }
    if (c.fine && ! c.disabled)
        dl.text(x + L::columnW - 8, L::columnCaptionY, Align::Right, TextStyleId::Caption, p.accent, "FINE");

    char buf[32];
    const int len = c.valueText.empty()
                        ? std::clamp(s.formatValue(c.value, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1)
                        : 0;
    const auto value = c.valueText.empty() ? std::string_view(buf, static_cast<std::size_t>(len)) : c.valueText;
    dl.text(
        cx, L::columnValueY, Align::Centre,
        fitStyle(ctx.measure, {TextStyleId::ValueL, TextStyleId::Value, TextStyleId::ValueS}, value, L::columnW - 16),
        c.locked ? p.mod : (grey ? p.text3 : (c.touched ? theme::mix(p.text1, p.accent, 0.45f) : p.text1)), value);
    if (c.touched)
        dl.fill({x + 56.0f, L::columnUnderlineY, 96.0f, 2.0f}, p.accent, 1.0f);
    if (! c.subReadout.empty())
    {
        if (c.locked)
        {
            const float textW = ctx.measure ? ctx.measure(TextStyleId::Caption, c.subReadout)
                                            : 7.0f * static_cast<float>(c.subReadout.size());
            const float pillW = std::clamp(textW + 12.0f, 44.0f, L::columnW - 24.0f);
            const RectF pill{cx - pillW * 0.5f, L::columnSubY - 7.0f, pillW, 14.0f};
            dl.fill(pill, theme::withOpacity(p.mod, 0.22f), 2.0f);
            dl.stroke(pill, p.mod, 1.0f, 2.0f);
            dl.text(cx, L::columnSubY, Align::Centre, TextStyleId::Caption, p.mod, c.subReadout);
        }
        else
            dl.text(cx, L::columnSubY, Align::Centre, TextStyleId::Caption, p.text2, c.subReadout);
    }
    if (c.readOnly)
        return;

    // Value track 128 × 2 at x + 40 … x + 168.
    const float tx = x + 40, tw = 128, ty = L::columnTrackY;
    if (s.kind == ColumnSpec::Kind::Bool)
        return;
    dl.fill({tx, ty, tw, 2}, p.borderStrong, 1);
    if (s.kind == ColumnSpec::Kind::Enum || c.stepped)
    {
        dl.text(x + 36, ty + 1, Align::Centre, TextStyleId::Body, p.text3, "\xE2\x80\xB9");  // ‹
        dl.text(x + 172, ty + 1, Align::Centre, TextStyleId::Body, p.text3, "\xE2\x80\xBA"); // ›
        if (c.hasModTick)
        {
            const float mt = std::clamp(c.modValue01, 0.0f, 1.0f);
            const float mx = tx + tw * mt;
            dl.fill({mx - 1.5f, ty - 4.0f, 3.0f, 10.0f}, p.mod, 1.0f);
        }
        return;
    }
    const float t = s.normalised(c.value);
    const auto ink = grey ? p.text3 : (c.touched ? p.accent : p.text2);
    if (s.bipolar)
    {
        const float a = std::min(cx, tx + tw * t), b = std::max(cx, tx + tw * t);
        dl.fill({a, ty, std::max(2.0f, b - a), 2}, ink, 1);
        dl.fill({cx - 1, ty - 4, 2, 10}, ink); // 2 × 8 centre tick (mock: 2 × 10 from y 735)
    }
    else
        dl.fill({tx, ty, std::max(2.0f, tw * t), 2}, ink, 1);
    if (c.hasModTick)
    {
        const float mt = std::clamp(c.modValue01, 0.0f, 1.0f);
        const float mx = tx + tw * mt;
        const float ma = std::min(tx + tw * t, mx), mb = std::max(tx + tw * t, mx);
        if (mb - ma > 0.5f)
            dl.fill({ma, ty, mb - ma, 2.0f}, theme::withOpacity(p.mod, 0.55f), 1.0f);
        dl.fill({mx - 1.5f, ty - 4.0f, 3.0f, 10.0f}, p.mod, 1.0f);
    }
}
float ColumnSpec::step(float v, int detents, bool fine) const noexcept
{
    const float s = fine ? fineStep : coarseStep;
    float next = clamp(v + s * static_cast<float>(detents));
    if (kind != Kind::Continuous)
        return std::round(next);
    if (next == minValue || next == maxValue)
        return next;
    const auto exact = [](float f)
    {
        const double d = std::round(static_cast<double>(f) * 1e6) / 1e6;
        return static_cast<float>(d) == f ? d : static_cast<double>(f);
    };
    const float grid = std::min(fineStep, coarseStep) > 0 ? std::min(fineStep, coarseStep) : s;
    if (grid > 0)
    {
        const double g = exact(grid), lo = exact(minValue);
        const double q = (static_cast<double>(next) - lo) / g, k = std::round(q);
        if (std::fabs(q - k) < 0.01)
            next = clamp(static_cast<float>(lo + k * g));
    }
    return next;
}

int ColumnSpec::formatValue(float v, char* buf, int size) const noexcept
{
    if (format != nullptr)
        return format(ctx, v, buf, size);
    return std::snprintf(buf, static_cast<std::size_t>(size), "%g", static_cast<double>(v));
}
} // namespace gui
