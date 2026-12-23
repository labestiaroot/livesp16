// Utility, CLAP Plugin Macro Faders, and GainTest animated 60fps effect visuals.
// Uses fxvis::layout::* SSOT rects and drawMeterBar/dbToNorm helpers from VisualDraw.h. Zero heap allocs per frame.
#include "base/Limits.h"
#include "gui/screens/effects/visuals/VisualDraw.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>

namespace gui::screens::fxvis
{
namespace
{
bool isTelemetryActive(const VisualModel& m) noexcept
{
    return m.playing || (m.telemetry != nullptr && m.telemetry->valid != 0 && m.telemetry->active != 0);
}

float safeClamp01(float v, float fallback = 0.0f) noexcept
{
    return std::clamp(std::isfinite(v) ? v : fallback, 0.0f, 1.0f);
}

void drawPanel(DrawList& dl, const tk::Palette& p, RectF r)
{
    dl.fill(r, p.surface1, 4);
    dl.stroke(r, p.border, 1.0f, 4);
}

std::array<float, 2> readLevelNorm(const VisualModel& m, bool output) noexcept
{
    if (m.telemetry != nullptr && m.telemetry->valid != 0)
    {
        const auto& db = output ? m.telemetry->outDb : m.telemetry->inDb;
        return {dbToNorm(db[0]), dbToNorm(db[1])};
    }
    const auto& lv = output ? m.out : m.in;
    return {safeClamp01(lv[0]), safeClamp01(lv[1])};
}

float readPeakDb(const VisualModel& m, bool output) noexcept
{
    if (m.telemetry != nullptr && m.telemetry->valid != 0)
    {
        const auto& db = output ? m.telemetry->outDb : m.telemetry->inDb;
        return std::max(std::isfinite(db[0]) ? db[0] : -96.0f, std::isfinite(db[1]) ? db[1] : -96.0f);
    }
    const auto& lv = output ? m.out : m.in;
    const float pk = std::max(safeClamp01(lv[0]), safeClamp01(lv[1]));
    return pk <= 0.001f ? -96.0f : (-60.0f + pk * 66.0f);
}

void formatDbShort(float db, char* buf, std::size_t cap) noexcept
{
    if (! std::isfinite(db) || db <= -59.5f)
        std::snprintf(buf, cap, "-inf");
    else if (std::fabs(db) < 0.05f)
        std::snprintf(buf, cap, "0.0 dB");
    else
        std::snprintf(buf, cap, "%+.1f dB", static_cast<double>(db));
}

std::uint32_t meterFillCol(const tk::Palette& p, float norm01, float opacity) noexcept
{
    const std::uint32_t col = (norm01 >= 0.88f) ? p.meterHigh : (norm01 >= 0.72f ? p.meterMid : p.meterLow);
    return theme::withOpacity(col, opacity);
}

std::string_view truncateUtf8(std::string_view s, std::size_t maxBytes) noexcept
{
    if (s.size() <= maxBytes)
        return s;
    std::size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0u) == 0x80u)
        --cut;
    return s.substr(0, cut);
}

// ================================================================================================ UtilityVisual
class UtilityVisual final : public FxVisual
{
public:
    explicit UtilityVisual(RectF zone) : FxVisual(zone), diamond_(5) {}
    std::string_view kind() const noexcept override { return "utility"; }
    bool setModel(const VisualModel& m) override
    {
        model_ = m;
        return true;
    }
    bool dirty(double) const override { return isTelemetryActive(model_); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);
        buildCorrelAndScope(dl, p, fxvis::layout::utilityCorrelRect(zone_));
        buildWidthGainPad(dl, p, fxvis::layout::utilityPadRect(zone_));
        buildPanBar(dl, p, fxvis::layout::utilityPanBarRect(zone_));
        buildMeters(dl, p, fxvis::layout::utilityMetersRect(zone_));
    }

