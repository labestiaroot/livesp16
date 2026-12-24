// meters (compressor, studioComp, masterLimiter) and duckEnvelope (ducker) — full-canvas 3-zone 60 fps dynamics
// visuals: transfer/envelope curve (left), live 96-sample scrolling input + GR curtain history (center), and
// IN | GR | OUT | SC meters with clickable SC badge (right). All Polylines are preallocated in constructors so
// build() performs zero heap allocations.
#include "gui/core/UiState.h"
#include "gui/screens/effects/visuals/VisualDraw.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

namespace gui::screens::fxvis
{
namespace
{
constexpr double kFlashMs = 150.0;
constexpr std::size_t kHistoryLen = 96;
constexpr float kMinDb = -60.0f;
constexpr float kMaxDb = 0.0f;
constexpr float kGrMaxDb = 30.0f;

float safeFinite(float v, float fallback) noexcept
{
    return std::isfinite(v) ? v : fallback;
}

float normToDb(float n01) noexcept
{
    return kMinDb + std::clamp(safeFinite(n01, 0.0f), 0.0f, 1.0f) * (kMaxDb - kMinDb);
}

float transferEval(float inNorm, float thrNorm, float ratio, bool softKnee) noexcept
{
    const float in = std::clamp(inNorm, 0.0f, 1.0f);
    const float thr = std::clamp(thrNorm, 0.0f, 1.0f);
    const float r = std::max(ratio, 1.0f);
    const float knee = softKnee ? 0.18f : 0.0f;
    float out = in;
    if (in > thr + knee * 0.5f)
    {
        out = thr + (in - thr) / r;
    }
    else if (knee > 0.0f && in > thr - knee * 0.5f)
    {
        const float d = in - thr + knee * 0.5f;
        out = in + (1.0f / r - 1.0f) * d * d / (2.0f * knee);
    }
    return std::clamp(out, 0.0f, 1.0f);
}

void drawDashedHLine(DrawList& dl, float xa, float xb, float y, std::uint32_t col, float dash = 6.0f, float gap = 4.0f,
                     float w = 1.0f)
{
    if (xb <= xa)
        return;
    const float step = dash + gap;
    for (float x = xa; x < xb; x += step)
        dl.fill({x, y - w * 0.5f, std::min(dash, xb - x), w}, col);
}

void drawDashedVLine(DrawList& dl, float x, float ya, float yb, std::uint32_t col, float dash = 6.0f, float gap = 4.0f,
                     float w = 1.0f)
{
    if (yb <= ya)
        return;
    const float step = dash + gap;
    for (float y = ya; y < yb; y += step)
        dl.fill({x - w * 0.5f, y, w, std::min(dash, yb - y)}, col);
}

void formatDbReadout(char* buf, std::size_t cap, float db) noexcept
{
    const float clean = safeFinite(db, -96.0f);
    if (clean <= -59.5f)
        std::snprintf(buf, cap, "-inf");
    else
        std::snprintf(buf, cap, "%.1f", static_cast<double>(clean));
}

void formatGrReadout(char* buf, std::size_t cap, float grAbsDb) noexcept
{
    const float clean = std::max(0.0f, safeFinite(grAbsDb, 0.0f));
    if (clean < 0.05f)
        std::snprintf(buf, cap, "0.0");
    else
        std::snprintf(buf, cap, "-%.1f", static_cast<double>(std::min(clean, 99.9f)));
}

RectF transferGraphRect(RectF tr) noexcept
{
    return {tr.x + 8.0f, tr.y + 18.0f, std::max(0.0f, tr.w - 16.0f), std::max(0.0f, tr.h - 26.0f)};
}

RectF duckGraphRect(RectF tr) noexcept
{
    return {tr.x + 26.0f, tr.y + 38.0f, std::max(0.0f, tr.w - 34.0f), std::max(0.0f, tr.h - 46.0f)};
}

void drawDynamicsHistory(DrawList& dl, const tk::Palette& p, const VisualModel& model, RectF hist, float guideNorm01,
                         bool guideFromTop)
{
    if (hist.w <= 0.0f || hist.h <= 0.0f)
        return;
    dl.fill(hist, p.surface1, 4);
    dl.stroke(hist, p.border, 1.0f, 4);
    dl.text(hist.x + 8.0f, hist.y + 9.0f, Align::Left, TextStyleId::Caption, p.text3, "HISTORY");

    const RectF plot{hist.x + 6.0f, hist.y + 18.0f, std::max(0.0f, hist.w - 12.0f), std::max(0.0f, hist.h - 24.0f)};
    if (plot.w <= 1.0f || plot.h <= 1.0f)
        return;

    const std::uint32_t gridCol = theme::withOpacity(p.border, 0.45f);
    for (int g = 1; g < 4; ++g)
    {
        const float frac = static_cast<float>(g) * 0.25f;
        hline(dl, plot.x, plot.right(), plot.y + plot.h * frac, gridCol);
        vline(dl, plot.x + plot.w * frac, plot.y, plot.bottom(), gridCol);
    }

    const auto* tel = model.telemetry;
    if (tel != nullptr && tel->valid != 0)
    {
        const std::size_t head = (static_cast<std::size_t>(tel->historyHead) + 1u) % kHistoryLen;
        const float colStep = plot.w / static_cast<float>(kHistoryLen);
        const float barW = std::max(1.5f, colStep + 0.25f);
        const std::uint32_t inFillCol = ink(model, p, 0.24f);
        const std::uint32_t inEdgeCol = ink(model, p, 0.55f);

        for (std::size_t i = 0; i < kHistoryLen; ++i)
        {
            const std::size_t idx = (head + i) % kHistoryLen;
            const float bx = plot.x + static_cast<float>(i) * colStep;
            const float cw = std::min(barW, plot.right() - bx);
            if (cw <= 0.0f)
                continue;

            const float inDb = safeFinite(tel->inHistory[idx], -96.0f);
            const float inNorm = dbToNorm(inDb, kMinDb, kMaxDb);
            if (inNorm > 0.005f)
            {
                const float ih = std::clamp(inNorm * plot.h, 1.5f, plot.h);
                const float iy = plot.bottom() - ih;
                dl.fill({bx, iy, cw, ih}, inFillCol);
                dl.fill({bx, iy, cw, std::min(1.5f, ih)}, inEdgeCol);
            }

            const float grDbVal = safeFinite(tel->grHistory[idx], 0.0f);
            const float grNorm = std::clamp(std::abs(grDbVal) / kGrMaxDb, 0.0f, 1.0f);
            if (grNorm > 0.005f)
            {
                const float gh = std::clamp(grNorm * plot.h, 1.5f, plot.h);
                const std::uint32_t grCol = grNorm > 0.55f ? p.meterHigh : p.warn;
                dl.fill({bx, plot.y, cw, gh}, theme::withOpacity(grCol, 0.34f * model.opacity));
                dl.fill({bx, plot.y + gh - std::min(2.0f, gh), cw, std::min(2.0f, gh)},
                        theme::withOpacity(grCol, 0.85f * model.opacity));
            }
        }
    }

    const float gNorm = std::clamp(guideNorm01, 0.0f, 1.0f);
    const float guideY = guideFromTop ? (plot.y + gNorm * plot.h) : (plot.bottom() - gNorm * plot.h);
    drawDashedHLine(dl, plot.x, plot.right(), guideY, theme::withOpacity(p.text2, 0.72f * model.opacity));
}

void drawDynamicsMeters(DrawList& dl, const tk::Palette& p, const VisualModel& model, RectF zone, bool drawThrMarker)
{
    const RectF m = fxvis::layout::dynamicsMetersRect(zone);
    if (m.w <= 0.0f || m.h <= 0.0f)
        return;

    const float colW = std::max(0.0f, (m.w - 18.0f) / 4.0f);
    const float headerY = m.y + 8.0f;
    const float footerY = m.bottom() - 8.0f;
    const float barTop = m.y + 18.0f;
    const float barBot = m.bottom() - 18.0f;
    const float barH = std::max(4.0f, barBot - barTop);

    const auto* tel = model.telemetry;
    const bool hasTel = (tel != nullptr && tel->valid != 0);
    const float pairGap = 3.0f;
    const float stereoBarW = std::clamp((colW - 14.0f) * 0.5f, 6.0f, 18.0f);
    const float monoBarW = std::clamp(colW - 18.0f, 10.0f, 26.0f);
    const std::uint32_t sigCol = theme::withOpacity(p.meterLow, model.opacity);

    char numBuf[24]{};

    // Column 0: IN (stereo L/R + optional threshold triangle + dB readout).
    {
        const float colX = m.x;
        dl.text(colX + colW * 0.5f, headerY, Align::Centre, TextStyleId::Caption, p.text2, "IN");
        const float inL = hasTel ? dbToNorm(tel->inDb[0]) : std::clamp(safeFinite(model.in[0], 0.0f), 0.0f, 1.0f);
        const float inR = hasTel ? dbToNorm(tel->inDb[1]) : std::clamp(safeFinite(model.in[1], 0.0f), 0.0f, 1.0f);
        const float pairW = stereoBarW * 2.0f + pairGap;
        const float startX =
            drawThrMarker ? (colX + std::max(2.0f, (colW - pairW - 8.0f) * 0.5f)) : (colX + (colW - pairW) * 0.5f);
        drawMeterBar(dl, p, {startX, barTop, stereoBarW, barH}, inL, sigCol, false);
        drawMeterBar(dl, p, {startX + stereoBarW + pairGap, barTop, stereoBarW, barH}, inR, sigCol, false);

        if (drawThrMarker)
        {
            const float ty = barBot - std::clamp(model.threshold, 0.0f, 1.0f) * barH;
            const float tx = startX + pairW + 2.0f;
            for (int k = 0; k < 4; ++k)
                dl.fill({tx + static_cast<float>(k) * 1.5f, ty - static_cast<float>(k) - 1.0f, 1.5f,
                         static_cast<float>(k) * 2.0f + 2.0f},
                        theme::withOpacity(p.text1, model.opacity));
        }

        const float inPeakDb = hasTel ? std::max(safeFinite(tel->inDb[0], -96.0f), safeFinite(tel->inDb[1], -96.0f))
                                      : normToDb(std::max(inL, inR));
        formatDbReadout(numBuf, sizeof(numBuf), inPeakDb);
        dl.text(colX + colW * 0.5f, footerY, Align::Centre, TextStyleId::Caption, p.text3, numBuf);
    }

    // Column 1: GR (top-down bar + negative dB readout).
    {
        const float colX = m.x + (colW + 6.0f);
        dl.text(colX + colW * 0.5f, headerY, Align::Centre, TextStyleId::Caption, p.text2, "GR");
        const float grAbsDb = hasTel ? std::abs(safeFinite(tel->grDb, 0.0f))
                                     : std::clamp(safeFinite(model.gainReduction, 0.0f), 0.0f, 1.0f) * kGrMaxDb;
        const float grNorm = std::clamp(grAbsDb / kGrMaxDb, 0.0f, 1.0f);
        const std::uint32_t grCol =
            grNorm > 0.01f ? theme::withOpacity(p.warn, model.opacity) : theme::withOpacity(p.text2, model.opacity);
        drawMeterBar(dl, p, {colX + (colW - monoBarW) * 0.5f, barTop, monoBarW, barH}, grNorm, grCol, true);

        formatGrReadout(numBuf, sizeof(numBuf), grAbsDb);
        dl.text(colX + colW * 0.5f, footerY, Align::Centre, TextStyleId::Caption, grNorm > 0.01f ? p.warn : p.text3,
                numBuf);
    }

    // Column 2: OUT (stereo L/R inside dynamicsOutMeterRect + dB readout).
    {
        const RectF outR = fxvis::layout::dynamicsOutMeterRect(zone);
        dl.text(outR.x + outR.w * 0.5f, headerY, Align::Centre, TextStyleId::Caption, p.text2, "OUT");
        const float outL = hasTel ? dbToNorm(tel->outDb[0]) : std::clamp(safeFinite(model.out[0], 0.0f), 0.0f, 1.0f);
        const float outRVal = hasTel ? dbToNorm(tel->outDb[1]) : std::clamp(safeFinite(model.out[1], 0.0f), 0.0f, 1.0f);
        const float pairW = stereoBarW * 2.0f + pairGap;
        const float startX = outR.x + (outR.w - pairW) * 0.5f;
        drawMeterBar(dl, p, {startX, barTop, stereoBarW, barH}, outL, sigCol, false);
        drawMeterBar(dl, p, {startX + stereoBarW + pairGap, barTop, stereoBarW, barH}, outRVal, sigCol, false);

        const float outPeakDb = hasTel ? std::max(safeFinite(tel->outDb[0], -96.0f), safeFinite(tel->outDb[1], -96.0f))
                                       : normToDb(std::max(outL, outRVal));
        formatDbReadout(numBuf, sizeof(numBuf), outPeakDb);
        dl.text(outR.x + outR.w * 0.5f, footerY, Align::Centre, TextStyleId::Caption, p.text3, numBuf);
    }

    // Column 3: SC level bar above the clickable SC badge.
    {
        const float colX = m.x + 3.0f * (colW + 6.0f);
        const RectF scR = fxvis::layout::dynamicsScBadgeRect(zone);
        const bool scOn = model.sidechainEnabled || (hasTel && tel->scActive != 0);
        dl.text(colX + colW * 0.5f, headerY, Align::Centre, TextStyleId::Caption, scOn ? p.accent : p.text3, "SC");

        const float scBarH = std::max(4.0f, scR.y - 6.0f - barTop);
        const float scNorm = hasTel ? dbToNorm(tel->scDb) : 0.0f;
        const std::uint32_t scFill = theme::withOpacity(scOn ? p.accent : p.text3, model.opacity);
        drawMeterBar(dl, p, {colX + (colW - monoBarW) * 0.5f, barTop, monoBarW, scBarH}, scNorm, scFill, false);
        drawBadge(dl, p, scR, "SC", scOn, p.accent);
    }
}

class Meters final : public FxVisual
{
public:
    static constexpr int kPoints = 65;
    explicit Meters(RectF zone) : FxVisual(zone), transfer_(kPoints), diagonal_(kPoints) {}
    std::string_view kind() const noexcept override { return "meters"; }

