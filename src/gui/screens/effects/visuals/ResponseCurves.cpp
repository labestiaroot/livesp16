// eqCurve (eq2, studioEq) and filterCurve (filter, autoFilter): full-canvas logarithmic frequency grid
// (50..10K), dB grid (+12..−12), live 32-band RTA backdrop, combined magnitude response, tactile numbered EQ band
// handles with selected-band accent halo + Hz/dB pill, clickable Filter Mode badge, and 60 fps real-time AutoFilter
// envelope + LFO modulated cutoff curve. All Polylines are preallocated so build() allocates zero heap memory.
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
constexpr int kPoints = 256;
constexpr float kTwoPi = 6.2831853f;

float safeFinite(float v, float fallback) noexcept
{
    return std::isfinite(v) ? v : fallback;
}

float frequencyAt(int i) noexcept
{
    return 20.0f * std::pow(10.0f, 3.0f * static_cast<float>(i) / static_cast<float>(kPoints - 1));
}

// Second-order magnitude (dB) of a low/high/band-pass/notch prototype at ratio r = f / fc.
float poleDb(int type, float r, float q) noexcept
{
    const float qq = std::max(q, 0.2f);
    const float a = 1.0f - r * r;
    const float b = r / qq;
    const float den = std::sqrt(a * a + b * b);
    float h = 1.0f;
    if (type == 0)
        h = 1.0f / den; // low-pass
    else if (type == 1)
        h = (r * r) / den; // high-pass
    else if (type == 4)
        h = std::abs(a) / den; // notch
    else
        h = b / den; // band-pass
    return 20.0f * std::log10(std::max(h, 1e-5f));
}

float eqBandDb(const VisualModel::EqBand& b, float f) noexcept
{
    const float r = f / std::max(b.freqHz, 1.0f);
    switch (b.type)
    {
    case 0: // low shelf
        return b.gainDb / (1.0f + r * r);
    case 1: // high shelf
        return b.gainDb * r * r / (1.0f + r * r);
    case 2: // peaking: bell over log frequency, narrower with Q
    {
        const float o = std::log2(r) * std::max(b.q, 0.1f) * 1.4f;
        return b.gainDb / (1.0f + o * o);
    }
    case 3: // low-pass
        return poleDb(0, r, b.q);
    default: // high-pass
        return poleDb(1, r, b.q);
    }
}

float evalFilterDb(std::uint8_t filterType, std::uint8_t slopeDb, float cutoffHz, float resonance, float gainDb,
                   float f) noexcept
{
    if (filterType == 3)
        return std::clamp(gainDb, -30.0f, 18.0f);
    float db = poleDb(filterType, f / std::max(cutoffHz, 1.0f), resonance);
    if (slopeDb >= 24)
        db *= 2.0f;
    return std::clamp(db + gainDb, -30.0f, 18.0f);
}

void drawResponseGrid(DrawList& dl, const tk::Palette& p, RectF graph, float zeroY, float pxPerDb)
{
    struct FreqTick
    {
        float f;
        const char* label;
    };
    static constexpr FreqTick kFreqTicks[] = {
        {50.0f, "50"},   {100.0f, "100"}, {200.0f, "200"}, {500.0f, "500"},
        {1000.0f, "1K"}, {2000.0f, "2K"}, {5000.0f, "5K"}, {10000.0f, "10K"},
    };
    const std::uint32_t vCol = theme::withOpacity(p.border, 0.55f);
    for (const auto& tick : kFreqTicks)
    {
        const float x = logX(tick.f, graph.x, graph.right());
        vline(dl, x, graph.y + 4.0f, graph.bottom() - 4.0f, vCol);
        dl.text(x + 3.0f, graph.bottom() - 8.0f, Align::Left, TextStyleId::Caption, p.text3, tick.label);
    }

    struct DbTick
    {
        float db;
        const char* label;
    };
    static constexpr DbTick kDbTicks[] = {
        {12.0f, "+12"}, {6.0f, "+6"}, {0.0f, "0"}, {-6.0f, "-6"}, {-12.0f, "-12"},
    };
    const std::uint32_t hCol = theme::withOpacity(p.border, 0.45f);
    for (const auto& tick : kDbTicks)
    {
        const float y = zeroY - tick.db * pxPerDb;
        if (y < graph.y + 4.0f || y > graph.bottom() - 4.0f)
            continue;
        hline(dl, graph.x, graph.right(), y, tick.db == 0.0f ? p.borderStrong : hCol);
        dl.text(graph.x - 4.0f, y, Align::Right, TextStyleId::Caption, p.text3, tick.label);
    }
}

