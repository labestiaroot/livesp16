// delayTaps and decayCurve (screens/effects.md "Visual kinds"):
//   delayTaps (delay / delayBus / multiDelay): upper tone/HI CUT filter strip, rhythmic timeline with beat/ms grid,
//     live animated playhead, stereo ping-pong alternating L/R taps reacting to live telemetry->delayTapLevels[0..7],
//     and right-edge vertical Mix strip.
//   decayCurve (reverb / multiReverb): full-height DRY impulse, Pre-Delay gap with dashed separator, discrete early
//     reflections cloud, live-reactive diffuse exponential decay tail, HF damping contour, and vertical Mix strip.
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
bool isTelemetryLive(const VisualModel& m) noexcept
{
    return m.telemetry != nullptr && m.telemetry->valid != 0 && m.telemetry->active != 0;
}

float finiteClamp01(float v, float fallback = 0.0f) noexcept
{
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : fallback;
}

class DelayTaps final : public FxVisual
{
public:
    static constexpr int kTonePoints = 65;

    explicit DelayTaps(RectF zone) : FxVisual(zone), toneCurve_(kTonePoints) {}

    std::string_view kind() const noexcept override { return "delayTaps"; }

    bool setModel(const VisualModel& m) override
    {
        const float nextTone = finiteClamp01(m.delayTone01, 0.7f);
        const bool toneChanged = ! toneBuilt_ || std::abs(nextTone - builtTone_) > 1e-4f;
        model_ = m;
        if (toneChanged)
            rebuildToneCurve(nextTone);
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float op = finiteClamp01(model_.opacity, 1.0f);
        zoneBox(dl, p, zone_);

        drawToneStrip(dl, p, op);
        drawTimeline(dl, ctx, p, op);
        drawMixStrip(dl, p, fxvis::layout::rightMixStripRect(zone_), model_.mix, ink(model_, p), model_.opacity);
    }

    bool dirty(double) const override { return model_.playing || isTelemetryLive(model_); }

private:
    static float toneCutoffHz(float tone01) noexcept
    {
        return 250.0f * std::pow(20000.0f / 250.0f, std::clamp(tone01, 0.0f, 1.0f));
    }

    void rebuildToneCurve(float tone01) const
    {
        toneBuilt_ = true;
        builtTone_ = tone01;

        const RectF toneR = fxvis::layout::delayToneZoneRect(zone_);
        const float gx0 = toneR.x + 62.0f;
        const float gx1 = std::max(gx0 + 12.0f, toneR.right() - 56.0f);
        const float gy0 = toneR.y + 7.0f;
        const float gy1 = toneR.bottom() - 6.0f;
        const float gh = std::max(4.0f, gy1 - gy0);

        const float fc = toneCutoffHz(tone01);
        for (int i = 0; i < kTonePoints; ++i)
        {
            const float u = static_cast<float>(i) / static_cast<float>(kTonePoints - 1);
            const float freq = 20.0f * std::pow(1000.0f, u);
            const float r = freq / std::max(fc, 20.0f);
            const float mag = 1.0f / std::sqrt(1.0f + r * r * r * r);
            const float db = std::clamp(20.0f * std::log10(std::max(mag, 1e-4f)), -24.0f, 0.0f);
            const float norm = (db + 24.0f) / 24.0f;
            toneXs_[static_cast<std::size_t>(i)] = gx0 + u * (gx1 - gx0);
            toneYs_[static_cast<std::size_t>(i)] = gy1 - norm * gh;
        }
        toneCurve_.build(toneXs_.data(), toneYs_.data(), kTonePoints, 1.5f, gy1);
        toneDotX_ = std::clamp(logX(fc, gx0, gx1), gx0, gx1);
        toneDotY_ = gy1 - (21.0f / 24.0f) * gh; // -3 dB cutoff point
    }