    bool setModel(const VisualModel& m) override
    {
        const bool changed = ! built_ || m.threshold != model_.threshold || m.ratio != model_.ratio ||
                             m.softKnee != model_.softKnee || m.effect != model_.effect;
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        const RectF graph = transferGraphRect(fxvis::layout::dynamicsTransferRect(zone_));
        const float thr = std::clamp(model_.threshold, 0.0f, 1.0f);
        const float ratio = std::max(model_.ratio, 1.0f);
        for (int i = 0; i < kPoints; ++i)
        {
            const float in = static_cast<float>(i) / static_cast<float>(kPoints - 1);
            const float out = transferEval(in, thr, ratio, model_.softKnee);
            xs_[static_cast<std::size_t>(i)] = graph.x + in * graph.w;
            ys_[static_cast<std::size_t>(i)] = graph.bottom() - out * graph.h;
            dx_[static_cast<std::size_t>(i)] = xs_[static_cast<std::size_t>(i)];
            dy_[static_cast<std::size_t>(i)] = graph.bottom() - in * graph.h;
        }
        transfer_.build(xs_.data(), ys_.data(), kPoints, 2.0f, NAN);
        diagonal_.build(dx_.data(), dy_.data(), kPoints, 1.0f, NAN);
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);

        // Left Zone: Transfer curve (-60..0 dB in vs out) + threshold/ceiling guide + live ballistic dot.
        const RectF tr = fxvis::layout::dynamicsTransferRect(zone_);
        const RectF graph = transferGraphRect(tr);
        dl.fill(tr, p.surface1, 4);
        dl.stroke(tr, p.border, 1.0f, 4);
        dl.text(tr.x + 8.0f, tr.y + 9.0f, Align::Left, TextStyleId::Caption, p.text3, "TRANSFER");