private:
    void buildCorrelAndScope(DrawList& dl, const tk::Palette& p, RectF r) const
    {
        if (r.w < 40.0f || r.h < 40.0f)
            return;
        drawPanel(dl, p, r);

        const bool compact = r.h < 170.0f;
        const float x0 = r.x + 10.0f, x1 = r.right() - 10.0f, bw = std::max(10.0f, x1 - x0);
        const float splitY = r.y + r.h * (compact ? 0.44f : 0.38f);

        // Top half: Phase Correlometer (-1 .. 0 .. +1).
        const bool hasTel = model_.telemetry != nullptr && model_.telemetry->valid != 0;
        const float rawCorr =
            hasTel && std::isfinite(model_.telemetry->correlation) ? model_.telemetry->correlation : 1.0f;
        const float corr = std::clamp(rawCorr, -1.0f, 1.0f);
        const std::uint32_t corrCol = (corr >= 0.2f) ? p.meterLow : (corr >= -0.2f ? p.warn : p.meterHigh);

        const float capY = r.y + (compact ? 10.0f : 14.0f);
        dl.text(x0, capY, Align::Left, TextStyleId::Caption, p.text3, "PHASE");
        char buf[24]{};
        std::snprintf(buf, sizeof buf, "%+.2f", static_cast<double>(corr));
        dl.text(x1, capY, Align::Right, TextStyleId::Caption, theme::withOpacity(corrCol, model_.opacity), buf);

        const RectF barR{x0, r.y + (compact ? 22.0f : 30.0f), bw, compact ? 10.0f : 14.0f};
        dl.fill(barR, p.bg, 2);
        dl.stroke(barR, p.border, 1.0f, 2);
        const float midX = barR.x + barR.w * 0.5f;
        const float tipX = midX + corr * (barR.w * 0.5f - 2.0f);
        if (std::fabs(tipX - midX) > 0.5f)
            dl.fill({std::min(midX, tipX), barR.y + 1.0f, std::fabs(tipX - midX), barR.h - 2.0f},
                    theme::withOpacity(corrCol, 0.78f * model_.opacity), 1);
        vline(dl, midX, barR.y - 2.0f, barR.bottom() + 2.0f, p.text2, 1.5f);
        dl.fill({tipX - 1.5f, barR.y - 1.0f, 3.0f, barR.h + 2.0f}, theme::withOpacity(corrCol, model_.opacity), 1);

        const float tickY = barR.bottom() + (compact ? 9.0f : 12.0f);
        dl.text(x0, tickY, Align::Left, TextStyleId::Caption, p.text3, "-1");
        dl.text(midX, tickY, Align::Centre, TextStyleId::Caption, p.text3, "0");
        dl.text(x1, tickY, Align::Right, TextStyleId::Caption, p.text3, "+1");
        hline(dl, x0, x1, splitY, theme::withOpacity(p.border, 0.7f));

        // Bottom half: Stereo Width Vectorscope Diamond pulsing with live signal level.
        const RectF scopeR{x0, splitY + 4.0f, bw, std::max(24.0f, r.bottom() - splitY - (compact ? 14.0f : 22.0f))};
        const float vcx = scopeR.x + scopeR.w * 0.5f, vcy = scopeR.y + scopeR.h * 0.5f;
        const auto inN = readLevelNorm(model_, false), outN = readLevelNorm(model_, true);
        const float liveLv = std::max({inN[0], inN[1], outN[0], outN[1]});
        const float pulse = 0.72f + 0.28f * liveLv;
        const float width01 = safeClamp01(model_.utilWidth01, 0.5f);
        const float ry = std::max(8.0f, std::min(scopeR.h * 0.42f, scopeR.w * 0.36f)) * pulse;
        const float rx = std::min(scopeR.w * 0.45f, 2.0f * width01 * ry);

        hline(dl, scopeR.x + 4.0f, scopeR.right() - 4.0f, vcy, theme::withOpacity(p.border, 0.45f));
        vline(dl, vcx, scopeR.y + 2.0f, scopeR.bottom() - 2.0f, theme::withOpacity(p.border, 0.45f));

        const std::uint32_t strokeCol = ink(model_, p, 0.75f + 0.25f * liveLv);
        if (rx < 1.5f)
        {
            vline(dl, vcx, vcy - ry, vcy + ry, strokeCol, 2.5f);
        }
        else
        {
            constexpr int kSlices = 10;
            const std::uint32_t fillCol = ink(model_, p, 0.14f + 0.12f * liveLv);
            const float sliceH = std::max(1.5f, (2.0f * ry) / static_cast<float>(kSlices));
            for (int i = 0; i < kSlices; ++i)
            {
                const float fy = -ry + (static_cast<float>(i) + 0.5f) * sliceH;
                const float halfW = rx * std::clamp(1.0f - std::fabs(fy) / std::max(1.0f, ry), 0.0f, 1.0f);
                if (halfW > 0.5f)
                    dl.fill({vcx - halfW, vcy + fy - sliceH * 0.5f, 2.0f * halfW, sliceH}, fillCol);
            }
            const std::array<float, 5> xs{vcx, vcx + rx, vcx, vcx - rx, vcx};
            const std::array<float, 5> ys{vcy - ry, vcy, vcy + ry, vcy, vcy - ry};
            diamond_.build(xs.data(), ys.data(), 5, 2.0f, NAN);
            diamond_.emit(dl, strokeCol, 0);
        }

        std::snprintf(buf, sizeof buf, "WIDTH %d%%", static_cast<int>(std::lround(width01 * 200.0f)));
        dl.text(vcx, r.bottom() - (compact ? 7.0f : 10.0f), Align::Centre, TextStyleId::Caption, p.text2, buf);
    }

    void buildWidthGainPad(DrawList& dl, const tk::Palette& p, RectF r) const
    {
        if (r.w < 32.0f || r.h < 32.0f)
            return;
        drawPanel(dl, p, r);

        const float cx = r.x + r.w * 0.5f, cy = r.y + r.h * 0.5f;
        hline(dl, r.x + 2.0f, r.right() - 2.0f, cy, theme::withOpacity(p.borderStrong, 0.75f));
        vline(dl, cx, r.y + 2.0f, r.bottom() - 2.0f, theme::withOpacity(p.borderStrong, 0.75f));

        dl.text(r.x + 8.0f, r.y + 12.0f, Align::Left, TextStyleId::Caption, p.text2, "GAIN");
        dl.text(r.right() - 8.0f, r.bottom() - 10.0f, Align::Right, TextStyleId::Caption, p.text2, "WIDTH");
        dl.text(r.right() - 8.0f, cy - 8.0f, Align::Right, TextStyleId::Caption, p.text3, "0 dB");
        dl.text(cx + 6.0f, r.y + 12.0f, Align::Left, TextStyleId::Caption, p.text3, "100%");

        const float w01 = safeClamp01(model_.utilWidth01, 0.5f), g01 = safeClamp01(model_.utilGain01, 0.5f);
        const float hx = r.x + 8.0f + w01 * std::max(0.0f, r.w - 16.0f);
        const float hy = r.y + 8.0f + (1.0f - g01) * std::max(0.0f, r.h - 16.0f);

        if (std::fabs(hx - cx) > 1.0f && std::fabs(hy - cy) > 1.0f)
            dl.fill({std::min(cx, hx), std::min(cy, hy), std::fabs(hx - cx), std::fabs(hy - cy)}, ink(model_, p, 0.14f),
                    2);
        hline(dl, r.x + 4.0f, r.right() - 4.0f, hy, ink(model_, p, 0.35f));
        vline(dl, hx, r.y + 4.0f, r.bottom() - 4.0f, ink(model_, p, 0.35f));

        dl.fill({hx - 11.0f, hy - 11.0f, 22.0f, 22.0f}, ink(model_, p, 0.22f), 11.0f);
        dl.fill({hx - 7.0f, hy - 7.0f, 14.0f, 14.0f}, ink(model_, p, 0.60f), 7.0f);
        dl.fill({hx - 4.0f, hy - 4.0f, 8.0f, 8.0f}, theme::withOpacity(p.text1, model_.opacity), 4.0f);
    }

    void buildPanBar(DrawList& dl, const tk::Palette& p, RectF r) const
    {
        if (r.w < 40.0f || r.h < 18.0f)
            return;
        drawPanel(dl, p, r);

        const float cy = r.y + r.h * 0.5f;
        const float pan01 = safeClamp01(model_.utilPan01, 0.5f);
        const int panVal = static_cast<int>(std::lround((pan01 - 0.5f) * 100.0f));
        char valBuf[24]{};
        if (panVal == 0)
            std::snprintf(valBuf, sizeof valBuf, "C");
        else
            std::snprintf(valBuf, sizeof valBuf, "%c%d", panVal < 0 ? 'L' : 'R', std::abs(panVal));

        dl.text(r.x + 10.0f, cy, Align::Left, TextStyleId::Caption, p.text2, "PAN");
        dl.text(r.right() - 10.0f, cy, Align::Right, TextStyleId::Caption, p.text1, valBuf);

        const RectF track{r.x + 48.0f, cy - 5.0f, std::max(24.0f, r.w - 96.0f), 10.0f};
        dl.fill(track, p.bg, 2);
        dl.stroke(track, p.border, 1.0f, 2);
        const float midX = track.x + track.w * 0.5f, thumbX = track.x + pan01 * track.w;
        if (std::fabs(thumbX - midX) > 0.5f)
            dl.fill({std::min(midX, thumbX), track.y + 1.0f, std::fabs(thumbX - midX), track.h - 2.0f},
                    ink(model_, p, 0.55f), 1);
        vline(dl, midX, track.y - 3.0f, track.bottom() + 3.0f, p.text3, 1.5f);
        dl.fill({thumbX - 4.0f, track.y - 3.0f, 8.0f, track.h + 6.0f}, ink(model_, p), 2);
        vline(dl, thumbX, track.y - 1.0f, track.bottom() + 1.0f, p.text1, 1.5f);
    }

    void buildMeters(DrawList& dl, const tk::Palette& p, RectF r) const
    {
        if (r.w < 36.0f || r.h < 40.0f)
            return;
        drawPanel(dl, p, r);

        const bool compact = r.h < 170.0f;
        const float cx = r.x + r.w * 0.5f;
        dl.text(cx, r.y + (compact ? 10.0f : 14.0f), Align::Centre, TextStyleId::Caption, p.text2, "OUT L/R");

        const auto outN = readLevelNorm(model_, true);
        const float mTop = r.y + (compact ? 22.0f : 28.0f), mBot = r.bottom() - (compact ? 24.0f : 38.0f);
        const float mH = std::max(14.0f, mBot - mTop);
        const float barW = std::clamp((r.w - 30.0f) * 0.5f, 8.0f, 24.0f), gap = 8.0f;
        const float startX = cx - barW - gap * 0.5f;
        drawMeterBar(dl, p, {startX, mTop, barW, mH}, outN[0], meterFillCol(p, outN[0], model_.opacity));
        drawMeterBar(dl, p, {startX + barW + gap, mTop, barW, mH}, outN[1], meterFillCol(p, outN[1], model_.opacity));

        if (! compact)
        {
            dl.text(startX + barW * 0.5f, mBot + 9.0f, Align::Centre, TextStyleId::Caption, p.text3, "L");
            dl.text(startX + barW + gap + barW * 0.5f, mBot + 9.0f, Align::Centre, TextStyleId::Caption, p.text3, "R");
        }
        const float gainDb = -60.0f + 84.0f * safeClamp01(model_.utilGain01, 0.5f);
        char gainBuf[24]{};
        if (std::fabs(gainDb) < 0.05f)
            std::snprintf(gainBuf, sizeof gainBuf, "GAIN 0.0");
        else
            std::snprintf(gainBuf, sizeof gainBuf, "%+.1f dB", static_cast<double>(gainDb));
        dl.text(cx, r.bottom() - (compact ? 9.0f : 12.0f), Align::Centre, TextStyleId::Caption, p.text1, gainBuf);
    }

    mutable Polyline diamond_;
};

