#include "gui/widgets/Meter.h"

#include "gui/core/UiState.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr double kClipLatchMs = EngineFeeds::kClipLatchMs;
} // namespace

float meterY(float db, float top, float bottom, float topDb) noexcept
{
    const float span = bottom - top - 12.0f;
    if (span <= 0.0f)
        return bottom;
    if (db <= -50.0f)
        return bottom - 12.0f + std::min(12.0f, (-50.0f - db) * 0.4f);
    return top + (topDb - std::min(db, topDb)) * span / (topDb + 50.0f);
}

float meterDbFromY(float y, float top, float bottom, float topDb) noexcept
{
    if (bottom <= top + 12.0f)
        return -120.0f;
    const float yc = std::clamp(y, top, bottom);
    const float knee = bottom - 12.0f;
    if (yc >= bottom - 0.5f)
        return -120.0f;
    if (yc >= knee)
        return -50.0f - (yc - knee) / 0.4f;
    const float span = knee - top;
    return topDb - (yc - top) * (topDb + 50.0f) / span;
}

void formatPeakDb(float db, char* buf, std::size_t size) noexcept
{
    if (buf == nullptr || size == 0)
        return;
    if (! std::isfinite(db) || db <= -96.0f)
    {
        std::snprintf(buf, size, "-INF");
        return;
    }
    const float clamped = std::clamp(db, -96.0f, 6.0f);
    if (clamped >= 0.05f)
        std::snprintf(buf, size, "+%.1f", static_cast<double>(clamped));
    else if (clamped > -9.95f)
        std::snprintf(buf, size, "%.1f", static_cast<double>(clamped));
    else
        std::snprintf(buf, size, "%.0f", static_cast<double>(clamped));
}

// --- drawing ---------------------------------------------------------------------------------------------------------
void Meter::drawBars(DrawList& dl, const UiContext& ctx, float x, float top, float bottom, float pitch,
                     const MeterModel& m)
{
    const auto& p = ctx.palette;
    const float op = m.dim ? 0.4f : 1.0f;
    const float barRad = std::clamp(ctx.style.cornerRadius, 0.0f, 1.0f);
    for (int ch = 0; ch < 2; ++ch)
    {
        const float bx = x + pitch * static_cast<float>(ch);
        dl.fill({bx, top, 8, bottom - top}, p.surface3, barRad);
        const float db = std::clamp(m.db[ch], -120.0f, m.topDb);
        if (db > -119.0f)
        {
            const float y = meterY(db, top, bottom, m.topDb), yMid = meterY(-6.0f, top, bottom, m.topDb),
                        yHigh = meterY(-1.0f, top, bottom, m.topDb);
            const float lowTop = std::max(y, yMid);
            dl.fill({bx, lowTop, 8, bottom - lowTop}, theme::withOpacity(p.meterLow, op), barRad);
            if (y < yMid)
                dl.fill({bx, std::max(y, yHigh), 8, yMid - std::max(y, yHigh)}, theme::withOpacity(p.meterMid, op));
            if (y < yHigh)
                dl.fill({bx, y, 8, yHigh - y}, theme::withOpacity(p.meterHigh, op));
        }
        if (m.peakDb[ch] > -50.0f)
            dl.fill({bx, meterY(m.peakDb[ch], top, bottom, m.topDb) - 1, 8, 2}, theme::withOpacity(p.text1, op));
        if (m.clip[ch])
            dl.fill({bx, top, 8, 4}, p.meterHigh, barRad);
    }
    if (m.faderDb > -119.0f && m.markerOver) // Pioneer rigid direct-over-VU fader cap (PR-D2 D-07)
    {
        const float fy = std::clamp(meterY(m.faderDb, top, bottom, m.topDb), top + 2.0f, bottom - 2.0f);
        const float capW = pitch + 8.0f + 12.0f;
        const float capX = x - 6.0f;
        dl.fill({capX - 1.0f, fy - 4.0f, capW + 2.0f, 8.0f}, p.bg, barRad);
        dl.fill({capX, fy - 3.0f, capW, 6.0f}, theme::withOpacity(p.text1, m.dim ? 0.55f : 1.0f), barRad);
        dl.fill({capX + 2.0f, fy - 0.5f, capW - 4.0f, 1.0f}, p.bg);
    }
    else if (m.faderDb > -119.0f) // left-pointing triangle 10 × 12 right of the bars
    {
        const float fy = meterY(m.faderDb, top, bottom, m.topDb), fx = x + pitch + 8 + (pitch - 8);
        for (int k = 0; k < 6; ++k) // lint-ok: the triangle's six rows, not a count
        {
            const float w = 10.0f * static_cast<float>(k + 1) / 6.0f;
            dl.fill({fx + 10 - w, fy - 6 + static_cast<float>(k), w, 1}, p.text1);
            dl.fill({fx + 10 - w, fy + 5 - static_cast<float>(k), w, 1}, p.text1);
        }
    }
}