        const bool isLimiter = (model_.effect == "masterLimiter");
        const float thr = std::clamp(model_.threshold, 0.0f, 1.0f);
        const float thrDb = isLimiter ? (-12.0f + 12.0f * std::clamp(model_.knob01[1], 0.0f, 1.0f)) : normToDb(thr);
        char capBuf[32]{};
        if (isLimiter || model_.ratio >= 50.0f)
            std::snprintf(capBuf, sizeof(capBuf), "%s %.0fdB  INF:1", isLimiter ? "CEIL" : "THR",
                          static_cast<double>(thrDb));
        else
            std::snprintf(capBuf, sizeof(capBuf), "THR %.0fdB  %.1f:1", static_cast<double>(thrDb),
                          static_cast<double>(std::max(model_.ratio, 1.0f)));
        dl.text(tr.right() - 8.0f, tr.y + 9.0f, Align::Right, TextStyleId::Caption, p.text2, capBuf);

        const std::uint32_t gridCol = theme::withOpacity(p.border, 0.45f);
        for (int g = 1; g < 4; ++g)
        {
            const float frac = static_cast<float>(g) * 0.25f;
            hline(dl, graph.x, graph.right(), graph.y + graph.h * frac, gridCol);
            vline(dl, graph.x + graph.w * frac, graph.y, graph.bottom(), gridCol);
        }