// ================================================================================================ PluginVisual
class PluginVisual final : public FxVisual
{
public:
    explicit PluginVisual(RectF zone) : FxVisual(zone) {}
    std::string_view kind() const noexcept override { return "plugin"; }
    bool setModel(const VisualModel& m) override
    {
        model_ = m;
        return true;
    }
    bool dirty(double) const override { return isTelemetryActive(model_); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);
        const int macroCount = std::min(base::kKnobs, static_cast<int>(model_.knob01.size()));
        const std::uint32_t accentCol = model_.colour != 0 ? model_.colour : p.accent;
        for (int i = 0; i < macroCount; ++i)
            buildMacroFader(dl, p, fxvis::layout::pluginMacroRect(zone_, i), i, accentCol);
        buildMeters(dl, p, fxvis::layout::pluginMetersRect(zone_));
    }

private:
    void buildMacroFader(DrawList& dl, const tk::Palette& p, RectF r, int idx, std::uint32_t accentCol) const
    {
        if (r.w < 24.0f || r.h < 40.0f)
            return;
        const bool active = (model_.activeMacro == idx), compact = r.h < 170.0f;
        const auto u = static_cast<std::size_t>(idx);
        const float v01 = safeClamp01(model_.knob01[u]);

        dl.fill(r, p.surface1, 4);
        dl.stroke(r, active ? p.accent : p.border, active ? 2.0f : 1.0f, 4);

        const float cx = r.x + r.w * 0.5f;
        char fallbackBuf[24]{};
        std::snprintf(fallbackBuf, sizeof fallbackBuf, "M%d", idx + 1);
        const std::size_t maxChars = std::max<std::size_t>(4, static_cast<std::size_t>(r.w / 10.0f));
        const std::string_view label =
            model_.knobLabels[u].empty() ? std::string_view(fallbackBuf) : truncateUtf8(model_.knobLabels[u], maxChars);
        dl.text(cx, r.y + (compact ? 11.0f : 16.0f), Align::Centre, TextStyleId::Caption, active ? p.text1 : p.text2,
                label);

        const float trackTop = r.y + (compact ? 24.0f : 34.0f), trackBot = r.bottom() - (compact ? 22.0f : 32.0f);
        const float trackH = std::max(16.0f, trackBot - trackTop);
        const float grooveW = std::clamp(r.w * 0.22f, 8.0f, 18.0f);
        const RectF groove{cx - grooveW * 0.5f, trackTop, grooveW, trackH};
        dl.fill(groove, p.bg, 2);
        dl.stroke(groove, p.border, 1.0f, 2);

        const float fillH = trackH * v01;
        if (fillH > 0.5f)
            dl.fill({groove.x + 1.0f, groove.bottom() - fillH, std::max(1.0f, groove.w - 2.0f), fillH},
                    theme::withOpacity(accentCol, (active ? 0.85f : 0.58f) * model_.opacity), 1);

        const float thumbW = std::max(12.0f, r.w - 16.0f), thumbH = 8.0f;
        const float thumbY = std::clamp(groove.bottom() - fillH - thumbH * 0.5f, groove.y, groove.bottom() - thumbH);
        const RectF thumb{cx - thumbW * 0.5f, thumbY, thumbW, thumbH};
        dl.fill(thumb, active ? p.text1 : p.surface3, 2);
        dl.stroke(thumb, theme::withOpacity(accentCol, model_.opacity), 1.5f, 2);
        hline(dl, thumb.x + 4.0f, thumb.right() - 4.0f, thumb.y + thumb.h * 0.5f, active ? p.bg : p.text1, 1.0f);

        char pctBuf[24]{};
        std::snprintf(pctBuf, sizeof pctBuf, "%d%%", static_cast<int>(std::lround(v01 * 100.0f)));
        dl.text(cx, r.bottom() - (compact ? 10.0f : 14.0f), Align::Centre, TextStyleId::Caption,
                active ? p.text1 : p.text2, pctBuf);
    }

    void buildMeters(DrawList& dl, const tk::Palette& p, RectF r) const
    {
        if (r.w < 44.0f || r.h < 40.0f)
            return;
        drawPanel(dl, p, r);

        const bool compact = r.h < 170.0f;
        const float halfW = r.w * 0.5f;
        const float inCx = r.x + halfW * 0.5f, outCx = r.x + halfW * 1.5f;
        const float capY = r.y + (compact ? 10.0f : 14.0f);
        dl.text(inCx, capY, Align::Centre, TextStyleId::Caption, p.text2, "IN");
        dl.text(outCx, capY, Align::Centre, TextStyleId::Caption, p.text2, "OUT");
        vline(dl, r.x + halfW, r.y + 8.0f, r.bottom() - 8.0f, theme::withOpacity(p.border, 0.55f));

        const float mTop = r.y + (compact ? 22.0f : 28.0f), mBot = r.bottom() - (compact ? 22.0f : 30.0f);
        const float mH = std::max(14.0f, mBot - mTop), barW = std::clamp((halfW - 22.0f) * 0.5f, 6.0f, 18.0f);

        auto drawPair = [&](float cx, bool output)
        {
            const auto norm = readLevelNorm(model_, output);
            drawMeterBar(dl, p, {cx - barW - 2.0f, mTop, barW, mH}, norm[0], meterFillCol(p, norm[0], model_.opacity));
            drawMeterBar(dl, p, {cx + 2.0f, mTop, barW, mH}, norm[1], meterFillCol(p, norm[1], model_.opacity));
            char dbBuf[24]{};
            formatDbShort(readPeakDb(model_, output), dbBuf, sizeof dbBuf);
            dl.text(cx, r.bottom() - (compact ? 9.0f : 13.0f), Align::Centre, TextStyleId::Caption, p.text3, dbBuf);
        };
        drawPair(inCx, false);
        drawPair(outCx, true);
    }
};

