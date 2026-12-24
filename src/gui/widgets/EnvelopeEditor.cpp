#include "gui/widgets/EnvelopeEditor.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kMinSep = 48.0f;
constexpr float kHandleSize = 28.0f;
constexpr float kHandleHalf = kHandleSize * 0.5f;
constexpr float kHitSize = 44.0f;
constexpr float kHitHalf = kHitSize * 0.5f;
constexpr float kGridStep = 4.0f;

struct Pt
{
    float x, y;
};
struct Poly
{
    static constexpr int kMaxPoints = 128;
    std::array<Pt, kMaxPoints> p{};
    int n = 0;
    void add(float x, float y) noexcept
    {
        if (n < kMaxPoints)
            p[static_cast<std::size_t>(n++)] = {x, y};
    }
};

// The shape as a polyline in plot coordinates (x monotonic) inside `plot`, for the model's window.
Poly shape(const EnvelopeModel& m, RectF plot)
{
    Poly poly;
    const float w = std::max(1e-4f, m.windowS);
    auto X = [&](float s) { return plot.x + plot.w * std::clamp(s / w, 0.0f, 1.0f); };
    const float top = plot.y, bottom = plot.bottom(), right = plot.right();

    if (! m.isAdsrActive())
    {
        const float xa = X(std::max(0.0f, m.attackS));
        poly.add(plot.x, bottom);
        if (m.a == EnvCurve::Curve && xa - plot.x > 4) // bowed attack: fast rise (quadratic, control near the top-left)
            for (int i = 1; i <= 16; ++i)              // lint-ok: curve segments
            {
                const float t = static_cast<float>(i) / 16.0f;
                const float cx = plot.x + (xa - plot.x) * 0.1f, cy = top + (bottom - top) * 0.05f;
                poly.add((1 - t) * (1 - t) * plot.x + 2 * t * (1 - t) * cx + t * t * xa,
                         (1 - t) * (1 - t) * bottom + 2 * t * (1 - t) * cy + t * t * top);
            }
        else
            poly.add(xa, top);
        const float holdS = EnvelopeEditor::holdAnchorS(m);
        if (m.holdInf || holdS >= w)
        {
            poly.add(right, top);
            return poly;
        }
        const float xh = X(holdS);
        poly.add(xh, top);
        if (m.releaseInf)
        {
            poly.add(right, top);
            return poly;
        }
        const float xr = X(holdS + std::max(0.0f, m.releaseS));
        if (m.r == EnvCurve::Curve && xr - xh > 4) // kit mock: Q(xh + 60, bottom − 20) at a 585 lpx release
        {
            const float cx = xh + (xr - xh) * 0.103f, cy = bottom - (bottom - top) * 0.053f;
            for (int i = 1; i <= 40; ++i) // lint-ok: curve segments
            {
                const float t = static_cast<float>(i) / 40.0f;
                poly.add((1 - t) * (1 - t) * xh + 2 * t * (1 - t) * cx + t * t * xr,
                         (1 - t) * (1 - t) * top + 2 * t * (1 - t) * cy + t * t * bottom);
            }
        }
        else
            poly.add(xr, bottom);
        if (xr < right)
            poly.add(right, bottom);
        return poly;
    }

    // ADSR / AHDSR
    const float yPeak = top;
    const float yBase = bottom;
    const float ySus = yBase - (yBase - yPeak) * std::clamp(m.sustain01, 0.0f, 1.0f);

    // Segment 1 (Attack): (plot.x, yBase) -> (xA, yPeak)
    const float aS = std::max(0.0f, m.attackS);
    const float xA = X(aS);
    poly.add(plot.x, yBase);
    if (m.a == EnvCurve::Curve && xA - plot.x > 4.0f)
    {
        const float cx = plot.x + (xA - plot.x) * 0.1f;
        const float cy = yPeak + (yBase - yPeak) * 0.05f;
        for (int i = 1; i <= 16; ++i) // lint-ok: curve segments
        {
            const float t = static_cast<float>(i) / 16.0f;
            poly.add((1 - t) * (1 - t) * plot.x + 2 * t * (1 - t) * cx + t * t * xA,
                     (1 - t) * (1 - t) * yBase + 2 * t * (1 - t) * cy + t * t * yPeak);
        }
    }
    else
        poly.add(xA, yPeak);

    // Segment 2 (Optional finite Hold): flat to (xH, yPeak)
    const float holdS = EnvelopeEditor::holdAnchorS(m);
    const float xH = X(holdS);
    if (! m.holdInf && m.holdS > m.attackS)
        poly.add(xH, yPeak);

    // Segment 3 (Decay): (xH, yPeak) -> (xD, ySus)
    const float xD = X(EnvelopeEditor::sustainStartS(m));
    if (m.r == EnvCurve::Curve && xD - xH > 4.0f && std::fabs(ySus - yPeak) > 1.0f)
    {
        const float cx = xH + (xD - xH) * 0.103f;
        const float cy = ySus - (ySus - yPeak) * 0.053f;
        for (int i = 1; i <= 24; ++i) // lint-ok: curve segments
        {
            const float t = static_cast<float>(i) / 24.0f;
            poly.add((1 - t) * (1 - t) * xH + 2 * t * (1 - t) * cx + t * t * xD,
                     (1 - t) * (1 - t) * yPeak + 2 * t * (1 - t) * cy + t * t * ySus);
        }
    }
    else
        poly.add(xD, ySus);

    // Segment 4 (Sustain plateau)
    const float susEndS = EnvelopeEditor::sustainEndS(m);
    if (m.releaseInf || susEndS >= w)
    {
        poly.add(right, ySus);
        return poly;
    }
    const float xS = X(susEndS);
    poly.add(xS, ySus);

    // Segment 5 (Release): (xS, ySus) -> (xR, yBase)
    const float xR = X(EnvelopeEditor::releaseEndS(m));
    if (m.r == EnvCurve::Curve && xR - xS > 4.0f && std::fabs(yBase - ySus) > 1.0f)
    {
        const float cx = xS + (xR - xS) * 0.103f;
        const float cy = yBase - (yBase - ySus) * 0.053f;
        for (int i = 1; i <= 40; ++i) // lint-ok: curve segments
        {
            const float t = static_cast<float>(i) / 40.0f;
            poly.add((1 - t) * (1 - t) * xS + 2 * t * (1 - t) * cx + t * t * xR,
                     (1 - t) * (1 - t) * ySus + 2 * t * (1 - t) * cy + t * t * yBase);
        }
    }
    else
        poly.add(xR, yBase);
    if (xR < right)
        poly.add(right, yBase);
    return poly;
}