        diagonal_.emit(dl, p.border, 0);

        const float thrX = graph.x + thr * graph.w;
        const float thrY = graph.bottom() - thr * graph.h;
        const std::uint32_t guideCol = theme::withOpacity(p.text2, 0.65f * model_.opacity);
        drawDashedHLine(dl, graph.x, graph.right(), thrY, guideCol);
        drawDashedVLine(dl, thrX, graph.y, graph.bottom(), guideCol);
        dl.text(graph.x + 4.0f, std::clamp(thrY - 7.0f, graph.y + 6.0f, graph.bottom() - 6.0f), Align::Left,
                TextStyleId::Caption, p.text3, isLimiter ? "CEIL" : "THR");

        transfer_.emit(dl, ink(model_, p), 0);

        const auto* tel = model_.telemetry;
        const bool hasTel = (tel != nullptr && tel->valid != 0);
        float liveInNorm = 0.0f;
        if (hasTel)
        {
            const float peakDb = std::max(safeFinite(tel->inDb[0], -96.0f), safeFinite(tel->inDb[1], -96.0f));
            liveInNorm = dbToNorm(peakDb, kMinDb, kMaxDb);
        }
        else
        {
            liveInNorm =
                std::clamp(std::max(safeFinite(model_.in[0], 0.0f), safeFinite(model_.in[1], 0.0f)), 0.0f, 1.0f);
        }
        const float liveOutNorm = transferEval(liveInNorm, thr, model_.ratio, model_.softKnee);
        const float dotX = graph.x + liveInNorm * graph.w;
        const float dotY = graph.bottom() - liveOutNorm * graph.h;
        const std::uint32_t dotCol = ink(model_, p);
        dl.fill({dotX - 9.0f, dotY - 9.0f, 18.0f, 18.0f}, theme::withOpacity(dotCol, 0.24f * model_.opacity), 9.0f);
        dl.stroke({dotX - 7.0f, dotY - 7.0f, 14.0f, 14.0f}, theme::withOpacity(dotCol, 0.72f * model_.opacity), 1.5f,
                  7.0f);
        dl.fill({dotX - 3.5f, dotY - 3.5f, 7.0f, 7.0f}, p.text1, 3.5f);