// ================================================================================================ GainTestVisual
class GainTestVisual final : public FxVisual
{
public:
    explicit GainTestVisual(RectF zone) : FxVisual(zone) {}
    std::string_view kind() const noexcept override { return "gainTest"; }
    bool setModel(const VisualModel& m) override
    {
        model_ = m;
        return true;
    }
    bool dirty(double) const override { return isTelemetryActive(model_); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);

        const RectF inner{zone_.x + 16.0f, zone_.y + 12.0f, std::max(0.0f, zone_.w - 32.0f),
                          std::max(0.0f, zone_.h - 24.0f)};
        if (inner.w < 120.0f || inner.h < 40.0f)
            return;

        const bool compact = inner.h < 170.0f;
        const float sideW = std::floor((inner.w - 24.0f) * 0.30f);
        const float centerW = std::max(40.0f, inner.w - 2.0f * sideW - 24.0f);
        const RectF inBay{inner.x, inner.y, sideW, inner.h};
        const RectF ctrBay{inBay.right() + 12.0f, inner.y, centerW, inner.h};
        const RectF outBay{ctrBay.right() + 12.0f, inner.y, sideW, inner.h};
        drawPanel(dl, p, inBay);
        drawPanel(dl, p, ctrBay);
        drawPanel(dl, p, outBay);

