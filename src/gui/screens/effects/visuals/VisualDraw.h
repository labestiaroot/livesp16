// Drawing helpers shared by the visual renderers (screens/effects.md "Visual kinds"; v1 visuals/VisualDraw.h). The
// DrawList carries rounded rectangles and text only, so a curve is cached as rectangles: each segment of the polyline
// becomes 1–16 small stroke rectangles (about 3 lpx long and at least the stroke width wide, so steep and flat parts
// look equally thick) and each column a 12–16 % fill rectangle to the baseline. The cache is rebuilt only when the
// model changes; appending it is a copy.
#pragma once

#include "base/Limits.h"
#include "gui/render/DrawList.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/theme/Theme.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace gui::screens::fxvis
{
namespace tk = ::gui::tokens;

class Polyline
{
public:
    explicit Polyline(std::size_t points = 257);
    // (xs[i], ys[i]), i < n; fillTo = baseline of the fill (NaN = no fill).
    void build(const float* xs, const float* ys, int n, float width, float fillTo);
    void emit(DrawList&, std::uint32_t stroke, std::uint32_t fill) const;
    std::size_t rects() const noexcept { return stroke_.size() + fill_.size(); }

private:
    std::vector<RectF> stroke_, fill_;
};

// The visual zone's inset box (bg, radius 6).
void zoneBox(DrawList&, const tk::Palette&, RectF zone);
// Log-frequency x of f (20 Hz … 20 kHz across x0…x1).
inline float logX(float f, float x0, float x1) noexcept
{
    return x0 + (std::log10(std::max(f, 1.0f)) - 1.30103f) / 3.0f * (x1 - x0);
}
// 100 / 1K / 10K grid lines with captions.
void freqGrid(DrawList&, const tk::Palette&, float x0, float x1, float y0, float y1);
// A 1 lpx line between two points (axis-aligned only).
inline void hline(DrawList& dl, float xa, float xb, float y, std::uint32_t c, float w = 1)
{
    dl.fill({xa, y - w / 2, xb - xa, w}, c);
}
inline void vline(DrawList& dl, float x, float ya, float yb, std::uint32_t c, float w = 1)
{
    dl.fill({x - w / 2, ya, w, yb - ya}, c);
}
// The slot ink with the model's opacity applied.
inline std::uint32_t ink(const VisualModel& m, const tk::Palette& p, float alpha = 1) noexcept
{
    return theme::withOpacity(m.colour != 0 ? m.colour : p.accent, alpha * m.opacity);
}

// Normalise a dB level in [minDb, maxDb] to [0, 1] (NaN / -inf -> 0, +inf -> 1).
inline float dbToNorm(float db, float minDb = -60.0f, float maxDb = 6.0f) noexcept
{
    if (! std::isfinite(db))
        return (db > 0.0f) ? 1.0f : 0.0f;
    const float span = maxDb - minDb;
    if (span <= 1e-6f)
        return 0.0f;
    return std::clamp((db - minDb) / span, 0.0f, 1.0f);
}

void drawMeterBar(DrawList& dl, const tk::Palette& p, RectF r, float norm01, std::uint32_t fillCol,
                  bool topDown = false);
void drawMixStrip(DrawList& dl, const tk::Palette& p, RectF r, float mix01, std::uint32_t col, float opacity);
void drawRtaBars(DrawList& dl, const tk::Palette& p, RectF graph, const float* bands32, std::uint32_t barCol);
void drawBadge(DrawList& dl, const tk::Palette& p, RectF r, std::string_view label, bool active, std::uint32_t accent);

// Single-source-of-truth sub-zone geometry shared by renderers and touch interaction handlers.
namespace layout
{
inline constexpr RectF dynamicsTransferRect(RectF z) noexcept
{
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float trW = std::max(0.0f, (innerW - 20.0f) * 0.28f);
    return {z.x + 8.0f, z.y + 8.0f, trW, innerH};
}

inline constexpr RectF dynamicsRatioZoneRect(RectF z) noexcept
{
    const RectF tr = dynamicsTransferRect(z);
    const float halfW = tr.w * 0.5f;
    return {tr.x + halfW, tr.y + 18.0f, std::max(0.0f, halfW - 8.0f), std::max(0.0f, tr.h - 26.0f)};
}

inline constexpr RectF dynamicsMetersRect(RectF z) noexcept
{
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float mW = std::max(0.0f, (innerW - 20.0f) * 0.26f);
    return {z.x + 8.0f + innerW - mW, z.y + 8.0f, mW, innerH};
}

inline constexpr RectF dynamicsHistoryRect(RectF z) noexcept
{
    const RectF tr = dynamicsTransferRect(z);
    const RectF m = dynamicsMetersRect(z);
    const float hx = tr.x + tr.w + 10.0f;
    return {hx, z.y + 8.0f, std::max(0.0f, m.x - 10.0f - hx), std::max(0.0f, z.h - 16.0f)};
}

inline constexpr RectF dynamicsOutMeterRect(RectF z) noexcept
{
    const RectF m = dynamicsMetersRect(z);
    const float colW = std::max(0.0f, (m.w - 18.0f) / 4.0f);
    return {m.x + 2.0f * (colW + 6.0f), m.y, colW, m.h};
}

inline constexpr RectF dynamicsScBadgeRect(RectF z) noexcept
{
    const RectF m = dynamicsMetersRect(z);
    const float colW = std::max(0.0f, (m.w - 18.0f) / 4.0f);
    const float badgeH = (m.h >= 200.0f) ? 28.0f : 24.0f;
    const float col3X = m.x + 3.0f * (colW + 6.0f);
    return {col3X + 2.0f, m.y + m.h - badgeH, std::max(0.0f, colW - 4.0f), std::min(badgeH, m.h)};
}

inline constexpr RectF responseGraphRect(RectF z) noexcept
{
    return {z.x + 36.0f, z.y + 10.0f, std::max(0.0f, z.w - 48.0f), std::max(0.0f, z.h - 20.0f)};
}

inline constexpr RectF filterModeBadgeRect(RectF z) noexcept
{
    const float bw = std::min(76.0f, std::max(0.0f, z.w - 24.0f));
    const float bh = std::min(26.0f, std::max(0.0f, z.h - 16.0f));
    return {z.x + z.w - 16.0f - bw, z.y + 12.0f, bw, bh};
}

inline constexpr RectF rightMixStripRect(RectF z) noexcept
{
    const float stripW = std::min(56.0f, std::max(0.0f, z.w * 0.12f));
    return {z.x + z.w - 8.0f - stripW, z.y + 8.0f, stripW, std::max(0.0f, z.h - 16.0f)};
}

inline constexpr RectF delayToneZoneRect(RectF z) noexcept
{
    const RectF mixR = rightMixStripRect(z);
    const float leftW = std::max(0.0f, mixR.x - 8.0f - (z.x + 8.0f));
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float toneH = std::min(innerH, std::clamp(innerH * 0.24f, 32.0f, 64.0f));
    return {z.x + 8.0f, z.y + 8.0f, leftW, toneH};
}

inline constexpr RectF delayTimelineRect(RectF z) noexcept
{
    const RectF toneR = delayToneZoneRect(z);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float top = toneR.y + toneR.h + 8.0f;
    const float bottom = z.y + 8.0f + innerH;
    return {toneR.x, top, toneR.w, std::max(0.0f, bottom - top)};
}

inline constexpr RectF reverbMainRect(RectF z) noexcept
{
    const RectF mixR = rightMixStripRect(z);
    const float leftW = std::max(0.0f, mixR.x - 8.0f - (z.x + 8.0f));
    return {z.x + 8.0f, z.y + 8.0f, leftW, std::max(0.0f, z.h - 16.0f)};
}

inline constexpr float reverbPreDelaySplitX(RectF z) noexcept
{
    const RectF mainR = reverbMainRect(z);
    return mainR.x + 12.0f + std::max(0.0f, mainR.w - 24.0f) * 0.24f;
}

inline constexpr RectF distShaperRect(RectF z) noexcept
{
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float shW = std::min(innerW * 0.45f, std::max(innerH, innerW * 0.30f));
    return {z.x + 8.0f, z.y + 8.0f, shW, innerH};
}

inline constexpr RectF distScopeRect(RectF z) noexcept
{
    const RectF sh = distShaperRect(z);
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float sx = sh.x + sh.w + 10.0f;
    return {sx, z.y + 8.0f, std::max(0.0f, z.x + 8.0f + innerW - sx), sh.h};
}

inline constexpr RectF lofiMainRect(RectF z) noexcept
{
    return {z.x + 8.0f, z.y + 8.0f, std::max(0.0f, z.w - 16.0f), std::max(0.0f, z.h - 16.0f)};
}

inline constexpr RectF modMainRect(RectF z) noexcept
{
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float barH = std::min(28.0f, std::max(20.0f, innerH * 0.14f));
    return {z.x + 8.0f, z.y + 8.0f, innerW, std::max(0.0f, innerH - barH - 8.0f)};
}

inline constexpr RectF modBottomBarRect(RectF z) noexcept
{
    const RectF mainR = modMainRect(z);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float top = mainR.y + mainR.h + 8.0f;
    const float bottom = z.y + 8.0f + innerH;
    return {mainR.x, top, mainR.w, std::max(0.0f, bottom - top)};
}

inline constexpr RectF utilityCorrelRect(RectF z) noexcept
{
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float correlW = std::max(0.0f, (innerW - 20.0f) * 0.30f);
    return {z.x + 8.0f, z.y + 8.0f, correlW, innerH};
}

inline constexpr RectF utilityMetersRect(RectF z) noexcept
{
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float metersW = std::max(0.0f, (innerW - 20.0f) * 0.18f);
    return {z.x + 8.0f + innerW - metersW, z.y + 8.0f, metersW, innerH};
}

inline constexpr RectF utilityPadRect(RectF z) noexcept
{
    const RectF cor = utilityCorrelRect(z);
    const RectF met = utilityMetersRect(z);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float panH = (innerH >= 180.0f) ? 34.0f : 26.0f;
    const float cx = cor.x + cor.w + 10.0f;
    return {cx, z.y + 8.0f, std::max(0.0f, met.x - 10.0f - cx), std::max(0.0f, innerH - panH - 8.0f)};
}

inline constexpr RectF utilityPanBarRect(RectF z) noexcept
{
    const RectF pad = utilityPadRect(z);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float top = pad.y + pad.h + 8.0f;
    const float bottom = z.y + 8.0f + innerH;
    return {pad.x, top, pad.w, std::max(0.0f, bottom - top)};
}

inline constexpr RectF pluginMetersRect(RectF z) noexcept
{
    const float innerW = std::max(0.0f, z.w - 16.0f);
    const float innerH = std::max(0.0f, z.h - 16.0f);
    const float metersW = std::min(210.0f, std::max(0.0f, innerW * 0.22f));
    return {z.x + 8.0f + innerW - metersW, z.y + 8.0f, metersW, innerH};
}

inline constexpr RectF pluginMacrosArea(RectF z) noexcept
{
    const RectF met = pluginMetersRect(z);
    return {z.x + 8.0f, z.y + 8.0f, std::max(0.0f, met.x - 10.0f - (z.x + 8.0f)), std::max(0.0f, z.h - 16.0f)};
}

inline constexpr RectF pluginMacroRect(RectF z, int idx) noexcept
{
    if (idx < 0 || idx >= base::kKnobs)
        return {};
    const RectF area = pluginMacrosArea(z);
    constexpr float kColGap = 8.0f;
    const float colW =
        std::max(0.0f, (area.w - static_cast<float>(base::kKnobs - 1) * kColGap) / static_cast<float>(base::kKnobs));
    return {area.x + static_cast<float>(idx) * (colW + kColGap), area.y, colW, area.h};
}

inline constexpr RectF pitchMainRect(RectF z) noexcept
{
    const RectF mixR = rightMixStripRect(z);
    const float mainW = std::max(0.0f, mixR.x - 8.0f - (z.x + 8.0f));
    return {z.x + 8.0f, z.y + 8.0f, mainW, std::max(0.0f, z.h - 16.0f)};
}
} // namespace layout
} // namespace gui::screens::fxvis