        // Center Zone: Live 96-sample scrolling input silhouette + GR curtain + threshold guide.
        drawDynamicsHistory(dl, p, model_, fxvis::layout::dynamicsHistoryRect(zone_), thr, false);

        // Right Zone: IN | GR | OUT | SC meters + clickable SC badge.
        drawDynamicsMeters(dl, p, model_, zone_, true);
    }

    bool dirty(double) const override
    {
        return model_.playing ||
               (model_.telemetry != nullptr && model_.telemetry->valid != 0 && model_.telemetry->active != 0);
    }

private:
    bool built_ = false;
    Polyline transfer_, diagonal_;
    std::array<float, kPoints> xs_{}, ys_{}, dx_{}, dy_{};
};

class DuckEnvelope final : public FxVisual
{
public:
    static constexpr int kPoints = 161;
    explicit DuckEnvelope(RectF zone) : FxVisual(zone), shape_(kPoints) {}
    std::string_view kind() const noexcept override { return "duckEnvelope"; }

    bool setModel(const VisualModel& m) override
    {
        const bool changed = ! built_ || m.attackFraction != model_.attackFraction ||
                             m.releaseFraction != model_.releaseFraction || m.attackCurve != model_.attackCurve ||
                             m.releaseCurve != model_.releaseCurve || m.duckDepth != model_.duckDepth;
        model_ = m;
        if (model_.sidechainEnabled && model_.sidechainKind != 0)
            number_.set("SC");
        else
            number_.format("%d", model_.sourceTrack);
        if (! changed)
            return false;
        built_ = true;
        const RectF graph = duckGraphRect(fxvis::layout::dynamicsTransferRect(zone_));
        const float w = graph.w;
        const float depth = std::clamp(model_.duckDepth, 0.0f, 1.0f);
        const float floor = graph.y + graph.h * depth;
        const float lead = std::min(8.0f, w * 0.08f);
        const float usableW = std::max(1.0f, w - lead);
        ax_ = graph.x + lead + usableW * std::clamp(model_.attackFraction, 0.0f, 0.45f);
        rx_ = std::min(graph.right(), ax_ + usableW * std::clamp(model_.releaseFraction, 0.05f, 0.9f));
        floor_ = floor;

        auto bend = [](float t, float c)
        { return c >= 0.0f ? std::pow(t, 1.0f + 2.0f * c) : 1.0f - std::pow(1.0f - t, 1.0f - 2.0f * c); };
        int n = 0;
        auto add = [&](float x, float y)
        {
            xs_[static_cast<std::size_t>(n)] = x;
            ys_[static_cast<std::size_t>(n)] = y;
            ++n;
        };
        add(graph.x, graph.y);
        add(graph.x + lead, graph.y);
        constexpr int kSeg = 70;
        for (int i = 1; i <= kSeg; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(kSeg);
            add(graph.x + lead + (ax_ - graph.x - lead) * t, graph.y + (floor - graph.y) * bend(t, model_.attackCurve));
        }
        for (int i = 1; i <= kSeg; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(kSeg);
            const float r = 1.0f - std::pow(1.0f - t, 2.2f);
            add(ax_ + (rx_ - ax_) * t, floor + (graph.y - floor) * bend(r, model_.releaseCurve));
        }
        add(graph.right(), graph.y);
        shape_.build(xs_.data(), ys_.data(), n, 2.0f, graph.y);
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);