std::array<Pt, EnvelopeEditor::kHandleCount> computeHandleCentres(const EnvelopeModel& m, RectF panel) noexcept
{
    const auto plot = EnvelopeEditor::plotOf(panel);
    const float minX = plot.x + kHitHalf;
    const float maxX = std::max(minX, plot.right() - kHitHalf);
    const float minY = plot.y + kHitHalf;
    const float maxY = std::max(minY, plot.bottom() - kHitHalf);

    const bool adsr = m.isAdsrActive();
    std::array<Pt, EnvelopeEditor::kHandleCount> c{};

    // 0 (A)
    c[0] = {EnvelopeEditor::xOf(m, std::max(0.0f, m.attackS), panel), plot.y + kHitHalf};

    // 1 (D)
    c[1] = {EnvelopeEditor::xOf(m, EnvelopeEditor::sustainStartS(m), panel),
            EnvelopeEditor::yOf(adsr ? m.sustain01 : 1.0f, panel)};

    // 2 (S)
    if (! adsr)
    {
        c[2] = {m.holdInf ? (plot.right() - 42.0f) : EnvelopeEditor::xOf(m, EnvelopeEditor::holdAnchorS(m), panel),
                plot.y + kHitHalf};
    }
    else if (m.releaseInf)
    {
        const float sx = std::min(plot.right() - 72.0f,
                                  std::max(plot.x + plot.w * 0.65f,
                                           EnvelopeEditor::xOf(m, EnvelopeEditor::sustainStartS(m), panel) + kMinSep));
        c[2] = {sx, EnvelopeEditor::yOf(m.sustain01, panel)};
    }
    else
    {
        c[2] = {EnvelopeEditor::xOf(m, EnvelopeEditor::sustainEndS(m), panel), EnvelopeEditor::yOf(m.sustain01, panel)};
    }

    // 3 (R)
    const bool rInf = m.releaseInf || (! adsr && m.holdInf);
    c[3] = {rInf ? (plot.right() - kHitHalf) : EnvelopeEditor::xOf(m, EnvelopeEditor::releaseEndS(m), panel),
            plot.bottom() - kHitHalf};

    for (auto& pt : c)
    {
        pt.x = std::clamp(pt.x, minX, maxX);
        pt.y = std::clamp(pt.y, minY, maxY);
    }

    // Deterministic 2-pass anti-overlap horizontal spacing (kMinSep = 48 lpx).
    for (std::size_t i = 1; i < c.size(); ++i)
    {
        if (std::fabs(c[i].y - c[i - 1].y) < kMinSep && c[i].x < c[i - 1].x + kMinSep)
            c[i].x = std::min(maxX, c[i - 1].x + kMinSep);
    }
    for (int i = EnvelopeEditor::kHandleCount - 2; i >= 0; --i)
    {
        const auto idx = static_cast<std::size_t>(i);
        if (std::fabs(c[idx + 1].y - c[idx].y) < kMinSep && c[idx].x > c[idx + 1].x - kMinSep)
            c[idx].x = std::max(minX, c[idx + 1].x - kMinSep);
    }
    return c;
}

