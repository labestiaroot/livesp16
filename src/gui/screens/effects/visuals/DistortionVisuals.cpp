// Distortion, Saturator, and LoFi visual renderers (PR-B4C):
//   DistortionVisual (distortion / saturator): left transfer waveshaper curve (tanh for saturator, soft/hard clip for
//     distortion) with unity diagonal, clip rails, and live operating point dot; right dual pre/post live oscilloscope
//     with automatic shaped-sine reference preview when silent.
//   LofiVisual (lofi): full-canvas bit-depth quantization grid, sample-rate hold-interval ticks, live step-and-hold
//     staircase waveform (or quantized preview sine when silent), LPF response overlay, and SR/BITS/FILTER badges.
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
constexpr float kTwoPi = 6.28318530f;

float finiteClamp01(float v, float fallback = 0.0f) noexcept
{
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : fallback;
}

float finiteClampSigned(float v) noexcept
{
    return std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
}

bool isTelemetryActive(const VisualModel& m) noexcept
{
    return m.telemetry != nullptr && m.telemetry->valid != 0 && m.telemetry->active != 0;
}

float shapeSample(float x, bool isSaturator, float drive01, float bias01) noexcept
{
    const float d = finiteClamp01(drive01, 0.0f);
    const float b = (finiteClamp01(bias01, 0.5f) - 0.5f) * 0.60f;
    if (isSaturator)
    {
        const float gain = 1.0f + d * 7.5f;
        const float norm = std::max(std::tanh(gain), 1e-4f);
        const float zeroShift = std::tanh(gain * b);
        return std::clamp((std::tanh(gain * (x + b)) - zeroShift) / norm, -1.0f, 1.0f);
    }
    const float gain = 1.0f + d * 15.0f;
    const float driven = gain * (x + b * 0.35f);
    const float soft = driven / (1.0f + std::abs(driven) * 0.55f);
    const float hard = std::clamp(driven, -1.0f, 1.0f);
    const float blend = std::clamp(d * 0.85f, 0.0f, 0.85f);
    return std::clamp(soft * (1.0f - blend) + hard * blend, -1.0f, 1.0f);
}

class DistortionVisual final : public FxVisual
{
public:
    static constexpr int kShaperPoints = 129;
    static constexpr int kWavePoints = 48;

    explicit DistortionVisual(RectF zone)
        : FxVisual(zone), shaper_(kShaperPoints), preWave_(kWavePoints), postWave_(kWavePoints)
    {
    }

    std::string_view kind() const noexcept override { return "distortion"; }

    bool setModel(const VisualModel& m) override
    {
        const bool shaperChanged =
            ! shaperBuilt_ || m.drive != model_.drive || m.bias != model_.bias || m.effect != model_.effect;
        model_ = m;
        if (shaperChanged)
            rebuildShaper();
        return shaperChanged || isTelemetryActive(m);
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float op = finiteClamp01(model_.opacity, 1.0f);
        zoneBox(dl, p, zone_);

        if (! shaperBuilt_)
            rebuildShaper();

        drawShaperZone(dl, p, op);
        drawScopeZone(dl, p, op);
    }

    bool dirty(double) const override { return model_.playing || isTelemetryActive(model_); }

private:
    void rebuildShaper() const
    {
        shaperBuilt_ = true;
        const RectF shR = fxvis::layout::distShaperRect(zone_);
        const float px0 = shR.x + 12.0f;
        const float px1 = std::max(px0 + 16.0f, shR.right() - 12.0f);
        const float py0 = shR.y + 20.0f;
        const float py1 = std::max(py0 + 16.0f, shR.bottom() - 18.0f);
        const float cx = (px0 + px1) * 0.5f;
        const float cy = (py0 + py1) * 0.5f;
        const float halfW = (px1 - px0) * 0.5f;
        const float halfH = (py1 - py0) * 0.5f;

        const bool isSat = (model_.effect == "saturator");
        for (int i = 0; i < kShaperPoints; ++i)
        {
            const float xNorm = -1.0f + 2.0f * static_cast<float>(i) / static_cast<float>(kShaperPoints - 1);
            const float yNorm = shapeSample(xNorm, isSat, model_.drive, model_.bias);
            shaperXs_[static_cast<std::size_t>(i)] = cx + xNorm * halfW;
            shaperYs_[static_cast<std::size_t>(i)] = cy - yNorm * halfH;
        }
        shaper_.build(shaperXs_.data(), shaperYs_.data(), kShaperPoints, 2.0f, NAN);
    }