void drawRtaBackdrop(DrawList& dl, const tk::Palette& p, const VisualModel& m, RectF graph)
{
    const float* rtaPtr = nullptr;
    if (m.telemetry != nullptr && m.telemetry->valid != 0)
        rtaPtr = m.telemetry->rtaBands.data();
    else if (m.spectrumValid)
        rtaPtr = m.spectrum.data();
    if (rtaPtr != nullptr)
        drawRtaBars(dl, p, graph, rtaPtr, ink(m, p, 0.24f));
}

void formatBandPill(char* buf, std::size_t cap, float freqHz, float gainDb) noexcept
{
    const float f = std::clamp(safeFinite(freqHz, 1000.0f), 20.0f, 20000.0f);
    const float g = std::clamp(safeFinite(gainDb, 0.0f), -24.0f, 24.0f);
    if (f >= 1000.0f)
        std::snprintf(buf, cap, "%.1fkHz %+.1fdB", static_cast<double>(f / 1000.0f), static_cast<double>(g));
    else
        std::snprintf(buf, cap, "%.0fHz %+.1fdB", static_cast<double>(f), static_cast<double>(g));
}

class ResponseBase : public FxVisual
{
public:
    explicit ResponseBase(RectF zone) : FxVisual(zone), curve_(kPoints)
    {
        const RectF graph = fxvis::layout::responseGraphRect(zone_);
        for (int i = 0; i < kPoints; ++i)
            xs_[static_cast<std::size_t>(i)] = logX(frequencyAt(i), graph.x, graph.right());
    }

protected:
    RectF graphRect() const noexcept { return fxvis::layout::responseGraphRect(zone_); }
    mutable Polyline curve_;
    std::array<float, kPoints> xs_{}, ys_{};
};

class EqCurve final : public ResponseBase
{
public:
    using ResponseBase::ResponseBase;
    std::string_view kind() const noexcept override { return "eqCurve"; }
    float zeroY() const noexcept
    {
        const RectF g = graphRect();
        return g.y + g.h * 0.5f;
    }
    float pxPerDb() const noexcept { return std::max(1.0f, graphRect().h / 40.0f); }
    static float clampDb(float db) noexcept { return std::clamp(db, -20.0f, 20.0f); }