    void drawToneStrip(DrawList& dl, const tk::Palette& p, float op) const
    {
        if (! toneBuilt_)
            rebuildToneCurve(finiteClamp01(model_.delayTone01, 0.7f));
        const RectF toneR = fxvis::layout::delayToneZoneRect(zone_);
        dl.fill(toneR, p.surface1, 2);
        dl.stroke(toneR, p.border, 1.0f, 2);

        const std::string_view label = (model_.effect == "multiDelay") ? "TONE" : "HI CUT";
        dl.text(toneR.x + 8.0f, toneR.y + toneR.h * 0.5f, Align::Left, TextStyleId::Caption, p.text2, label);

        const float gx0 = toneR.x + 62.0f;
        const float gx1 = std::max(gx0 + 12.0f, toneR.right() - 56.0f);
        hline(dl, gx0, gx1, toneR.bottom() - 6.0f, theme::withOpacity(p.border, 0.8f * op));
        toneCurve_.emit(dl, ink(model_, p, 0.90f), ink(model_, p, 0.16f));

        // Cutoff handle dot with soft halo.
        dl.fill({toneDotX_ - 5.0f, toneDotY_ - 5.0f, 10.0f, 10.0f}, ink(model_, p, 0.24f), 5);
        dl.fill({toneDotX_ - 3.0f, toneDotY_ - 3.0f, 6.0f, 6.0f}, ink(model_, p), 3);

        const float fc = toneCutoffHz(builtTone_);
        char hzBuf[20];
        if (fc >= 1000.0f)
            std::snprintf(hzBuf, sizeof(hzBuf), "%.1fk", static_cast<double>(fc / 1000.0f));
        else
            std::snprintf(hzBuf, sizeof(hzBuf), "%.0fHz", static_cast<double>(fc));
        dl.text(toneR.right() - 8.0f, toneR.y + toneR.h * 0.5f, Align::Right, TextStyleId::Caption, p.text3, hzBuf);
    }