    void drawShaperZone(DrawList& dl, const tk::Palette& p, float op) const
    {
        const RectF shR = fxvis::layout::distShaperRect(zone_);
        dl.fill(shR, p.surface1, 2);
        dl.stroke(shR, p.border, 1.0f, 2);

        const float px0 = shR.x + 12.0f;
        const float px1 = std::max(px0 + 16.0f, shR.right() - 12.0f);
        const float py0 = shR.y + 20.0f;
        const float py1 = std::max(py0 + 16.0f, shR.bottom() - 18.0f);
        const float cx = (px0 + px1) * 0.5f;
        const float cy = (py0 + py1) * 0.5f;
        const float halfW = (px1 - px0) * 0.5f;
        const float halfH = (py1 - py0) * 0.5f;

        const bool isSat = (model_.effect == "saturator");
        const float drive01 = finiteClamp01(model_.drive, 0.0f);
        const float tone01 = finiteClamp01(model_.tone, 0.5f);

        // Clip rails at +/-1.0 highlighted in warm amber/coral when distortion drive is pushed.
        const bool railHot = ! isSat && drive01 > 0.25f;
        const std::uint32_t railCol =
            railHot ? theme::withOpacity(drive01 > 0.65f ? p.meterHigh : p.warn, (0.35f + 0.50f * drive01) * op)
                    : theme::withOpacity(p.border, 0.70f * op);
        hline(dl, px0, px1, py0, railCol, railHot ? 1.5f : 1.0f);
        hline(dl, px0, px1, py1, railCol, railHot ? 1.5f : 1.0f);

        // Centered X/Y axes (-1..+1 input vs -1..+1 output).
        hline(dl, px0, px1, cy, p.borderStrong);
        vline(dl, cx, py0, py1, p.borderStrong);

        // 1:1 unity dashed diagonal.
        constexpr int kDashes = 15;
        const std::uint32_t diagCol = theme::withOpacity(p.text3, 0.42f * op);
        for (int i = 0; i < kDashes; ++i)
        {
            const float u = static_cast<float>(i) / static_cast<float>(kDashes - 1);
            const float dx = px0 + u * (px1 - px0);
            const float dy = py1 - u * (py1 - py0);
            dl.fill({dx - 1.5f, dy - 1.5f, 3.0f, 3.0f}, diagCol, 1);
        }

        // Dynamic transfer curve.
        const std::uint32_t baseInk = (model_.colour != 0) ? model_.colour : p.accent;
        const std::uint32_t curveCol =
            theme::withOpacity(theme::mix(baseInk, p.warn, isSat ? drive01 * 0.50f : drive01 * 0.80f), op);
        shaper_.emit(dl, curveCol, 0);

        // Live operating point dot along the waveshaper curve driven by telemetry->inDb.
        if (isTelemetryActive(model_))
        {
            const float peakDb = std::max(model_.telemetry->inDb[0], model_.telemetry->inDb[1]);
            const float opX = dbToNorm(peakDb, -48.0f, 0.0f);
            const float opY = shapeSample(opX, isSat, drive01, model_.bias);
            const float dotX = cx + opX * halfW;
            const float dotY = cy - opY * halfH;
            const bool clipping = (std::abs(opY) > 0.84f) || (drive01 > 0.45f && opX > 0.45f);
            if (clipping)
            {
                dl.fill({dotX - 7.0f, dotY - 7.0f, 14.0f, 14.0f}, theme::withOpacity(p.meterHigh, 0.34f * op), 7);
                dl.fill({dotX - 3.5f, dotY - 3.5f, 7.0f, 7.0f}, theme::withOpacity(p.warn, op), 3.5f);
            }
            else
            {
                dl.fill({dotX - 5.0f, dotY - 5.0f, 10.0f, 10.0f}, ink(model_, p, 0.25f), 5);
                dl.fill({dotX - 3.0f, dotY - 3.0f, 6.0f, 6.0f}, ink(model_, p), 3);
            }
        }

        char driveBuf[20];
        char toneBuf[20];
        std::snprintf(driveBuf, sizeof(driveBuf), "DRIVE %d%%", static_cast<int>(std::lround(drive01 * 100.0f)));
        std::snprintf(toneBuf, sizeof(toneBuf), "TONE %d%%", static_cast<int>(std::lround(tone01 * 100.0f)));
        dl.text(shR.x + 8.0f, shR.y + 10.0f, Align::Left, TextStyleId::Caption, p.text2, driveBuf);
        dl.text(shR.right() - 8.0f, shR.bottom() - 9.0f, Align::Right, TextStyleId::Caption, p.text3, toneBuf);
    }