        const float mTop = inner.y + (compact ? 22.0f : 30.0f), mBot = inner.bottom() - (compact ? 22.0f : 32.0f);
        const float mH = std::max(16.0f, mBot - mTop);

        constexpr std::array<float, 5> kGridDb{0.0f, -6.0f, -12.0f, -24.0f, -48.0f};
        constexpr std::array<const char*, 5> kGridLbl{"0", "-6", "-12", "-24", "-48"};
        const std::uint32_t gridCol = theme::withOpacity(p.border, 0.55f);
        for (std::size_t i = 0; i < kGridDb.size(); ++i)
        {
            const float y = mBot - dbToNorm(kGridDb[i]) * mH;
            hline(dl, inBay.x + 8.0f, inBay.right() - 8.0f, y, gridCol);
            hline(dl, outBay.x + 8.0f, outBay.right() - 8.0f, y, gridCol);
            dl.text(ctrBay.x + 12.0f, y, Align::Left, TextStyleId::Caption, p.text3, kGridLbl[i]);
            dl.text(ctrBay.right() - 12.0f, y, Align::Right, TextStyleId::Caption, p.text3, kGridLbl[i]);
        }

        const float inDb = readPeakDb(model_, false), outDb = readPeakDb(model_, true);
        auto drawStereoBay = [&](RectF bay, std::string_view title, bool output, float peakDb)
        {
            const float cx = bay.x + bay.w * 0.5f, hdrY = bay.y + (compact ? 10.0f : 15.0f);
            dl.text(bay.x + 10.0f, hdrY, Align::Left, TextStyleId::Caption, p.text2, title);
            char dbBuf[24]{};
            formatDbShort(peakDb, dbBuf, sizeof dbBuf);
            dl.text(bay.right() - 10.0f, hdrY, Align::Right, TextStyleId::Caption, p.text1, dbBuf);

            const auto norm = readLevelNorm(model_, output);
            const float barW = std::clamp((bay.w - 56.0f) * 0.5f, 12.0f, 42.0f), gap = 14.0f;
            const float xL = cx - barW - gap * 0.5f, xR = cx + gap * 0.5f;
            drawMeterBar(dl, p, {xL, mTop, barW, mH}, norm[0], meterFillCol(p, norm[0], model_.opacity));
            drawMeterBar(dl, p, {xR, mTop, barW, mH}, norm[1], meterFillCol(p, norm[1], model_.opacity));

            const float chY = bay.bottom() - (compact ? 9.0f : 14.0f);
            dl.text(xL + barW * 0.5f, chY, Align::Centre, TextStyleId::Caption, p.text3, "L");
            dl.text(xR + barW * 0.5f, chY, Align::Centre, TextStyleId::Caption, p.text3, "R");
        };
        drawStereoBay(inBay, "IN L/R", false, inDb);
        drawStereoBay(outBay, "OUT L/R", true, outDb);