    void drawTimeline(DrawList& dl, const UiContext& ctx, const tk::Palette& p, float op) const
    {
        const RectF tl = fxvis::layout::delayTimelineRect(zone_);
        dl.fill(tl, p.surface1, 2);
        dl.stroke(tl, p.border, 1.0f, 2);

        const float x0 = tl.x + 12.0f;
        const float x1 = std::max(x0 + 16.0f, tl.right() - 12.0f);
        const float w = x1 - x0;
        const float yTop = tl.y + 18.0f;
        const float yBot = std::max(yTop + 12.0f, tl.bottom() - 16.0f);
        const float innerH = yBot - yTop;

        const bool stereoSplit =
            (model_.bus || model_.effect == "multiDelay" || model_.effect == "delayBus") && model_.spread > 0.02f;
        const float base = stereoSplit ? (yTop + innerH * 0.5f) : yBot;
        const float full = stereoSplit ? (innerH * 0.44f) : (innerH * 0.90f);

        // Grid: 16 beat subdivisions when synced, ms ticks (250ms, 500ms, 1s, 1.5s) when free.
        if (model_.sync)
        {
            constexpr int kSyncSubdivisions = 16; // lint-ok: 16th-note subdivisions per bar
            const int divs = model_.beatLines > 0 ? model_.beatLines : kSyncSubdivisions;
            for (int i = 0; i <= divs; ++i)
            {
                const float gx = x0 + w * static_cast<float>(i) / static_cast<float>(divs);
                const bool isBar = (i == 0 || i == divs);
                const bool isBeat = (i % 4 == 0);
                const float alpha = isBar ? 0.72f : (isBeat ? 0.52f : 0.22f);
                vline(dl, gx, yTop, yBot, theme::withOpacity(p.play, alpha * op), isBar ? 1.5f : 1.0f);
                if (isBeat && i < divs)
                {
                    char beatBuf[24];
                    std::snprintf(beatBuf, sizeof(beatBuf), "%d", (i / 4) + 1);
                    dl.text(gx + 3.0f, tl.bottom() - 7.0f, Align::Left, TextStyleId::Caption, p.text3, beatBuf);
                }
            }
        }
        else
        {
            struct MsTick
            {
                float frac;
                const char* label;
            };
            constexpr MsTick kTicks[] = {{0.125f, "250ms"}, {0.25f, "500ms"}, {0.50f, "1s"}, {0.75f, "1.5s"}};
            for (const auto& tick : kTicks)
            {
                const float gx = x0 + w * tick.frac;
                vline(dl, gx, yTop, yBot, theme::withOpacity(p.borderStrong, 0.70f * op));
                dl.text(gx + 3.0f, tl.bottom() - 7.0f, Align::Left, TextStyleId::Caption, p.text3, tick.label);
            }
        }

        hline(dl, x0, x1, base, p.borderStrong);
        if (stereoSplit)
        {
            dl.text(tl.right() - 10.0f, yTop + 6.0f, Align::Right, TextStyleId::Caption, p.text3, "L");
            dl.text(tl.right() - 10.0f, yBot - 6.0f, Align::Right, TextStyleId::Caption, p.text3, "R");
        }

        // DRY impulse bar at x0.
        dl.fill({x0, base - full, 6.0f, full}, theme::withOpacity(p.text2, op), 2);
        dl.text(x0, tl.y + 9.0f, Align::Left, TextStyleId::Caption, p.text3, "DRY");

        // Repeating tap bars with live telemetry level boost on first 8 taps.
        const bool hasTel = model_.telemetry != nullptr && model_.telemetry->valid != 0;
        const float step = std::max(model_.tapFraction, 0.004f);
        const float fb = std::clamp(model_.feedback, 0.0f, 0.99f);
        float g = 1.0f;
        for (int k = 1; k < 256; ++k)
        {
            const float t = step * static_cast<float>(k);
            if (k > 1)
                g *= fb;
            if (t > 1.0f || g < 0.03f)
                break;

            float liveLvl = 0.0f;
            if (hasTel && k <= 8)
                liveLvl = finiteClamp01(model_.telemetry->delayTapLevels[static_cast<std::size_t>(k - 1)]);

            const float staticH = full * g * 0.85f;
            const float h = std::min(full, staticH + full * liveLvl * 0.35f);
            const float x = x0 + t * w - 3.0f;
            const bool down = stereoSplit && (k % 2 == 0);
            const float barY = down ? base : (base - h);

            if (liveLvl > 0.02f)
            {
                const float glowAlpha = std::clamp(0.16f + 0.34f * liveLvl, 0.0f, 0.50f);
                dl.fill({x - 3.0f, barY - 2.0f, 12.0f, h + 4.0f}, ink(model_, p, glowAlpha), 3);
            }
            const float barAlpha = std::clamp(0.72f + 0.28f * liveLvl, 0.0f, 1.0f);
            dl.fill({x, barY, 6.0f, h}, ink(model_, p, barAlpha), 2);
            if (liveLvl > 0.04f && h >= 4.0f)
            {
                const float tipY = down ? (barY + h - 3.0f) : barY;
                dl.fill({x, tipY, 6.0f, 3.0f}, theme::withOpacity(p.text1, (0.30f + 0.60f * liveLvl) * op), 1);
            }
        }

        // Animated playhead scanning smoothly across the timeline while active or playing.
        if (model_.playing || (hasTel && model_.telemetry->active != 0))
        {
            const double elapsedMs = std::max(0.0, ctx.nowMs - model_.lfoStartMs);
            const float phase01 = static_cast<float>(std::fmod(elapsedMs, 2000.0) / 2000.0);
            const float px = x0 + phase01 * w;
            dl.fill({px - 3.0f, yTop, 6.0f, innerH}, theme::withOpacity(p.playhead, 0.16f * op));
            vline(dl, px, yTop, yBot, theme::withOpacity(p.playhead, 0.85f * op), 1.5f);
        }
    }

    mutable bool toneBuilt_ = false;
    mutable float builtTone_ = -1.0f;
    mutable float toneDotX_ = 0.0f;
    mutable float toneDotY_ = 0.0f;
    mutable Polyline toneCurve_;
    mutable std::array<float, kTonePoints> toneXs_{}, toneYs_{};
};