    bool setModel(const VisualModel& m) override
    {
        bool changed = ! built_ || m.hasBand3 != model_.hasBand3 || m.eqLowCutSlope != model_.eqLowCutSlope;
        for (int b = 0; b < 2; ++b)
        {
            const auto& n = m.band[static_cast<std::size_t>(b)];
            const auto& o = model_.band[static_cast<std::size_t>(b)];
            changed |= n.type != o.type || n.freqHz != o.freqHz || n.gainDb != o.gainDb || n.q != o.q;
        }
        if (m.hasBand3)
            changed |= m.band3.type != model_.band3.type || m.band3.freqHz != model_.band3.freqHz ||
                       m.band3.gainDb != model_.band3.gainDb || m.band3.q != model_.band3.q;
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        const RectF g = graphRect();
        const float zy = zeroY();
        const float scale = pxPerDb();
        for (int i = 0; i < kPoints; ++i)
        {
            const float f = frequencyAt(i);
            float db = eqBandDb(model_.band[0], f) + eqBandDb(model_.band[1], f);
            if (model_.hasBand3)
                db += eqBandDb(model_.band3, f);
            if (model_.eqLowCutSlope > 0)
                db += static_cast<float>(model_.eqLowCutSlope) * poleDb(1, f / 80.0f, 0.7071f);
            xs_[static_cast<std::size_t>(i)] = logX(f, g.x, g.right());
            ys_[static_cast<std::size_t>(i)] = std::clamp(zy - clampDb(db) * scale, g.y + 2.0f, g.bottom() - 2.0f);
        }
        curve_.build(xs_.data(), ys_.data(), kPoints, 2.0f, zy);
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const RectF g = graphRect();
        const float zy = zeroY();
        const float scale = pxPerDb();

        zoneBox(dl, p, zone_);
        drawRtaBackdrop(dl, p, model_, g);
        drawResponseGrid(dl, p, g, zy, scale);
        curve_.emit(dl, ink(model_, p), ink(model_, p, 0.14f));

        static constexpr std::string_view kNumbers[] = {"1", "2", "3"};
        const int nBands = model_.hasBand3 ? 3 : 2;
        for (int b = 0; b < nBands; ++b)
        {
            const auto& band = b < 2 ? model_.band[static_cast<std::size_t>(b)] : model_.band3;
            const float nodeDb =
                (band.type == 3 || band.type == 4) ? 0.0f : (band.type == 2 ? band.gainDb : band.gainDb * 0.5f);
            const float hx = std::clamp(logX(band.freqHz, g.x, g.right()), g.x + 16.0f, g.right() - 16.0f);
            const float hy = std::clamp(zy - clampDb(nodeDb) * scale, g.y + 16.0f, g.bottom() - 16.0f);
            const bool selected = (b == model_.selectedBand);

            if (selected)
            {
                dl.fill({hx - 20.0f, hy - 20.0f, 40.0f, 40.0f}, theme::withOpacity(p.accent, 0.24f * model_.opacity),
                        20.0f);
                dl.stroke({hx - 16.0f, hy - 16.0f, 32.0f, 32.0f}, theme::withOpacity(p.accent, model_.opacity), 2.0f,
                          16.0f);
            }
            else
            {
                dl.fill({hx - 16.0f, hy - 16.0f, 32.0f, 32.0f}, ink(model_, p, 0.18f), 16.0f);
            }

            dl.fill({hx - 12.0f, hy - 12.0f, 24.0f, 24.0f}, theme::withOpacity(p.surface3, model_.opacity), 12.0f);
            dl.stroke({hx - 12.0f, hy - 12.0f, 24.0f, 24.0f},
                      selected ? theme::withOpacity(p.accent, model_.opacity) : ink(model_, p), 2.0f, 12.0f);
            dl.text(hx, hy + 1.0f, Align::Centre, TextStyleId::Caption, p.text1, kNumbers[b]);

            if (selected)
            {
                char pillBuf[32]{};
                formatBandPill(pillBuf, sizeof(pillBuf), band.freqHz, band.gainDb);
                constexpr float kPillW = 116.0f;
                constexpr float kPillH = 20.0f;
                const float pillX =
                    std::clamp(hx - kPillW * 0.5f, g.x + 4.0f, std::max(g.x + 4.0f, g.right() - kPillW - 4.0f));
                const float pillY =
                    (hy - 38.0f >= g.y + 2.0f) ? (hy - 38.0f) : std::min(hy + 18.0f, g.bottom() - kPillH - 2.0f);
                const RectF pillR{pillX, pillY, kPillW, kPillH};
                dl.fill(pillR, p.surface2, 3.0f);
                dl.stroke(pillR, theme::withOpacity(p.accent, model_.opacity), 1.0f, 3.0f);
                dl.text(pillR.x + pillR.w * 0.5f, pillR.y + pillR.h * 0.5f, Align::Centre, TextStyleId::Caption,
                        p.text1, pillBuf);
            }
        }
    }

    bool dirty(double) const override
    {
        return model_.spectrumValid ||
               (model_.telemetry != nullptr && model_.telemetry->valid != 0 && model_.telemetry->active != 0);
    }

private:
    bool built_ = false;
};