        const float ctrCx = ctrBay.x + ctrBay.w * 0.5f, ctrCy = ctrBay.y + ctrBay.h * 0.5f;
        const float cardW = std::max(80.0f, ctrBay.w - 96.0f), cardH = compact ? 64.0f : 112.0f;
        const RectF card{ctrCx - cardW * 0.5f, ctrCy - cardH * 0.5f, cardW, cardH};
        dl.fill(card, p.surface2, 4);
        dl.stroke(card, ink(model_, p, 0.7f), 1.5f, 4);
        dl.text(ctrCx, card.y + (compact ? 16.0f : 26.0f), Align::Centre,
                compact ? TextStyleId::Caption : TextStyleId::BodyStrong, p.text1, "GAIN TEST");

        char inStr[24]{}, outStr[24]{}, lineBuf[48]{};
        formatDbShort(inDb, inStr, sizeof inStr);
        formatDbShort(outDb, outStr, sizeof outStr);
        std::snprintf(lineBuf, sizeof lineBuf, "IN %s", inStr);
        dl.text(ctrCx, ctrCy + (compact ? 2.0f : 4.0f), Align::Centre, TextStyleId::Caption, p.text2, lineBuf);
        std::snprintf(lineBuf, sizeof lineBuf, "OUT %s", outStr);
        dl.text(ctrCx, card.bottom() - (compact ? 12.0f : 22.0f), Align::Centre,
                compact ? TextStyleId::Caption : TextStyleId::BodyStrong, ink(model_, p), lineBuf);
    }
};
} // namespace

std::unique_ptr<FxVisual> makeUtilityVisual(RectF zone)
{
    return std::make_unique<UtilityVisual>(zone);
}
std::unique_ptr<FxVisual> makePluginVisual(RectF zone)
{
    return std::make_unique<PluginVisual>(zone);
}
std::unique_ptr<FxVisual> makeGainTestVisual(RectF zone)
{
    return std::make_unique<GainTestVisual>(zone);
}
} // namespace gui::screens::fxvis