        // Left Zone: SOURCE TRIGGER chip + ducking envelope curve + live playhead dot.
        const RectF tr = fxvis::layout::dynamicsTransferRect(zone_);
        const RectF graph = duckGraphRect(tr);
        dl.fill(tr, p.surface1, 4);
        dl.stroke(tr, p.border, 1.0f, 4);

        const auto src = model_.sourceColour != 0 ? model_.sourceColour : ink(model_, p);
        const bool flash = (ctx.nowMs - model_.lastTriggerMs) < kFlashMs;
        dl.fill({tr.x + 8.0f, tr.y + 6.0f, 24.0f, 24.0f}, src, 4);
        dl.text(tr.x + 20.0f, tr.y + 18.0f, Align::Centre, TextStyleId::Caption, p.bg, number_.view());
        dl.stroke({tr.x + 6.0f, tr.y + 4.0f, 28.0f, 28.0f}, flash ? p.text1 : src, flash ? 2.0f : 1.0f, 5);
        const std::string_view label = model_.sourceLabel[0] != '\0' ? std::string_view(model_.sourceLabel.data())
                                                                     : std::string_view("SOURCE TRIGGER");
        const auto labelCol = (model_.sidechainEnabled && model_.sidechainKind != 0) ? src : p.text2;
        dl.text(tr.x + 40.0f, tr.y + 18.0f, Align::Left, TextStyleId::Caption, labelCol, label);