class FilterCurve final : public ResponseBase
{
public:
    explicit FilterCurve(RectF zone) : ResponseBase(zone), liveCurve_(kPoints) {}
    std::string_view kind() const noexcept override { return "filterCurve"; }
    float pxPerDb() const noexcept { return std::max(1.0f, graphRect().h / 48.0f); }
    float zeroY() const noexcept { return graphRect().y + 18.0f * pxPerDb(); }

    bool setModel(const VisualModel& m) override
    {
        const bool changed = ! built_ || m.filterType != model_.filterType || m.slopeDb != model_.slopeDb ||
                             m.cutoffHz != model_.cutoffHz || m.filterGainDb != model_.filterGainDb ||
                             m.resonance != model_.resonance || m.effect != model_.effect;
        model_ = m;
        if (! changed)
            return false;
        built_ = true;
        const RectF g = graphRect();
        const float zy = zeroY();
        const float scale = pxPerDb();
        for (int i = 0; i < kPoints; ++i)
        {
            const float f = frequencyAt(i);
            const float db = evalFilterDb(model_.filterType, model_.slopeDb, model_.cutoffHz, model_.resonance,
                                          model_.filterGainDb, f);
            xs_[static_cast<std::size_t>(i)] = logX(f, g.x, g.right());
            ys_[static_cast<std::size_t>(i)] = std::clamp(zy - db * scale, g.y + 2.0f, g.bottom() - 2.0f);
        }
        curve_.build(xs_.data(), ys_.data(), kPoints, 2.0f, g.bottom());
        return true;
    }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        const RectF g = graphRect();
        const float zy = zeroY();
        const float scale = pxPerDb();

        zoneBox(dl, p, zone_);
        drawRtaBackdrop(dl, p, model_, g);
        drawResponseGrid(dl, p, g, zy, scale);

        const auto* tel = model_.telemetry;
        const bool isAutoMod =
            (model_.effect == "autoFilter" && tel != nullptr && tel->valid != 0 && model_.filterType != 3);

        if (isAutoMod)
        {
            const float env01 = std::clamp(safeFinite(tel->envFollow01, 0.0f), 0.0f, 1.0f);
            const float lfo01 = std::clamp(safeFinite(tel->lfoPhase01, 0.0f), 0.0f, 1.0f);
            const float envModOct = env01 * std::clamp(safeFinite(model_.envAmount, 0.0f), -1.0f, 1.0f) * 2.5f;
            const float lfoModOct =
                std::sin(kTwoPi * lfo01) * std::clamp(safeFinite(model_.lfoDepth, 0.0f), 0.0f, 1.0f) * 1.5f;
            const float scLiftOct = (tel->scActive != 0) ? (dbToNorm(tel->scDb, -60.0f, 0.0f) * 0.75f) : 0.0f;
            const float totalOct = std::clamp(envModOct + lfoModOct + scLiftOct, -4.5f, 4.5f);
            const float modCutoffHz =
                std::clamp(std::max(model_.cutoffHz, 20.0f) * std::exp2(totalOct), 20.0f, 20000.0f);

            // Dimmed static base curve underneath live modulated curve.
            curve_.emit(dl, ink(model_, p, 0.35f), 0);

            for (int i = 0; i < kPoints; ++i)
            {
                const float f = frequencyAt(i);
                const float db = evalFilterDb(model_.filterType, model_.slopeDb, modCutoffHz, model_.resonance,
                                              model_.filterGainDb, f);
                liveYs_[static_cast<std::size_t>(i)] = std::clamp(zy - db * scale, g.y + 2.0f, g.bottom() - 2.0f);
            }
            liveCurve_.build(xs_.data(), liveYs_.data(), kPoints, 2.0f, g.bottom());
            liveCurve_.emit(dl, ink(model_, p), ink(model_, p, 0.14f));

            const float modX = logX(modCutoffHz, g.x, g.right());
            const float modDb = evalFilterDb(model_.filterType, model_.slopeDb, modCutoffHz, model_.resonance,
                                             model_.filterGainDb, modCutoffHz);
            const float modY = std::clamp(zy - modDb * scale, g.y + 8.0f, g.bottom() - 8.0f);
            vline(dl, modX, g.y + 4.0f, g.bottom() - 4.0f, theme::withOpacity(p.accent, 0.75f * model_.opacity));
            dl.fill({modX - 9.0f, modY - 9.0f, 18.0f, 18.0f}, theme::withOpacity(p.accent, 0.24f * model_.opacity),
                    9.0f);
            dl.stroke({modX - 6.0f, modY - 6.0f, 12.0f, 12.0f}, theme::withOpacity(p.accent, model_.opacity), 1.5f,
                      6.0f);
            dl.fill({modX - 3.5f, modY - 3.5f, 7.0f, 7.0f}, p.text1, 3.5f);
        }
        else
        {
            curve_.emit(dl, ink(model_, p), ink(model_, p, 0.14f));
            if (model_.filterType != 3)
            {
                const float cx = logX(model_.cutoffHz, g.x, g.right());
                const float cDb = evalFilterDb(model_.filterType, model_.slopeDb, model_.cutoffHz, model_.resonance,
                                               model_.filterGainDb, model_.cutoffHz);
                const float cy = std::clamp(zy - cDb * scale, g.y + 8.0f, g.bottom() - 8.0f);
                vline(dl, cx, g.y + 4.0f, g.bottom() - 4.0f, theme::withOpacity(p.text2, model_.opacity));
                dl.fill({cx - 4.0f, cy - 4.0f, 8.0f, 8.0f}, ink(model_, p), 4.0f);
            }
        }