namespace
{
void drawScale(DrawList& dl, const UiContext& ctx, float right, float top, float bottom)
{
    static constexpr struct
    {
        float db;
        const char* text;
    } labels[] = {{3, "3"}, {0, "0"}, {-10, "-10"}, {-20, "-20"}, {-30, "-30"}, {-40, "-40"}, {-50, "-50"}};
    for (const auto& l : labels)
        dl.text(right, meterY(l.db, top, bottom), Align::Right, TextStyleId::Caption, ctx.palette.text3, l.text);
    dl.text(right, bottom + 6, Align::Right, TextStyleId::Caption, ctx.palette.text3, "\xE2\x88\x92\xE2\x88\x9E");
}
} // namespace

void Meter::drawColumn(DrawList& dl, const UiContext& ctx, float x, const MeterModel& m, float centre)
{
    const float cx = x + centre;
    dl.text(cx, layout::contentTop + 10, Align::Centre, TextStyleId::Caption, ctx.palette.text2, m.caption);
    if (m.scale)
        drawScale(dl, ctx, x + kColScaleR, kBusTop, kBusBottom);
    auto mm = m;
    mm.markerOver = true;
    drawBars(dl, ctx, cx - 9, kBusTop, kBusBottom, 10, mm);
}

void Meter::drawBusPair(DrawList& dl, const UiContext& ctx, std::string_view leftCaption, const MeterModel& left,
                        std::string_view rightCaption, const MeterModel& right)
{
    const struct
    {
        std::string_view caption;
        const MeterModel& m;
    } cols[] = {{leftCaption, left}, {rightCaption, right}};
    const auto w = [&ctx](std::string_view s) { return ctx.measure ? ctx.measure(TextStyleId::Caption, s) : 0.0f; };
    const bool sideBySide = (w(leftCaption) + w(rightCaption)) / 2 + 6 <= kBusPitch;
    for (int i = 0; i < 2; ++i)
    {
        const float cx = kBusX + kBusPitch * static_cast<float>(i) + kBusW / 2;
        const float y = sideBySide ? layout::contentTop + 8.0f : (i == 0 ? layout::contentTop + 4.0f : layout::contentTop + 20.0f);
        dl.text(cx, y, Align::Centre, TextStyleId::Caption, ctx.palette.text2, cols[i].caption);
        auto m = cols[i].m;
        m.markerOver = true;
        drawBars(dl, ctx, cx - 9, kBusTop, kBusBottom, 10, m);
    }
}