class DecayCurve final : public FxVisual
{
public:
    static constexpr int kPoints = 122;

    explicit DecayCurve(RectF zone) : FxVisual(zone), tail_(kPoints), damp_(kPoints) {}

    std::string_view kind() const noexcept override { return "decayCurve"; }

    bool setModel(const VisualModel& m) override
    {
        const float liveOut = computeLiveOut(m);
        const bool paramChanged = ! built_ || m.preDelayFraction != model_.preDelayFraction ||
                                  m.lengthFraction != model_.lengthFraction || m.damping != model_.damping;
        const bool liveChanged = std::abs(liveOut - builtLiveOut_) > 0.005f;
        model_ = m;
        if (paramChanged || liveChanged)
            rebuildCurves(liveOut);
        return paramChanged;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float op = finiteClamp01(model_.opacity, 1.0f);
        zoneBox(dl, p, zone_);

        const float liveOut = computeLiveOut(model_);
        if (! built_ || std::abs(liveOut - builtLiveOut_) > 0.005f)
            rebuildCurves(liveOut);

        const RectF mainR = fxvis::layout::reverbMainRect(zone_);
        dl.fill(mainR, p.surface1, 2);
        dl.stroke(mainR, p.border, 1.0f, 2);

        const float x0 = mainR.x + 12.0f;
        const float x1 = std::max(x0 + 24.0f, mainR.right() - 12.0f);
        const float yTop = mainR.y + 18.0f;
        const float yBot = std::max(yTop + 16.0f, mainR.bottom() - 14.0f);
        const float plotH = yBot - yTop;

        hline(dl, x0, x1, yBot, p.borderStrong);

        // DRY impulse bar.
        dl.fill({x0, yTop, 6.0f, plotH}, theme::withOpacity(p.text2, op), 2);

        // Pre-Delay dashed vertical separator marker.
        constexpr float kDashLen = 5.0f;
        constexpr float kDashGap = 4.0f;
        const std::uint32_t dashCol = theme::withOpacity(p.borderStrong, 0.90f * op);
        for (float dy = yTop; dy < yBot; dy += kDashLen + kDashGap)
            dl.fill({preX_ - 0.5f, dy, 1.0f, std::min(kDashLen, yBot - dy)}, dashCol);

        // Early reflections cloud: 8 discrete vertical reflections after Pre-Delay.
        constexpr int kEarlyCount = 8;
        constexpr float kErPos[kEarlyCount] = {0.05f, 0.14f, 0.25f, 0.37f, 0.50f, 0.64f, 0.79f, 0.95f};
        constexpr float kErAmp[kEarlyCount] = {0.78f, 0.52f, 0.92f, 0.46f, 0.72f, 0.58f, 0.40f, 0.48f};
        const float erStart = preX_ + 4.0f;
        const float erSpan = std::min(std::max(12.0f, (x1 - erStart) * 0.24f), 140.0f);
        const float erScale = plotH * (0.72f + 0.26f * liveOut);
        const float erAlpha = std::clamp(0.55f + 0.35f * liveOut, 0.0f, 0.95f);
        for (int i = 0; i < kEarlyCount; ++i)
        {
            const float rx = erStart + kErPos[i] * erSpan;
            const float rh = std::max(3.0f, erScale * kErAmp[i]);
            dl.fill({rx, yBot - rh, 2.0f, rh}, ink(model_, p, erAlpha), 1);
        }

        // Diffuse exponential decay tail reacting live to output level.
        const float damp01 = finiteClamp01(model_.damping, 0.3f);
        const float bright = std::clamp((0.88f - 0.32f * damp01) + 0.28f * liveOut, 0.35f, 1.0f);
        const float fillAlpha = std::clamp(0.14f + 0.16f * liveOut, 0.12f, 0.30f);
        tail_.emit(dl, ink(model_, p, bright), ink(model_, p, fillAlpha));

        // Secondary HF damping contour curve.
        damp_.emit(dl, theme::withOpacity(p.mod, (0.72f + 0.20f * damp01) * op), theme::withOpacity(p.mod, 0.07f * op));

        // Captions.
        dl.text(x0, mainR.y + 9.0f, Align::Left, TextStyleId::Caption, p.text3, "DRY");
        dl.text(preX_ + 5.0f, mainR.y + 9.0f, Align::Left, TextStyleId::Caption, p.text3, "PRE");
        dl.text(x1 - 54.0f, mainR.y + 9.0f, Align::Right, TextStyleId::Caption, ink(model_, p, bright), "DECAY");
        dl.text(x1, mainR.y + 9.0f, Align::Right, TextStyleId::Caption, theme::withOpacity(p.mod, 0.90f * op), "DAMP");

        drawMixStrip(dl, p, fxvis::layout::rightMixStripRect(zone_), model_.mix, ink(model_, p), model_.opacity);
    }