void stroke(DrawList& dl, const Poly& poly, float width, std::uint32_t c)
{
    for (int i = 1; i < poly.n; ++i)
    {
        const auto a = poly.p[static_cast<std::size_t>(i - 1)], b = poly.p[static_cast<std::size_t>(i)];
        glyph::line(dl, a.x, a.y, b.x, b.y, width, c);
    }
}

void dashed(DrawList& dl, const Poly& poly, float width, std::uint32_t c)
{
    constexpr float on = 6, off = 5;
    float phase = 0;
    for (int i = 1; i < poly.n; ++i)
    {
        const auto a = poly.p[static_cast<std::size_t>(i - 1)], b = poly.p[static_cast<std::size_t>(i)];
        const float len = std::hypot(b.x - a.x, b.y - a.y);
        float s = 0;
        while (s < len)
        {
            const float cycle = std::fmod(phase + s, on + off);
            const float step = cycle < on ? std::min(on - cycle, len - s) : std::min(on + off - cycle, len - s);
            if (cycle < on)
            {
                const float t0 = s / len, t1 = (s + step) / len;
                glyph::line(dl, a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0, a.x + (b.x - a.x) * t1,
                            a.y + (b.y - a.y) * t1, width, c);
            }
            s += std::max(step, 0.5f);
        }
        phase += len;
    }
}

float yAt(const Poly& poly, float x) noexcept
{
    for (int i = 1; i < poly.n; ++i)
    {
        const auto a = poly.p[static_cast<std::size_t>(i - 1)], b = poly.p[static_cast<std::size_t>(i)];
        if (x <= b.x)
            return b.x - a.x < 1e-3f ? b.y : a.y + (b.y - a.y) * (x - a.x) / (b.x - a.x);
    }
    return poly.p[static_cast<std::size_t>(poly.n - 1)].y;
}

void handle(DrawList& dl, const UiContext& ctx, RectF r, std::string_view letter, bool inf, bool focused)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(r, p.surface3, rad);
    dl.stroke(r, p.borderStrong, ctx.style.outlineWidth, rad);
    dl.text(r.x + 14, r.y + (inf ? 11 : 15), Align::Centre, TextStyleId::Label, p.text1, letter);
    if (inf)
        dl.text(r.x + 14, r.y + 22, Align::Centre, TextStyleId::Caption, p.text2, "\xE2\x88\x9E");
    if (focused)
        dl.stroke({r.x - 4, r.y - 4, 36, 36}, p.accent, ctx.style.focusOutlineWidth, rad);
}
} // namespace

float EnvelopeEditor::holdAnchorS(const EnvelopeModel& m) noexcept
{
    if (! m.isAdsrActive())
        return std::max(0.0f, std::max(m.attackS, m.holdS));
    const float a = std::max(0.0f, m.attackS);
    return (! m.holdInf && m.holdS > a) ? m.holdS : a;
}

float EnvelopeEditor::sustainStartS(const EnvelopeModel& m) noexcept
{
    if (! m.isAdsrActive())
        return std::max(0.0f, m.attackS);
    return holdAnchorS(m) + static_cast<float>(std::max(0.0, m.decayS));
}

float EnvelopeEditor::sustainEndS(const EnvelopeModel& m) noexcept
{
    if (! m.isAdsrActive())
        return m.holdInf ? std::max(1e-4f, m.windowS) : holdAnchorS(m);
    return sustainStartS(m) + std::max(0.05f, std::max(1e-4f, m.windowS) * 0.20f);
}

float EnvelopeEditor::releaseEndS(const EnvelopeModel& m) noexcept
{
    if (! m.isAdsrActive())
        return (m.holdInf || m.releaseInf) ? std::max(1e-4f, m.windowS) : (holdAnchorS(m) + std::max(0.0f, m.releaseS));
    return m.releaseInf ? std::max(1e-4f, m.windowS) : (sustainEndS(m) + std::max(0.0f, m.releaseS));
}

float EnvelopeEditor::xOf(const EnvelopeModel& m, float s, RectF panel) noexcept
{
    const auto plot = plotOf(panel);
    return plot.x + plot.w * std::clamp(s / std::max(1e-4f, m.windowS), 0.0f, 1.0f);
}