    void drawScopeZone(DrawList& dl, const tk::Palette& p, float op) const
    {
        const RectF scR = fxvis::layout::distScopeRect(zone_);
        dl.fill(scR, p.surface1, 2);
        dl.stroke(scR, p.border, 1.0f, 2);

        const float sx0 = scR.x + 10.0f;
        const float sx1 = std::max(sx0 + 16.0f, scR.right() - 10.0f);
        const float sy0 = scR.y + 20.0f;
        const float sy1 = std::max(sy0 + 16.0f, scR.bottom() - 12.0f);
        const float mid = (sy0 + sy1) * 0.5f;
        const float halfH = (sy1 - sy0) * 0.46f;

        // Zero-crossing grid.
        hline(dl, sx0, sx1, mid, p.borderStrong);
        hline(dl, sx0, sx1, mid - halfH, theme::withOpacity(p.border, 0.65f * op));
        hline(dl, sx0, sx1, mid + halfH, theme::withOpacity(p.border, 0.65f * op));
        for (int q = 1; q < 4; ++q)
        {
            const float gx = sx0 + (sx1 - sx0) * (static_cast<float>(q) * 0.25f);
            vline(dl, gx, sy0, sy1, theme::withOpacity(p.border, 0.55f * op));
        }

        const bool live = isTelemetryActive(model_);
        const bool isSat = (model_.effect == "saturator");
        const float drive01 = finiteClamp01(model_.drive, 0.0f);
        for (int i = 0; i < kWavePoints; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(kWavePoints - 1);
            float pre = 0.0f;
            float post = 0.0f;
            if (live)
            {
                pre = finiteClampSigned(model_.telemetry->wavePre[static_cast<std::size_t>(i)]);
                post = finiteClampSigned(model_.telemetry->wavePost[static_cast<std::size_t>(i)]);
            }
            else
            {
                pre = 0.88f * std::sin(kTwoPi * 2.0f * t);
                post = shapeSample(pre, isSat, drive01, model_.bias);
            }
            wXs_[static_cast<std::size_t>(i)] = sx0 + t * (sx1 - sx0);
            preYs_[static_cast<std::size_t>(i)] = mid - pre * halfH;
            postYs_[static_cast<std::size_t>(i)] = mid - post * halfH;
        }
        preWave_.build(wXs_.data(), preYs_.data(), kWavePoints, 1.5f, NAN);
        postWave_.build(wXs_.data(), postYs_.data(), kWavePoints, 2.0f, mid);

        preWave_.emit(dl, theme::withOpacity(p.text2, 0.55f * op), 0);
        postWave_.emit(dl, theme::withOpacity(p.warn, op), theme::withOpacity(p.warn, 0.14f * op));

        dl.text(scR.right() - 48.0f, scR.y + 10.0f, Align::Right, TextStyleId::Caption,
                theme::withOpacity(p.text2, 0.80f * op), "PRE");
        dl.text(scR.right() - 10.0f, scR.y + 10.0f, Align::Right, TextStyleId::Caption, theme::withOpacity(p.warn, op),
                "POST");
    }

    mutable bool shaperBuilt_ = false;
    mutable Polyline shaper_;
    mutable Polyline preWave_;
    mutable Polyline postWave_;
    mutable std::array<float, kShaperPoints> shaperXs_{}, shaperYs_{};
    mutable std::array<float, kWavePoints> wXs_{}, preYs_{}, postYs_{};
};

class LofiVisual final : public FxVisual
{
public:
    static constexpr int kWaveSamples = 48;
    static constexpr int kStairPoints = kWaveSamples * 2;
    static constexpr int kFiltPoints = 129;

    explicit LofiVisual(RectF zone) : FxVisual(zone), stair_(kStairPoints), filt_(kFiltPoints) {}

    std::string_view kind() const noexcept override { return "lofi"; }