        char depthBuf[12]{};
        std::snprintf(depthBuf, sizeof(depthBuf), "%d%%",
                      static_cast<int>(std::lround(std::clamp(model_.duckDepth, 0.0f, 1.0f) * 100.0f)));
        dl.text(tr.right() - 8.0f, tr.y + 18.0f, Align::Right, TextStyleId::Caption, p.text3, depthBuf);

        static constexpr std::string_view kMarks[] = {"0", "50", "100"};
        const std::uint32_t gridCol = theme::withOpacity(p.border, 0.55f);
        for (int v = 0; v < 3; ++v)
        {
            const float y = graph.y + graph.h * 0.5f * static_cast<float>(v);
            hline(dl, graph.x, graph.right(), y, gridCol);
            dl.text(graph.x - 4.0f, y, Align::Right, TextStyleId::Caption, p.text3, kMarks[v]);
        }

        shape_.emit(dl, ink(model_, p), ink(model_, p, 0.14f));

        const auto* tel = model_.telemetry;
        const bool hasTel = (tel != nullptr && tel->valid != 0);
        const float depth = std::max(model_.duckDepth, 0.01f);
        float env = 0.55f;
        if (model_.playing || (hasTel && tel->active != 0))
        {
            const float rawEnv = (model_.envelope > 0.0f)
                                     ? (model_.envelope / depth)
                                     : (hasTel ? (std::abs(safeFinite(tel->grDb, 0.0f)) / (kGrMaxDb * depth)) : 0.0f);
            env = std::clamp(rawEnv, 0.0f, 1.0f);
        }
        const float dotX = ax_ + (rx_ - ax_) * (1.0f - env) * 0.6f;
        const float dotY = graph.y + (floor_ - graph.y) * env;
        dl.fill({dotX - 9.0f, dotY - 9.0f, 18.0f, 18.0f}, theme::withOpacity(p.playhead, 0.24f * model_.opacity), 9.0f);
        dl.fill({dotX - 4.5f, dotY - 4.5f, 9.0f, 9.0f}, p.playhead, 4.5f);

        // Center Zone: Live scrolling input silhouette + ducking GR curtain.
        drawDynamicsHistory(dl, p, model_, fxvis::layout::dynamicsHistoryRect(zone_),
                            std::clamp(model_.duckDepth, 0.0f, 1.0f), true);

        // Right Zone: IN | GR | OUT | SC meters + clickable SC badge.
        drawDynamicsMeters(dl, p, model_, zone_, false);
    }

    bool dirty(double) const override
    {
        return model_.playing ||
               (model_.telemetry != nullptr && model_.telemetry->valid != 0 && model_.telemetry->active != 0);
    }

private:
    bool built_ = false;
    float ax_ = 0.0f, rx_ = 0.0f, floor_ = 0.0f;
    Polyline shape_;
    std::array<float, kPoints> xs_{}, ys_{};
    FixedText<4> number_;
};
} // namespace

std::unique_ptr<FxVisual> makeMeters(RectF zone)
{
    return std::make_unique<Meters>(zone);
}

std::unique_ptr<FxVisual> makeDuckEnvelope(RectF zone)
{
    return std::make_unique<DuckEnvelope>(zone);
}
} // namespace gui::screens::fxvis