float EnvelopeEditor::yOf(float level01, RectF panel) noexcept
{
    const auto plot = plotOf(panel);
    return plot.bottom() - plot.h * std::clamp(level01, 0.0f, 1.0f);
}

float EnvelopeEditor::fitWindow(const EnvelopeModel& m) noexcept
{
    float target = 0.0f;
    if (! m.isAdsrActive())
    {
        const float holdS = holdAnchorS(m);
        if (m.holdInf)
            target = std::max(m.attackS / 0.3f, 0.1f) * 1.0f;
        else if (m.releaseInf)
            target = holdS / 0.55f;
        else
            target = (holdS + m.releaseS) / 0.85f;
        target = std::max(target, 0.1f);
        if (m.holdInf && m.attackS < 0.03f)
            target = 1.0f; // the default rectangle: a 1 s window
    }
    else
    {
        const float tD = sustainStartS(m);
        if (m.releaseInf)
            target = std::max(tD / 0.55f, 0.2f);
        else
            target = std::max((tD + std::max(0.0f, m.releaseS)) / 0.65f, 0.2f);
    }
    if (target < 1.0f)
        return std::ceil(target / 0.1f - 1e-3f) * 0.1f;
    if (target < 10.0f)
        return std::ceil(target - 1e-3f);
    return std::ceil(target / 5.0f - 1e-3f) * 5.0f;
}

RectF EnvelopeEditor::handleRect(const EnvelopeModel& m, int h, RectF panel) noexcept
{
    const auto c = computeHandleCentres(m, panel);
    const auto idx = static_cast<std::size_t>(std::clamp(h, 0, kHandleCount - 1));
    return {c[idx].x - kHandleHalf, c[idx].y - kHandleHalf, kHandleSize, kHandleSize};
}

RectF EnvelopeEditor::handleHitRect(const EnvelopeModel& m, int h, RectF panel) noexcept
{
    const auto c = computeHandleCentres(m, panel);
    const auto idx = static_cast<std::size_t>(std::clamp(h, 0, kHandleCount - 1));
    const float hx = std::round((c[idx].x - kHitHalf) / kGridStep) * kGridStep;
    const float hy = std::round((c[idx].y - kHitHalf) / kGridStep) * kGridStep;
    return {hx, hy, kHitSize, kHitSize};
}

void EnvelopeEditor::draw(DrawList& dl, const UiContext& ctx, const EnvelopeModel& m, RectF panel)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(panel, p.surface1, rad);
    dl.stroke(panel, p.borderStrong, ctx.style.outlineWidth, rad);
    const auto plot = plotOf(panel);
    for (int k = 0; k < 6; ++k) // lint-ok: the six time ticks (five intervals)
    {
        const float xx = plot.x + plot.w * static_cast<float>(k) / 5;
        draw::vline(dl, xx, plot.y, plot.bottom(), p.border);
        char lab[24];
        const float s = m.windowS * static_cast<float>(k) / 5;
        if (k == 0)
            std::snprintf(lab, sizeof lab, "0");
        else if (m.sync) // UID-728: note values — sixteenths of a bar reduced (1/16, 1/4 …), then bars
        {
            const double steps = static_cast<double>(s) * static_cast<double>(m.bpm) / 15.0;
            if (steps >= 15.5)
            {
                const double bars = std::round(steps / 16.0 * 10.0) / 10.0;
                std::snprintf(lab, sizeof lab, "%g BAR%s", std::min(bars, 999.0), bars > 1.0 ? "S" : "");
            }
            else
            {
                int n = std::max(1, static_cast<int>(std::lround(steps))), d = 16;
                while (n % 2 == 0 && d > 1)
                    n /= 2, d /= 2;
                std::snprintf(lab, sizeof lab, "%d/%d", n, d);
            }
        }
        else if (m.windowS < 2.0f)
            std::snprintf(lab, sizeof lab, "%d ms", static_cast<int>(std::lround(s * 1000)));
        else
            std::snprintf(lab, sizeof lab, "%g s", static_cast<double>(std::round(s * 10) / 10));
        dl.text(xx, plot.bottom() + 24, Align::Centre, TextStyleId::Caption, p.text3, lab);
    }
    draw::hline(dl, plot.x, plot.right(), plot.bottom(), p.borderStrong);
    char vel[8];
    std::snprintf(vel, sizeof vel, "%d", m.velocity);
    dl.text(plot.x - 8, plot.y + 4, Align::Right, TextStyleId::Caption, p.text3, vel);

    const auto poly = shape(m, plot);
    const auto fill = theme::withOpacity(m.colour, 0.12f);
    const float xEnd = poly.p[static_cast<std::size_t>(poly.n - 1)].x;
    for (float x = plot.x; x < xEnd; x += 2) // 12 % fill under the curve, 2 lpx columns
    {
        const float y = yAt(poly, x + 1);
        if (y < plot.bottom() - 0.5f)
            dl.fill({x, y, 2, plot.bottom() - y}, fill);
    }
    stroke(dl, poly, 2, m.colour);
    const bool showGate = m.gate && (m.isAdsrActive() ? ! m.releaseInf : ! m.holdInf);
    if (showGate) // GATE: dashed "pad release" marker at the end of hold / sustain
    {
        Poly marker;
        const float xg = xOf(m, m.isAdsrActive() ? sustainEndS(m) : holdAnchorS(m), panel);
        marker.add(xg, plot.y);
        marker.add(xg, plot.bottom());
        dashed(dl, marker, 1, p.text3);
    }
    if (m.lockGhost != nullptr)
    {
        auto ghost = *m.lockGhost;
        ghost.windowS = m.windowS;
        dashed(dl, shape(ghost, plot), 1.5f, p.mod);
    }
    if (m.playheadS >= 0)
    {
        const float x = xOf(m, m.playheadS, panel);
        const float y = yAt(poly, x);
        dl.fill({x - 7, y - 7, 14, 14}, p.playhead, 7);
    }
    handle(dl, ctx, handleRect(m, 0, panel), "A", false, m.activeHandle == 0);
    handle(dl, ctx, handleRect(m, 1, panel), "D", false, m.activeHandle == 1);
    handle(dl, ctx, handleRect(m, 2, panel), "S", ! m.isAdsrActive() && m.holdInf, m.activeHandle == 2);
    handle(dl, ctx, handleRect(m, 3, panel), "R", m.releaseInf, m.activeHandle == 3);
}