    bool setModel(const VisualModel& m) override
    {
        const bool filtChanged = ! filtBuilt_ || m.lofiCutoff != model_.lofiCutoff || m.lofiRes != model_.lofiRes;
        const bool waveChanged = m.bitDepth != model_.bitDepth || m.sampleRateRed != model_.sampleRateRed;
        model_ = m;
        if (filtChanged)
            rebuildFilter();
        return filtChanged || waveChanged || isTelemetryActive(m);
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const float op = finiteClamp01(model_.opacity, 1.0f);
        zoneBox(dl, p, zone_);

        if (! filtBuilt_)
            rebuildFilter();

        const RectF mainR = fxvis::layout::lofiMainRect(zone_);
        dl.fill(mainR, p.surface1, 2);
        dl.stroke(mainR, p.border, 1.0f, 2);

        const float sr = finiteClamp01(model_.sampleRateRed, 1.0f);
        const float bd = finiteClamp01(model_.bitDepth, 1.0f);
        const float cut = finiteClamp01(model_.lofiCutoff, 1.0f);
        const float res = finiteClamp01(model_.lofiRes, 0.0f);

        drawTopBadges(dl, p, mainR, sr, bd, cut, res);

        const float x0 = mainR.x + 10.0f;
        const float x1 = std::max(x0 + 24.0f, mainR.right() - 10.0f);
        const float w = x1 - x0;
        const float y0 = mainR.y + 30.0f;
        const float y1 = std::max(y0 + 16.0f, mainR.bottom() - 10.0f);
        const float mid = (y0 + y1) * 0.5f;
        const float halfH = (y1 - y0) * 0.44f;

        // Horizontal quantization grid lines (fewer, wider steps as bit depth drops).
        const int quantLevels = std::clamp(static_cast<int>(std::lround(2.0f + bd * 12.0f)), 2, 14);
        const std::uint32_t qGridCol = theme::withOpacity(p.border, (0.35f + 0.45f * (1.0f - bd)) * op);
        for (int k = 0; k <= quantLevels; ++k)
        {
            const float gy = y0 + (y1 - y0) * (static_cast<float>(k) / static_cast<float>(quantLevels));
            hline(dl, x0, x1, gy, qGridCol);
        }

        // Vertical hold-interval ticks reflecting sampleRateRed.
        const int holdCols = std::clamp(static_cast<int>(std::lround(4.0f + sr * 28.0f)), 4, 32);
        const std::uint32_t srGridCol = theme::withOpacity(p.border, (0.30f + 0.45f * (1.0f - sr)) * op);
        for (int k = 1; k < holdCols; ++k)
        {
            const float gx = x0 + w * (static_cast<float>(k) / static_cast<float>(holdCols));
            vline(dl, gx, y0, y1, srGridCol);
        }

        hline(dl, x0, x1, mid, p.borderStrong);

        // Staircase waveform: live telemetry wavePost when active, else quantized + S&H reference sine.
        const bool live = isTelemetryActive(model_);
        const int holdSpan = std::clamp(static_cast<int>(std::lround(1.0f + (1.0f - sr) * 7.0f)), 1, 8);
        const float qSteps = (bd >= 0.98f) ? 0.0f : (1.0f + std::pow(bd, 1.6f) * 14.0f);
        for (int i = 0; i < kWaveSamples; ++i)
        {
            const float xa = x0 + (static_cast<float>(i) / static_cast<float>(kWaveSamples)) * w;
            const float xb = x0 + (static_cast<float>(i + 1) / static_cast<float>(kWaveSamples)) * w;
            float s = 0.0f;
            if (live)
            {
                s = finiteClampSigned(model_.telemetry->wavePost[static_cast<std::size_t>(i)]);
            }
            else
            {
                const int heldIdx = (i / holdSpan) * holdSpan;
                const float t = static_cast<float>(heldIdx) / static_cast<float>(kWaveSamples);
                s = 0.86f * std::sin(kTwoPi * 2.0f * t);
                if (qSteps > 0.0f)
                    s = std::round(s * qSteps) / qSteps;
                s = std::clamp(s, -1.0f, 1.0f);
            }
            const float y = mid - s * halfH;
            const std::size_t idx = static_cast<std::size_t>(i * 2);
            stairXs_[idx] = xa;
            stairYs_[idx] = y;
            stairXs_[idx + 1] = xb;
            stairYs_[idx + 1] = y;
        }
        stair_.build(stairXs_.data(), stairYs_.data(), kStairPoints, 2.0f, mid);
        stair_.emit(dl, ink(model_, p), ink(model_, p, 0.14f));

        // LoFi low-pass filter response curve overlay.
        filt_.emit(dl, ink(model_, p, 0.65f), 0);
    }

