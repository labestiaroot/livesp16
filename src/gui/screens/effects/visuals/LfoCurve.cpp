// lfoCurve (screens/effects.md "Visual kinds"; chorus, flanger, phaser):
//   - Main zone (modMainRect): dual L/R LFO waveforms scaled to modMainRect.h * 0.36, driven by live DSP LFO phase
//     (telemetry->lfoPhase01) with live phase cursor dot riding the L wave; for flanger and phaser, subtle 32-band RTA
//     backdrop plus live sweeping spectral comb peaks (flanger) / notch comb (phaser) via preallocated Polyline(161).
//   - Bottom bar (modBottomBarRect): track groove + filled bar for modFeedback ("FEEDBACK" or "SPREAD / PHASE") + %.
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
constexpr float kPi = 3.14159265f;
constexpr float kTwoPi = 6.28318530f;

float wrap01(float v) noexcept
{
    if (! std::isfinite(v))
        return 0.0f;
    float w = std::fmod(v, 1.0f);
    if (w < 0.0f)
        w += 1.0f;
    return w;
}

float finiteClamp01(float v, float fallback = 0.0f) noexcept
{
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : fallback;
}

class LfoCurve final : public FxVisual
{
public:
    static constexpr int kPoints = 241;
    static constexpr int kCombPoints = 161;

    explicit LfoCurve(RectF zone) : FxVisual(zone), left_(kPoints), right_(kPoints), comb_(kCombPoints)
    {
        model_.cycles = -1.0f;
    }

    std::string_view kind() const noexcept override { return "lfoCurve"; }

    bool setModel(const VisualModel& m) override
    {
        const bool telValid = m.telemetry != nullptr && m.telemetry->valid != 0;
        const float telPhase = telValid ? wrap01(m.telemetry->lfoPhase01) : lastPhase01_;
        const bool changed = m.cycles != model_.cycles || m.depth != model_.depth || m.phase != model_.phase ||
                             m.modFeedback != model_.modFeedback || m.effect != model_.effect ||
                             m.playing != model_.playing || m.playing ||
                             (telValid && std::abs(telPhase - lastPhase01_) > 1e-4f);
        model_ = m;
        if (changed)
            rebuild(telValid ? telPhase : 0.0f);
        return changed;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float op = finiteClamp01(model_.opacity, 1.0f);
        zoneBox(dl, p, zone_);

        const bool hasTel = model_.telemetry != nullptr && model_.telemetry->valid != 0;
        float phase01 = 0.0f;
        if (hasTel)
            phase01 = wrap01(model_.telemetry->lfoPhase01);
        else if (model_.playing)
            phase01 = wrap01(static_cast<float>((ctx.nowMs - model_.lfoStartMs) / 4000.0));

        if (! built_ || std::abs(phase01 - lastPhase01_) > 1e-4f)
            rebuild(phase01);

        const RectF mainR = fxvis::layout::modMainRect(zone_);
        dl.fill(mainR, p.surface1, 2);
        dl.stroke(mainR, p.border, 1.0f, 2);

        const float x0 = mainR.x + 10.0f;
        const float x1 = std::max(x0 + 16.0f, mainR.right() - 10.0f);
        const float w = x1 - x0;
        const float mid = mainR.y + mainR.h * 0.5f;

        const bool isFlanger = (model_.effect == "flanger");
        const bool isPhaser = (model_.effect == "phaser");

        // Flanger / Phaser: subtle 32-band RTA backdrop and live sweeping comb / notch response.
        if (isFlanger || isPhaser)
        {
            if (hasTel)
            {
                const RectF rtaR{x0, mainR.y + 6.0f, w, std::max(4.0f, mainR.h - 12.0f)};
                drawRtaBars(dl, p, rtaR, model_.telemetry->rtaBands.data(), ink(model_, p, 0.14f));
            }
            comb_.emit(dl, theme::withOpacity(p.mod, 0.68f * op), theme::withOpacity(p.mod, 0.12f * op));
            dl.text(x1, mainR.y + 9.0f, Align::Right, TextStyleId::Caption, p.text3, isFlanger ? "COMB" : "NOTCH");
        }

        // Center axis and L / R waveforms.
        hline(dl, x0, x1, mid, p.border);
        right_.emit(dl, ink(model_, p, 0.50f), 0);
        left_.emit(dl, ink(model_, p), 0);

        // Live phase cursor dot riding along the L waveform.
        const float amp = mainR.h * 0.36f * finiteClamp01(model_.depth, 0.8f);
        const float cycles = std::clamp(std::isfinite(model_.cycles) ? model_.cycles : 4.0f, 0.25f, 48.0f);
        const float cursorX = x0 + phase01 * w;
        const float cursorY = mid - amp * std::sin(kTwoPi * (cycles * phase01 + phase01));
        vline(dl, cursorX, mainR.y + 6.0f, mainR.bottom() - 6.0f, theme::withOpacity(p.text1, 0.16f * op));
        dl.fill({cursorX - 6.0f, cursorY - 6.0f, 12.0f, 12.0f}, ink(model_, p, 0.26f), 6);
        dl.fill({cursorX - 3.0f, cursorY - 3.0f, 6.0f, 6.0f}, ink(model_, p), 3);

        dl.text(x0, mainR.y + 9.0f, Align::Left, TextStyleId::Caption, ink(model_, p), "L");
        dl.text(x0 + 16.0f, mainR.y + 9.0f, Align::Left, TextStyleId::Caption, ink(model_, p, 0.55f), "R");

        drawBottomBar(dl, p, op);
    }