void EnvelopeEditor::drawThumb(DrawList& dl, const UiContext&, RectF r, const EnvelopeModel& m)
{
    const float x0 = r.x + 14, y0 = r.y + 12, y1 = r.bottom() - 10, w = r.w - 28;
    const float total = std::max(1e-3f, m.windowS);
    const auto fill = theme::withOpacity(m.colour, 0.12f);

    if (! m.isAdsrActive())
    {
        // kit_track env_thumb(): attack / hold / release as fractions of the thumbnail (hold INF = 55 %).
        const float a = std::min(1.0f, m.attackS / total),
                    hd = m.holdInf ? 1.0f : std::min(1.0f, holdAnchorS(m) / total),
                    rl = m.releaseInf ? 1.0f : std::min(1.0f, m.releaseS / total);
        const float xa = x0 + a * w * 0.3f;
        const float xh = x0 + w * (hd >= 1 ? 0.55f : 0.3f + hd * 0.3f);
        const float xr = xh + w * 0.45f * rl;
        Poly poly;
        poly.add(x0, y1);
        poly.add(xa, y0);
        poly.add(xh, y0);
        poly.add(xr, y1);
        for (float x = x0; x < xr; x += 2)
        {
            const float y = yAt(poly, x + 1);
            dl.fill({x, y, 2, y1 - y}, fill);
        }
        stroke(dl, poly, 2, m.colour);
        return;
    }

    const float ySus = y1 - (y1 - y0) * std::clamp(m.sustain01, 0.0f, 1.0f);
    auto tx = [&](float s) { return x0 + w * std::clamp(s / total, 0.0f, 1.0f); };
    const float xa = tx(std::max(0.0f, m.attackS));
    const float xh = tx(holdAnchorS(m));
    const float xd = tx(sustainStartS(m));
    const float xs = m.releaseInf ? (x0 + w) : tx(sustainEndS(m));
    const float xr = m.releaseInf ? (x0 + w) : tx(releaseEndS(m));
    Poly poly;
    poly.add(x0, y1);
    poly.add(xa, y0);
    if (! m.holdInf && m.holdS > std::max(0.0f, m.attackS))
        poly.add(xh, y0);
    poly.add(xd, ySus);
    poly.add(xs, ySus);
    if (! m.releaseInf)
        poly.add(xr, y1);
    const float xEnd = poly.p[static_cast<std::size_t>(poly.n - 1)].x;
    for (float x = x0; x < xEnd; x += 2)
    {
        const float y = yAt(poly, x + 1);
        if (y < y1 - 0.5f)
            dl.fill({x, y, 2, y1 - y}, fill);
    }
    stroke(dl, poly, 2, m.colour);
}
} // namespace gui
