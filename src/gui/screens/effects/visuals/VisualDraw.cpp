#include "gui/screens/effects/visuals/VisualDraw.h"

#include <algorithm>
#include <cstdio>

namespace gui::screens::fxvis
{
Polyline::Polyline(std::size_t points)
{
    stroke_.reserve(points * 16); // the worst case: every segment split 16 times
    fill_.reserve(points);
}

void Polyline::build(const float* xs, const float* ys, int n, float width, float fillTo)
{
    stroke_.clear();
    fill_.clear();
    const float h = width / 2;
    for (int i = 0; i + 1 < n; ++i)
    {
        const float xa = xs[i], ya = ys[i], xb = xs[i + 1], yb = ys[i + 1];
        const float dx = xb - xa, dy = yb - ya;
        // Sub-rectangles about 3 lpx long: short enough that slopes read as lines, not stairs.
        const int m = std::clamp(static_cast<int>(std::ceil(std::max(std::abs(dx), std::abs(dy)) / 3.0f)), 1, 16);
        for (int j = 0; j < m; ++j)
        {
            const float t0 = static_cast<float>(j) / static_cast<float>(m), t1 = static_cast<float>(j + 1) / m;
            const float cx = xa + dx * (t0 + t1) / 2, y0 = ya + dy * t0, y1 = ya + dy * t1;
            const float w = std::max(std::abs(dx) / static_cast<float>(m), width);
            stroke_.push_back({cx - w / 2, std::min(y0, y1) - h, w, std::abs(y1 - y0) + width});
        }
        if (! std::isnan(fillTo))
        {
            const float y = (ya + yb) / 2;
            fill_.push_back({xa, std::min(y, fillTo), dx, std::abs(fillTo - y)});
        }
    }
}

void Polyline::emit(DrawList& dl, std::uint32_t stroke, std::uint32_t fill) const
{
    for (const auto& r : fill_)
        dl.fill(r, fill);
    for (const auto& r : stroke_)
        dl.fill(r, stroke, 1);
}

void zoneBox(DrawList& dl, const tk::Palette& p, RectF zone)
{
    dl.fill(zone, p.bg, 6);
}

void freqGrid(DrawList& dl, const tk::Palette& p, float x0, float x1, float y0, float y1)
{
    constexpr struct
    {
        float f;
        const char* label;
    } lines[] = {{100, "100"}, {1000, "1K"}, {10000, "10K"}};
    for (const auto& l : lines)
    {
        const float x = logX(l.f, x0, x1);
        vline(dl, x, y0 + 8, y1 - 8, p.border);
        dl.text(x + 4, y1 - 14, Align::Left, TextStyleId::Caption, p.text3, l.label);
    }
}

void drawMeterBar(DrawList& dl, const tk::Palette& p, RectF r, float norm01, std::uint32_t fillCol, bool topDown)
{
    if (r.w <= 0.0f || r.h <= 0.0f)
        return;
    dl.fill(r, p.bg, 2.0f);
    dl.stroke(r, p.border, 1.0f, 2.0f);

    const float v = std::isfinite(norm01) ? std::clamp(norm01, 0.0f, 1.0f) : 0.0f;
    const float innerW = std::max(0.0f, r.w - 2.0f);
    const float innerH = std::max(0.0f, r.h - 2.0f);
    const float fillH = innerH * v;
    if (fillH > 0.5f && innerW > 0.5f)
    {
        const float fy = topDown ? (r.y + 1.0f) : (r.bottom() - 1.0f - fillH);
        dl.fill({r.x + 1.0f, fy, innerW, fillH}, fillCol, 1.0f);
    }
}

void drawMixStrip(DrawList& dl, const tk::Palette& p, RectF r, float mix01, std::uint32_t col, float opacity)
{
    if (r.w < 16.0f || r.h < 32.0f)
        return;
    const float op = std::isfinite(opacity) ? std::clamp(opacity, 0.0f, 1.0f) : 1.0f;
    const float v = std::isfinite(mix01) ? std::clamp(mix01, 0.0f, 1.0f) : 1.0f;
    const std::uint32_t baseCol = (col != 0u) ? ((col & 0x00FFFFFFu) | 0xFF000000u) : p.accent;

    dl.fill(r, p.surface1, 4.0f);
    dl.stroke(r, p.border, 1.0f, 4.0f);

    const float cx = r.x + r.w * 0.5f;
    dl.text(cx, r.y + 10.0f, Align::Centre, TextStyleId::Caption, p.text2, "MIX");

    const float trackTop = r.y + 20.0f;
    const float trackBot = r.bottom() - 20.0f;
    const float trackH = std::max(8.0f, trackBot - trackTop);
    const float barW = std::clamp(r.w - 18.0f, 8.0f, 18.0f);
    const RectF track{cx - barW * 0.5f, trackTop, barW, trackH};
    drawMeterBar(dl, p, track, v, theme::withOpacity(baseCol, 0.82f * op), false);

    const float thumbY = std::clamp(trackBot - 1.0f - (trackH - 2.0f) * v, trackTop + 1.0f, trackBot - 2.0f);
    dl.fill({track.x - 2.0f, thumbY - 1.5f, track.w + 4.0f, 3.0f}, theme::withOpacity(p.text1, op), 1.0f);

    char pctBuf[12]{};
    std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", static_cast<int>(std::lround(v * 100.0f)));
    dl.text(cx, r.bottom() - 9.0f, Align::Centre, TextStyleId::Caption, p.text3, pctBuf);
}

void drawRtaBars(DrawList& dl, const tk::Palette& p, RectF graph, const float* bands32, std::uint32_t barCol)
{
    if (bands32 == nullptr || graph.w <= 2.0f || graph.h <= 2.0f)
        return;
    constexpr int kBins = VisualModel::kSpectrumBins;
    const float slotW = graph.w / static_cast<float>(kBins);
    const float gap = slotW >= 5.0f ? 2.0f : (slotW >= 3.0f ? 1.0f : 0.0f);
    const float barW = std::max(1.0f, slotW - gap);
    const std::uint32_t capCol = theme::withOpacity(p.text1, 0.18f);

    for (int i = 0; i < kBins; ++i)
    {
        const float v = std::isfinite(bands32[i]) ? std::clamp(bands32[i], 0.0f, 1.0f) : 0.0f;
        if (v <= 0.005f)
            continue;
        const float bh = std::max(1.5f, v * graph.h);
        const float bx = graph.x + static_cast<float>(i) * slotW + gap * 0.5f;
        dl.fill({bx, graph.bottom() - bh, barW, bh}, barCol, 1.0f);
        dl.fill({bx, graph.bottom() - bh, barW, std::min(1.5f, bh)}, capCol);
    }
}

void drawBadge(DrawList& dl, const tk::Palette& p, RectF r, std::string_view label, bool active, std::uint32_t accent)
{
    if (r.w <= 2.0f || r.h <= 2.0f)
        return;
    const std::uint32_t acc = (accent != 0u) ? accent : p.accent;
    const std::uint32_t fillCol = active ? theme::withOpacity(acc, 0.22f) : p.surface2;
    const std::uint32_t borderCol = active ? acc : p.border;
    const std::uint32_t textCol = active ? p.text1 : p.text3;

    dl.fill(r, fillCol, 3.0f);
    dl.stroke(r, borderCol, active ? 1.5f : 1.0f, 3.0f);
    dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f, Align::Centre, TextStyleId::Caption, textCol, label);
}
} // namespace gui::screens::fxvis