    bool dirty(double) const override
    {
        return model_.playing ||
               (model_.telemetry != nullptr && model_.telemetry->valid != 0 && model_.telemetry->active != 0);
    }

private:
    void rebuild(float phase01) const
    {
        built_ = true;
        lastPhase01_ = phase01;

        const RectF mainR = fxvis::layout::modMainRect(zone_);
        const float x0 = mainR.x + 10.0f;
        const float x1 = std::max(x0 + 16.0f, mainR.right() - 10.0f);
        const float w = x1 - x0;
        const float mid = mainR.y + mainR.h * 0.5f;

        const float depth = finiteClamp01(model_.depth, 0.8f);
        const float amp = mainR.h * 0.36f * depth;
        const float cycles = std::clamp(std::isfinite(model_.cycles) ? model_.cycles : 4.0f, 0.25f, 48.0f);
        const float phaseOff = std::isfinite(model_.phase) ? model_.phase : 0.25f;

        for (int side = 0; side < 2; ++side)
        {
            const float ph = (side == 0) ? 0.0f : phaseOff;
            for (int i = 0; i < kPoints; ++i)
            {
                const float t = static_cast<float>(i) / static_cast<float>(kPoints - 1);
                xs_[static_cast<std::size_t>(i)] = x0 + t * w;
                ys_[static_cast<std::size_t>(i)] = mid - amp * std::sin(kTwoPi * (cycles * t + ph + phase01));
            }
            (side == 0 ? left_ : right_).build(xs_.data(), ys_.data(), kPoints, 2.0f, NAN);
        }

        const bool isFlanger = (model_.effect == "flanger");
        const bool isPhaser = (model_.effect == "phaser");
        if (! isFlanger && ! isPhaser)
            return;

        const float fb = finiteClamp01(model_.modFeedback, 0.0f);
        const float sweep = std::sin(kTwoPi * phase01) * depth;
        const float baseY = mainR.bottom() - 8.0f;
        const float spanH = std::max(8.0f, mainR.h - 20.0f);

        for (int i = 0; i < kCombPoints; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(kCombPoints - 1);
            combXs_[static_cast<std::size_t>(i)] = x0 + t * w;
            if (isFlanger)
            {
                const float density = 5.0f + 1.8f * sweep;
                const float c = std::abs(std::cos(kPi * (density * t + 0.55f * sweep)));
                const float sharp = 1.2f + 5.2f * fb;
                const float peak = std::pow(c, sharp);
                const float h = peak * spanH * (0.42f + 0.44f * fb);
                combYs_[static_cast<std::size_t>(i)] = baseY - h;
            }
            else
            {
                // 4-stage sweeping all-pass phaser notch comb.
                constexpr int kNotches = 4;
                const float bw = 0.052f - 0.036f * fb;
                const float depthAmt = 0.60f + 0.34f * fb;
                float resp = 1.0f;
                for (int n = 0; n < kNotches; ++n)
                {
                    const float center = 0.17f + 0.22f * static_cast<float>(n) + 0.14f * sweep;
                    const float d = (t - center) / std::max(bw, 0.012f);
                    const float notch = 1.0f - depthAmt / (1.0f + d * d);
                    resp *= notch;
                }
                const float yNorm = std::clamp(resp * 0.85f, 0.04f, 0.96f);
                combYs_[static_cast<std::size_t>(i)] = baseY - yNorm * spanH;
            }
        }
        comb_.build(combXs_.data(), combYs_.data(), kCombPoints, 1.5f, baseY);
    }

    void drawBottomBar(DrawList& dl, const tk::Palette& p, float op) const
    {
        const RectF barR = fxvis::layout::modBottomBarRect(zone_);
        dl.fill(barR, p.surface1, 2);
        dl.stroke(barR, p.border, 1.0f, 2);

        const float fb = finiteClamp01(model_.modFeedback, 0.0f);
        const float innerW = std::max(0.0f, barR.w - 4.0f);
        const float fillW = innerW * fb;
        if (fillW > 0.5f)
        {
            dl.fill({barR.x + 2.0f, barR.y + 2.0f, fillW, std::max(2.0f, barR.h - 4.0f)}, ink(model_, p, 0.34f), 1);
            const float thumbX = std::clamp(barR.x + 2.0f + fillW - 2.0f, barR.x + 2.0f, barR.right() - 5.0f);
            dl.fill({thumbX, barR.y + 2.0f, 3.0f, std::max(2.0f, barR.h - 4.0f)}, ink(model_, p, 0.92f), 1);
        }

        const char* name = (model_.effect == "chorus") ? "SPREAD / PHASE" : "FEEDBACK";
        const int pct = static_cast<int>(std::lround(fb * 100.0f));
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%s  %d%%", name, pct);
        dl.text(barR.x + barR.w * 0.5f, barR.y + barR.h * 0.5f, Align::Centre, TextStyleId::Caption,
                theme::withOpacity(p.text1, op), buf);
    }

    mutable bool built_ = false;
    mutable float lastPhase01_ = -1.0f;
    mutable Polyline left_, right_, comb_;
    mutable std::array<float, kPoints> xs_{}, ys_{};
    mutable std::array<float, kCombPoints> combXs_{}, combYs_{};
};
} // namespace

std::unique_ptr<FxVisual> makeLfoCurve(RectF zone)
{
    return std::make_unique<LfoCurve>(zone);
}
} // namespace gui::screens::fxvis