    bool dirty(double) const override { return model_.playing || isTelemetryLive(model_); }

private:
    static float computeLiveOut(const VisualModel& m) noexcept
    {
        if (m.telemetry == nullptr || m.telemetry->valid == 0)
            return 0.0f;
        return dbToNorm(std::max(m.telemetry->outDb[0], m.telemetry->outDb[1]));
    }

    void rebuildCurves(float liveOut) const
    {
        built_ = true;
        builtLiveOut_ = liveOut;

        const RectF mainR = fxvis::layout::reverbMainRect(zone_);
        const float x0 = mainR.x + 12.0f;
        const float x1 = std::max(x0 + 24.0f, mainR.right() - 12.0f);
        const float yTop = mainR.y + 18.0f;
        const float yBot = std::max(yTop + 16.0f, mainR.bottom() - 14.0f);
        const float plotH = yBot - yTop;

        const float splitMaxX = fxvis::layout::reverbPreDelaySplitX(zone_);
        const float preMinX = x0 + 14.0f;
        const float preNorm = std::clamp(model_.preDelayFraction / 0.2f, 0.0f, 1.0f);
        preX_ = preMinX + preNorm * std::max(0.0f, splitMaxX - preMinX);

        const float tailStartX = preX_ + 2.0f;
        const float tailSpan = std::max(12.0f, x1 - tailStartX);
        const float len = std::max(model_.lengthFraction, 0.05f);
        const float peakH = plotH * (0.80f + 0.18f * liveOut);
        const float damp01 = finiteClamp01(model_.damping, 0.3f);
        const float dampMult = 1.0f + 4.5f * damp01;

        xs_[0] = tailStartX;
        ys_[0] = yBot;
        dampYs_[0] = yBot;
        for (int i = 0; i + 1 < kPoints; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(kPoints - 2);
            const std::size_t idx = static_cast<std::size_t>(i + 1);
            xs_[idx] = tailStartX + t * tailSpan;
            ys_[idx] = yBot - peakH * std::exp(-5.0f * t / len);
            dampYs_[idx] = yBot - peakH * 0.90f * std::exp(-5.0f * dampMult * t / len);
        }
        tail_.build(xs_.data(), ys_.data(), kPoints, 2.0f, yBot);
        damp_.build(xs_.data(), dampYs_.data(), kPoints, 1.5f, yBot);
    }

    mutable bool built_ = false;
    mutable float builtLiveOut_ = -1.0f;
    mutable float preX_ = 0.0f;
    mutable Polyline tail_;
    mutable Polyline damp_;
    mutable std::array<float, kPoints> xs_{}, ys_{}, dampYs_{};
};
} // namespace

std::unique_ptr<FxVisual> makeDelayTaps(RectF zone)
{
    return std::make_unique<DelayTaps>(zone);
}

std::unique_ptr<FxVisual> makeDecayCurve(RectF zone)
{
    return std::make_unique<DecayCurve>(zone);
}
} // namespace gui::screens::fxvis