        // Clickable Filter Mode badge.
        char badgeBuf[24]{};
        bool badgeActive = true;
        if (model_.effect == "autoFilter")
        {
            static constexpr std::string_view kAutoModes[] = {"LP 12", "HP 12", "BP 12", "NOTCH", "LAD 24"};
            int idx = model_.options[0];
            if (idx < 0 || idx > 4)
            {
                if (model_.filterType == 1)
                    idx = 1;
                else if (model_.filterType == 2)
                    idx = 2;
                else if (model_.filterType == 4)
                    idx = 3;
                else
                    idx = (model_.slopeDb >= 24) ? 4 : 0;
            }
            std::snprintf(badgeBuf, sizeof(badgeBuf), "%.*s", static_cast<int>(kAutoModes[idx].size()),
                          kAutoModes[idx].data());
        }
        else
        {
            static constexpr std::string_view kFilterModes[] = {"LPF", "HPF", "BPF", "OFF"};
            int idx = model_.options[0];
            if (idx < 0 || idx > 3)
                idx = (model_.filterType <= 3) ? static_cast<int>(model_.filterType) : 0;
            badgeActive = (idx != 3);
            if (badgeActive)
                std::snprintf(badgeBuf, sizeof(badgeBuf), "%.*s %s", static_cast<int>(kFilterModes[idx].size()),
                              kFilterModes[idx].data(), model_.slopeDb == 24 ? "24" : "12");
            else
                std::snprintf(badgeBuf, sizeof(badgeBuf), "OFF");
        }
        drawBadge(dl, p, fxvis::layout::filterModeBadgeRect(zone_), badgeBuf, badgeActive, ink(model_, p));
    }

    bool dirty(double) const override
    {
        return model_.spectrumValid ||
               (model_.telemetry != nullptr && model_.telemetry->valid != 0 && model_.telemetry->active != 0);
    }

private:
    bool built_ = false;
    mutable Polyline liveCurve_;
    mutable std::array<float, kPoints> liveYs_{};
};
} // namespace

std::unique_ptr<FxVisual> makeEqCurve(RectF zone)
{
    return std::make_unique<EqCurve>(zone);
}

std::unique_ptr<FxVisual> makeFilterCurve(RectF zone)
{
    return std::make_unique<FilterCurve>(zone);
}
} // namespace gui::screens::fxvis