    bool dirty(double) const override { return model_.playing || isTelemetryActive(model_); }

private:
    void rebuildFilter() const
    {
        filtBuilt_ = true;
        const RectF mainR = fxvis::layout::lofiMainRect(zone_);
        const float x0 = mainR.x + 10.0f;
        const float x1 = std::max(x0 + 24.0f, mainR.right() - 10.0f);
        const float y0 = mainR.y + 30.0f;
        const float y1 = std::max(y0 + 16.0f, mainR.bottom() - 10.0f);
        const float spanH = y1 - y0;

        const float cut = finiteClamp01(model_.lofiCutoff, 1.0f);
        const float res = finiteClamp01(model_.lofiRes, 0.0f);
        const float fc = 20.0f * std::pow(1000.0f, cut);
        const float q = 0.5f + 9.5f * res;

        for (int i = 0; i < kFiltPoints; ++i)
        {
            const float u = static_cast<float>(i) / static_cast<float>(kFiltPoints - 1);
            const float freq = 20.0f * std::pow(1000.0f, u);
            const float r = freq / std::max(fc, 20.0f);
            const float a = 1.0f - r * r;
            const float b = r / std::max(q, 0.35f);
            const float mag = 1.0f / std::sqrt(a * a + b * b);
            const float db = std::clamp(20.0f * std::log10(std::max(mag, 1e-4f)), -24.0f, 18.0f);
            const float norm = (db + 24.0f) / 42.0f;
            filtXs_[static_cast<std::size_t>(i)] = logX(freq, x0, x1);
            filtYs_[static_cast<std::size_t>(i)] = y1 - norm * spanH;
        }
        filt_.build(filtXs_.data(), filtYs_.data(), kFiltPoints, 1.5f, NAN);
    }

    void drawTopBadges(DrawList& dl, const tk::Palette& p, RectF mainR, float sr, float bd, float cut, float res) const
    {
        const std::uint32_t acc = ink(model_, p);
        const float by = mainR.y + 4.0f;
        const float bh = 22.0f;
        const float bw = std::min(112.0f, std::max(64.0f, (mainR.w - 36.0f) / 3.0f));

        char srBuf[24];
        if (sr >= 0.99f)
        {
            std::snprintf(srBuf, sizeof(srBuf), "SR OFF");
        }
        else
        {
            const float hz = 44.1f * std::pow(1000.0f, sr);
            if (hz >= 1000.0f)
                std::snprintf(srBuf, sizeof(srBuf), "SR %.1fk", static_cast<double>(hz / 1000.0f));
            else
                std::snprintf(srBuf, sizeof(srBuf), "SR %.0fHz", static_cast<double>(hz));
        }

        char bitsBuf[24];
        if (bd >= 0.99f)
        {
            std::snprintf(bitsBuf, sizeof(bitsBuf), "BITS OFF");
        }
        else
        {
            const int bits = std::clamp(static_cast<int>(std::lround(1.0f + bd * 15.0f)), 1, 16); // lint-ok: 1..16 bits
            std::snprintf(bitsBuf, sizeof(bitsBuf), "BITS %db", bits);
        }

        char filtBuf[24];
        const float fc = 20.0f * std::pow(1000.0f, cut);
        if (fc >= 1000.0f)
            std::snprintf(filtBuf, sizeof(filtBuf), "FILTER %.1fk", static_cast<double>(fc / 1000.0f));
        else
            std::snprintf(filtBuf, sizeof(filtBuf), "FILTER %.0f", static_cast<double>(fc));

        drawBadge(dl, p, {mainR.x + 10.0f, by, bw, bh}, srBuf, sr < 0.99f, acc);
        drawBadge(dl, p, {mainR.x + 18.0f + bw, by, bw, bh}, bitsBuf, bd < 0.99f, acc);
        drawBadge(dl, p, {mainR.x + 26.0f + 2.0f * bw, by, bw + 12.0f, bh}, filtBuf, cut < 0.98f || res > 0.10f, acc);
    }

    mutable bool filtBuilt_ = false;
    mutable Polyline stair_;
    mutable Polyline filt_;
    mutable std::array<float, kStairPoints> stairXs_{}, stairYs_{};
    mutable std::array<float, kFiltPoints> filtXs_{}, filtYs_{};
};
} // namespace

std::unique_ptr<FxVisual> makeDistortionVisual(RectF zone)
{
    return std::make_unique<DistortionVisual>(zone);
}

std::unique_ptr<FxVisual> makeLofiVisual(RectF zone)
{
    return std::make_unique<LofiVisual>(zone);
}
} // namespace gui::screens::fxvis