void Meter::drawBusStrip(DrawList& dl, const UiContext& ctx, RectF stripRect, std::string_view footerLabel,
                         const MeterModel& m, bool selected)
{
    const auto& p = ctx.palette;
    const auto& style = ctx.style;
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const float cx = stripRect.x + stripRect.w / 2;

    // Neutral interior identical whether selected or not; frame-only 2 lpx accent border when selected (PR-D2 D-07).
    dl.fill(stripRect, p.surface2, rad);
    dl.stroke(stripRect, selected ? p.accent : p.border, selected ? style.focusOutlineWidth : 1.0f, rad);

    // Numeric Peak dB hold readout at top.
    const float peak = std::max(m.peakDb[0], m.peakDb[1]);
    char dbBuf[12];
    formatPeakDb(peak, dbBuf, sizeof dbBuf);
    const std::uint32_t peakInk =
        (m.clip[0] || m.clip[1] || peak >= -0.05f) ? p.meterHigh : (peak >= -6.0f ? p.warn : p.text2);
    dl.text(cx, stripRect.y + 12.0f, Align::Centre, TextStyleId::Caption, peakInk, dbBuf);

    // Direct-over-VU stereo meter bars with draggable horizontal fader cap (markerOver = true).
    const RectF mr = busStripMeterRect(stripRect);
    auto mm = m;
    mm.markerOver = true;
    drawBars(dl, ctx, cx - 9.0f, mr.y + 4.0f, mr.y + mr.h - 4.0f, 10.0f, mm);

    // Pure square rigid footer label at bottom (SND A / SND B / MST) — zero FX shortcut chips (INV-D2-07).
    const RectF footer {stripRect.x + 2.0f, stripRect.y + stripRect.h - 32.0f, stripRect.w - 4.0f, 30.0f};
    dl.fill(footer, p.surface3, rad);
    dl.stroke(footer, p.borderStrong, 1.0f, rad);
    dl.text(cx, footer.y + footer.h / 2 + 1.0f, Align::Centre,
            fitStyle(ctx.measure, {TextStyleId::Caption}, footerLabel, footer.w - 4.0f), p.text1, footerLabel);
}

MeterModel Meter::bus(params::MeterBusId id, const EngineFeeds* feeds, const UiState* state, double nowMs) noexcept
{
    static const EngineFeeds silent {};
    const auto& f = feeds != nullptr ? *feeds : silent;
    const auto& l = f.bus(id);
    const float holdDb = f.busPeakHoldDb(id);
    MeterModel m;
    bool useMasterFader = false;
    switch (id)
    {
    case params::MeterBusId::Master:
        m.caption = "MASTER";
        useMasterFader = true;
        break;
    case params::MeterBusId::Send:
        m.caption = "SEND";
        break;
    case params::MeterBusId::SendB:
        m.caption = "SEND B";
        break;
    case params::MeterBusId::Headphone:
        m.caption = "HP";
        break;
    case params::MeterBusId::Count_:
        m.caption = "MASTER";
        useMasterFader = true;
        break;
    }
    for (int ch = 0; ch < 2; ++ch)
    {
        m.db[ch] = l.db[ch];
        m.peakDb[ch] = std::max(l.peakDb[ch], holdDb);
        m.clip[ch] = nowMs - l.clipAtMs[ch] < kClipLatchMs;
    }
    m.faderDb = -120.0f; // no marker unless the state gives a real fader below (SEND has none: no fake 0 dB cap)
    if (useMasterFader && state != nullptr)
        m.faderDb = state->masterGain > 0 ? 20.0f * std::log10(state->masterGain) : -120.0f;
    return m;
}

MeterModel Meter::bus(std::string_view binds, const EngineFeeds* feeds, const UiState* state, double nowMs) noexcept
{
    return bus(params::meterBusIdFromString(binds).value_or(params::MeterBusId::Master), feeds, state, nowMs);
}

void Meter::build(DrawList& dl, const UiContext& ctx) const
{
    drawColumn(dl, ctx, column_.x, bus(bus_, feeds_, state_, ctx.nowMs), kColMid);
}

bool Meter::dirty(double nowMs) const
{
    if (feeds_ == nullptr)
        return false;
    const auto& l = feeds_->bus(bus_);
    return l.db[0] > -120.0f || l.db[1] > -120.0f ||
           (l.peakDb[0] > -120.0f && nowMs - l.peakAtMs[0] < tk::motionPeakHoldMs + 20) ||
           (l.peakDb[1] > -120.0f && nowMs - l.peakAtMs[1] < tk::motionPeakHoldMs + 20) ||
           nowMs - l.clipAtMs[0] < kClipLatchMs + 20 || nowMs - l.clipAtMs[1] < kClipLatchMs + 20;
}

} // namespace gui
