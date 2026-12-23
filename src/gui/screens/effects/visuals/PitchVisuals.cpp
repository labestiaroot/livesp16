// pitchSplice (VINTAGE PITCH): animated 60fps 3-panel harmonizer visual (RAM / READ / D/A) + right Mix strip.
// Scales cleanly across full device.fx height (308 lpx) and legacy kZone height (152 lpx) using
// fxvis::layout::pitchMainRect(zone_) and fxvis::layout::rightMixStripRect(zone_). Zero heap allocations per frame.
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
constexpr float kFref = 33488.0f;     // A/D frame clock (Hz)
constexpr float kWinWords = 1024.0f;  // pointer window (words)
constexpr float kToothSeconds = 1.6f; // on-screen tooth period in slow motion
constexpr float kTwoPi = 6.2831853f;

float frac(float x) noexcept
{
    return x - std::floor(x);
}

void formatPitchPill(int semis, int cents, char* buf, std::size_t cap) noexcept
{
    char sBuf[24]{};
    char cBuf[24]{};
    if (semis > 0)
        std::snprintf(sBuf, sizeof sBuf, "+%d ST", semis);
    else if (semis < 0)
        std::snprintf(sBuf, sizeof sBuf, "%d ST", semis);
    else
        std::snprintf(sBuf, sizeof sBuf, "0 ST");

    if (cents > 0)
        std::snprintf(cBuf, sizeof cBuf, "+%d CT", cents);
    else if (cents < 0)
        std::snprintf(cBuf, sizeof cBuf, "%d CT", cents);
    else
        std::snprintf(cBuf, sizeof cBuf, "0 CT");

    std::snprintf(buf, cap, "%s  %s", sBuf, cBuf);
}

class PitchSplice final : public FxVisual
{
public:
    static constexpr int kSawPoints = 64;
    static constexpr int kArcPoints = 24;
    static constexpr int kScopePoints = 97;

    explicit PitchSplice(RectF zone)
        : FxVisual(zone), sawA_(kSawPoints), sawB_(kSawPoints), jump_(kArcPoints), scopeIn_(kScopePoints)
    {
    }

    std::string_view kind() const noexcept override { return "pitchSplice"; }

    bool setModel(const VisualModel& m) override
    {
        model_ = m;
        return true; // live: rebuilt per frame while animating
    }

    bool dirty(double) const override { return animating(); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        advance(ctx.nowMs);
        const auto& p = ctx.palette;
        zoneBox(dl, p, zone_);

        const RectF mainR = fxvis::layout::pitchMainRect(zone_);
        const RectF mixR = fxvis::layout::rightMixStripRect(zone_);
        const std::uint32_t accentCol = model_.colour != 0 ? model_.colour : p.accent;
        drawMixStrip(dl, p, mixR, model_.mix, accentCol, model_.opacity);

        if (mainR.w < 60.0f || mainR.h < 40.0f)
            return;

        const Clock c = clock();
        const float sig = signalLevel01();
        const bool compact = mainR.h < 180.0f;
        const float hdrH = compact ? 22.0f : 32.0f;
        const float hdrGap = compact ? 4.0f : 8.0f;

        buildHeader(dl, p, {mainR.x, mainR.y, mainR.w, hdrH}, c, compact);

        const RectF body{mainR.x, mainR.y + hdrH + hdrGap, mainR.w, std::max(24.0f, mainR.h - hdrH - hdrGap)};
        const float gap = compact ? 8.0f : 10.0f;
        const float availW = std::max(30.0f, body.w - 2.0f * gap);
        const float ramW = std::floor(availW * 0.31f);
        const float readW = std::floor(availW * 0.41f);
        const float dacW = std::max(10.0f, availW - ramW - readW);

        const RectF ramR{body.x, body.y, ramW, body.h};
        const RectF readR{ramR.right() + gap, body.y, readW, body.h};
        const RectF dacR{readR.right() + gap, body.y, dacW, body.h};

        buildRam(dl, p, ramR, c, sig, compact);
        buildRead(dl, p, readR, c, sig, compact);
        buildDac(dl, p, dacR, c, sig, compact);
    }

private:
    struct Clock
    {
        float ratio;
        float rate; // windows per real second the read pointer moves (+: toward W)
        float slow; // real seconds per displayed second (<= 1)
        float t;    // real time now (s)
        float fin;  // read clock (Hz)
        bool still; // no shift: the pointer stands
    };

    float signalLevel01() const noexcept
    {
        float inLv = std::max(model_.in[0], model_.in[1]);
        float outLv = std::max(model_.out[0], model_.out[1]);
        if (model_.telemetry != nullptr && model_.telemetry->valid != 0)
        {
            inLv = std::max(dbToNorm(model_.telemetry->inDb[0]), dbToNorm(model_.telemetry->inDb[1]));
            outLv = std::max(dbToNorm(model_.telemetry->outDb[0]), dbToNorm(model_.telemetry->outDb[1]));
        }
        const float peak = std::max({inLv, outLv, std::clamp(model_.limit, 0.0f, 1.0f)});
        return std::clamp(std::isfinite(peak) ? peak : 0.0f, 0.0f, 1.0f);
    }

    bool animating() const noexcept
    {
        const bool telActive =
            model_.telemetry != nullptr && model_.telemetry->valid != 0 && model_.telemetry->active != 0;
        return model_.playing || telActive || model_.limit > 0.01f || std::max(model_.in[0], model_.in[1]) > 0.002f;
    }

    void advance(double nowMs) const
    {
        if (lastMs_ >= 0.0 && animating())
            displaySeconds_ += std::min(0.1, std::max(0.0, (nowMs - lastMs_) / 1000.0));
        lastMs_ = nowMs;
    }

    Clock clock() const noexcept
    {
        Clock c{};
        c.ratio = std::clamp(std::isfinite(model_.pitchRatio) ? model_.pitchRatio : 1.0f, 0.5f, 2.0f);
        c.rate = (c.ratio - 1.0f) * kFref / kWinWords;
        c.still = std::fabs(c.rate) < 1e-3f;
        const float tooth = c.still ? 1.0f : 1.0f / std::fabs(c.rate);
        c.slow = std::min(1.0f, tooth / kToothSeconds);
        c.t = static_cast<float>(std::fmod(displaySeconds_, 3600.0)) * c.slow;
        c.fin = c.ratio * kFref;
        return c;
    }

    // Tap A's position in its window at real time t: 0 = at the write side, 1 = a window behind.
    static float pointer(const Clock& c, float t) noexcept { return c.still ? 0.5f : frac(0.5f - c.rate * t); }

    static float lastSplice(const Clock& c, float t) noexcept
    {
        if (c.still)
            return -1e9f;
        const float k = std::floor(0.5f - c.rate * t);
        const float edge = c.rate > 0.0f ? k + 1.0f : k;
        return (0.5f - edge) / c.rate;
    }

    float xfadeStart() const noexcept { return 512.0f - std::round(160.0f * std::clamp(model_.pitchAge, 0.0f, 1.0f)); }

    float refA(const Clock& c, float t) const noexcept
    {
        const float s = lastSplice(c, t);
        const float reads = (t - s) * c.fin - xfadeStart();
        if (reads < 0.0f || reads >= kWinWords)
            return 0.0f;
        return (reads < 512.0f ? reads : kWinWords - reads) / 512.0f;
    }

    // ------------------------------------------------------------------------------------------------ Header bar
    void buildHeader(DrawList& dl, const tk::Palette& p, RectF hdr, const Clock& c, bool compact) const
    {
        const float cy = hdr.y + hdr.h * 0.5f;
        char buf[48]{};
        std::snprintf(buf, sizeof buf, "RATIO \xc3\x97%.3f", static_cast<double>(c.ratio));
        dl.text(hdr.x + 2.0f, cy, Align::Left, compact ? TextStyleId::Caption : TextStyleId::BodyStrong, p.text2, buf);

        if (! compact)
        {
            std::snprintf(buf, sizeof buf, "FIN %.1f kHz \xc2\xb7 FREF 33.5 kHz", static_cast<double>(c.fin) / 1000.0);
            dl.text(hdr.x + 132.0f, cy, Align::Left, TextStyleId::Caption, p.text3, buf);
        }

        // Prominent pitch interval + cents readout pill in header centre.
        char pillBuf[64]{};
        formatPitchPill(model_.pitchSemis, model_.pitchCents, pillBuf, sizeof pillBuf);
        const float pillW = compact ? 148.0f : 188.0f;
        const float pillH = std::max(18.0f, hdr.h - 2.0f);
        const RectF pill{hdr.x + (hdr.w - pillW) * 0.5f, hdr.y + (hdr.h - pillH) * 0.5f, pillW, pillH};
        dl.fill(pill, p.surface2, 4);
        dl.stroke(pill, ink(model_, p, 0.75f), 1.5f, 4);
        dl.text(pill.x + pill.w * 0.5f, pill.y + pill.h * 0.5f, Align::Centre,
                compact ? TextStyleId::Caption : TextStyleId::BodyStrong, p.text1, pillBuf);

        // Live A/D LIMIT LED pill on header right.
        const float ledW = 58.0f;
        const float ledH = std::min(22.0f, hdr.h - 2.0f);
        const RectF led{hdr.right() - ledW, hdr.y + (hdr.h - ledH) * 0.5f, ledW, ledH};
        const float lim = std::clamp(model_.limit, 0.0f, 1.0f);
        dl.fill(led, lim > 0.02f ? theme::withOpacity(p.rec, (0.35f + 0.65f * lim) * model_.opacity) : p.surface2, 3);
        dl.stroke(led, lim > 0.02f ? p.rec : p.border, 1.0f, 3);
        dl.text(led.x + led.w * 0.5f, led.y + led.h * 0.5f, Align::Centre, TextStyleId::Caption,
                lim > 0.02f ? p.text1 : p.text3, "LIMIT");
    }

    // ------------------------------------------------------------------------------------------------ RAM panel
    void buildRam(DrawList& dl, const tk::Palette& p, RectF r, const Clock& c, float sig, bool compact) const
    {
        dl.fill(r, p.surface1, 4);
        dl.stroke(r, p.border, 1.0f, 4);

        const float padX = compact ? 8.0f : 12.0f;
        const float x0 = r.x + padX;
        const float x1 = r.right() - padX - 4.0f;
        if (x1 <= x0 + 10.0f)
            return;

        const float topCapY = r.y + (compact ? 9.0f : 14.0f);
        dl.text(x0, topCapY, Align::Left, TextStyleId::Caption, p.text2, "RAM");
        dl.text(x0 + 36.0f, topCapY, Align::Left, TextStyleId::Caption, p.text3, "NEWEST \xe2\x86\x92 W");

        const float presetWords = std::max(0.0f, model_.pitchDelayMs) * 0.001f * kFref;
        const float span = (presetWords + kWinWords) * 1.12f;
        const auto wordX = [&](float age) { return x1 - age / span * (x1 - x0); };

        const float waveTop = r.y + (compact ? 22.0f : 34.0f);
        const float waveBot = r.bottom() - (compact ? 22.0f : 34.0f);
        const float mid = 0.5f * (waveTop + waveBot);
        const float h = std::max(10.0f, 0.5f * (waveBot - waveTop) - 4.0f);

        const float wa = std::clamp(wordX(presetWords + kWinWords), x0, x1);
        const float wb = std::clamp(wordX(presetWords), x0, x1);

        // Live signal-reactive window glow band.
        if (wb > wa + 1.0f)
            dl.fill({wa, mid - h - 2.0f, wb - wa, 2.0f * h + 4.0f}, ink(model_, p, 0.06f + 0.14f * sig), 2);

        const float written = c.t * kFref;
        const float ampScale = 0.45f + 0.55f * sig;
        const float steps = 4.0f + 28.0f * (1.0f - std::clamp(model_.pitchAge, 0.0f, 1.0f));
        for (float x = x0; x < x1 - 2.0f; x += 4.0f)
        {
            const float age = (x1 - x) / (x1 - x0) * span;
            const float ph = (written - age) / kWinWords;
            float v = 0.65f * std::sin(kTwoPi * 5.0f * ph) + 0.35f * std::sin(kTwoPi * 11.0f * ph + 1.3f);
            v = std::round(v * steps) / steps;
            const float bh = std::max(1.0f, std::fabs(v) * 0.85f * ampScale * h);
            const bool inWin = x >= wa && x <= wb;
            const std::uint32_t barCol = inWin ? ink(model_, p, 0.38f + 0.52f * sig)
                                               : theme::withOpacity(p.text3, (0.35f + 0.35f * sig) * model_.opacity);
            dl.fill({x, mid - bh, 3.0f, 2.0f * bh}, barCol, 1);
        }
        hline(dl, x0, x1, mid, p.border);

        // Window bracket (30.6 ms) and optional preset DELAY gap.
        const float by = mid + h + (compact ? 6.0f : 10.0f);
        hline(dl, wa, wb, by, ink(model_, p, 0.65f));
        vline(dl, wa, by - 5.0f, by + 1.0f, ink(model_, p, 0.65f));
        vline(dl, wb, by - 5.0f, by + 1.0f, ink(model_, p, 0.65f));
        dl.text(0.5f * (wa + wb), std::min(r.bottom() - 8.0f, by + 11.0f), Align::Centre, TextStyleId::Caption, p.text3,
                "WINDOW 30.6 ms");
        if (presetWords > 1.0f)
        {
            hline(dl, wb + 3.0f, x1, by, theme::withOpacity(p.text3, 0.6f * model_.opacity));
            char buf[24]{};
            std::snprintf(buf, sizeof buf, "+%d ms", static_cast<int>(std::lround(model_.pitchDelayMs)));
            dl.text(0.5f * (wb + x1), by - 9.0f, Align::Centre, TextStyleId::Caption, p.text3, buf);
        }

        // Write head W, read tap A, and animated splice arc.
        vline(dl, x1, mid - h - 4.0f, mid + h + 4.0f, p.text1, 2.0f);
        dl.text(x1, std::max(topCapY + 10.0f, mid - h - 10.0f), Align::Centre, TextStyleId::Caption, p.text1, "W");

        const float wobble = 2.0f * model_.pitchAge * std::sin(c.t * 37.0f) * (c.still ? 0.0f : 1.0f);
        const float u = pointer(c, c.t);
        const float ax = std::clamp(wordX(presetWords + u * kWinWords) + wobble, x0, x1);
        const float since = c.t - lastSplice(c, c.t);
        const float arcLife = 0.25f * c.slow;
        if (since >= 0.0f && since < arcLife)
        {
            const float from = std::clamp(wordX(presetWords + (c.rate > 0.0f ? 0.0f : 1.0f) * kWinWords), x0, x1);
            const float to = std::clamp(wordX(presetWords + (c.rate > 0.0f ? 1.0f : 0.0f) * kWinWords), x0, x1);
            const float arcH = compact ? 12.0f : 22.0f;
            std::array<float, kArcPoints> xs{}, ys{};
            for (int i = 0; i < kArcPoints; ++i)
            {
                const float s = static_cast<float>(i) / static_cast<float>(kArcPoints - 1);
                xs[static_cast<std::size_t>(i)] = from + (to - from) * s;
                ys[static_cast<std::size_t>(i)] =
                    std::max(topCapY + 8.0f, mid - h - 2.0f - arcH * 4.0f * s * (1.0f - s));
            }
            const float fade = (1.0f - since / arcLife) * (0.55f + 0.45f * sig);
            jump_.build(xs.data(), ys.data(), kArcPoints, 2.0f, NAN);
            jump_.emit(dl, ink(model_, p, fade), 0);
            if (! compact)
                dl.text(0.5f * (from + to), std::max(topCapY + 10.0f, mid - h - arcH - 8.0f), Align::Centre,
                        TextStyleId::Caption, theme::withOpacity(p.text1, fade * model_.opacity), "SPLICE");
        }
        dl.fill({ax - 2.0f, mid - h - 4.0f, 4.0f, 2.0f * h + 8.0f}, ink(model_, p, 0.65f + 0.35f * sig), 2);
        dl.text(ax, mid + h + 2.0f, Align::Centre, TextStyleId::Caption, ink(model_, p), "A");
    }

    // ------------------------------------------------------------------------------------------------ READ panel
    void buildRead(DrawList& dl, const tk::Palette& p, RectF r, const Clock& c, float sig, bool compact) const
    {
        dl.fill(r, p.surface1, 4);
        dl.stroke(r, p.border, 1.0f, 4);

        const float padX = compact ? 8.0f : 12.0f;
        const float topCapY = r.y + (compact ? 9.0f : 14.0f);
        const float x0 = r.x + 48.0f;
        const float x1 = r.right() - 22.0f;
        if (x1 <= x0 + 20.0f)
            return;

        dl.text(r.x + padX, topCapY, Align::Left, TextStyleId::Caption, p.text2, "READ DELAY");
        char buf[40]{};
        if (c.still)
            std::snprintf(buf, sizeof buf, "NO SHIFT");
        else if (c.slow < 0.999f)
            std::snprintf(buf, sizeof buf,
                          "SLOW-MO \xc3\x97"
                          "1/%d",
                          static_cast<int>(std::lround(1.0f / c.slow)));
        else
            std::snprintf(buf, sizeof buf, "REAL TIME");
        dl.text(r.right() - padX, topCapY, Align::Right, TextStyleId::Caption, p.text3, buf);

        const float innerTop = r.y + (compact ? 22.0f : 32.0f);
        const float innerBot = r.bottom() - (compact ? 8.0f : 12.0f);
        const float innerH = std::max(28.0f, innerBot - innerTop);
        const float laneH = std::max(14.0f, innerH * (compact ? 0.24f : 0.22f));
        const float laneGap = compact ? 6.0f : 10.0f;
        const float top = innerTop;
        const float bottom = std::max(top + 14.0f, innerBot - laneH - laneGap);
        const float lane0 = bottom + laneGap;
        const float lane1 = innerBot;

        const int d0 = static_cast<int>(std::lround(model_.pitchDelayMs));
        std::snprintf(buf, sizeof buf, "%d", d0 + 31);
        dl.text(x0 - 6.0f, top + 4.0f, Align::Right, TextStyleId::Caption, p.text3, buf);
        std::snprintf(buf, sizeof buf, "%d ms", d0);
        dl.text(x0 - 6.0f, bottom - 4.0f, Align::Right, TextStyleId::Caption, p.text3, buf);
        hline(dl, x0, x1, bottom, p.border);
        hline(dl, x0, x1, top, theme::withOpacity(p.border, 0.5f));
        dl.text(r.x + padX, 0.5f * (lane0 + lane1), Align::Left, TextStyleId::Caption, p.text3, "XFADE");

        const float span = c.still ? 0.06f : 2.5f / std::fabs(c.rate);
        const float t0 = c.t - span;
        const auto tx = [&](float t) { return x0 + (t - t0) / span * (x1 - x0); };
        const auto uy = [&](float u) { return bottom - u * (bottom - top); };
        const float delayB = kWinWords / c.fin;

        buildSaw(c, t0, c.t, 0.0f, tx, uy, sawA_);
        buildSaw(c, t0, c.t, delayB, tx, uy, sawB_);
        sawB_.emit(dl, ink(model_, p, 0.30f + 0.15f * sig), 0);
        sawA_.emit(dl, ink(model_, p, 0.65f + 0.35f * sig), 0);

        if (! c.still)
        {
            const float stepPeriod = 1.0f / std::fabs(c.rate);
            for (float s = lastSplice(c, c.t); s > t0; s -= stepPeriod)
            {
                vline(dl, tx(s), bottom + 1.0f, bottom + 6.0f, p.text2, 2.0f);
                if (s + delayB <= c.t)
                    vline(dl, tx(s + delayB), bottom + 1.0f, bottom + 4.0f, theme::withOpacity(p.text2, 0.45f));
            }
        }

        hline(dl, x0, x1, lane1, p.border);
        const float xfadeAlpha = 0.32f + 0.48f * sig;
        for (float x = x0; x < x1; x += 3.0f)
        {
            const float a = refA(c, t0 + (x - x0) / (x1 - x0) * span);
            if (a > 0.0f)
            {
                const float bh = a * (lane1 - lane0);
                dl.fill({x, lane1 - bh, 3.0f, bh}, ink(model_, p, xfadeAlpha));
            }
        }

        const float uA = pointer(c, c.t);
        const float uB = pointer(c, c.t - delayB);
        dl.fill({x1 - 4.0f, uy(uA) - 4.0f, 8.0f, 8.0f}, ink(model_, p), 4);
        dl.fill({x1 - 3.0f, uy(uB) - 3.0f, 6.0f, 6.0f}, ink(model_, p, 0.45f), 3);
        dl.text(x1 + 6.0f, uy(uA), Align::Left, TextStyleId::Caption, ink(model_, p), "A");
        dl.text(x1 + 6.0f, uy(uB) + (std::fabs(uA - uB) < 0.12f ? 11.0f : 0.0f), Align::Left, TextStyleId::Caption,
                ink(model_, p, 0.55f), "B");
    }

    template <typename TX, typename UY>
    void buildSaw(const Clock& c, float t0, float t1, float lag, TX tx, UY uy, Polyline& out) const
    {
        std::array<float, kSawPoints> xs{}, ys{};
        int n = 0;
        auto put = [&](float t, float u)
        {
            if (n < kSawPoints)
            {
                xs[static_cast<std::size_t>(n)] = tx(t);
                ys[static_cast<std::size_t>(n)] = uy(u);
                ++n;
            }
        };
        put(t0, pointer(c, t0 - lag));
        if (! c.still)
        {
            const float period = 1.0f / std::fabs(c.rate);
            float s = lastSplice(c, t0 - lag) + period + lag;
            for (; s < t1 && n + 2 < kSawPoints; s += period)
            {
                put(s, c.rate > 0.0f ? 0.0f : 1.0f);
                put(s, c.rate > 0.0f ? 1.0f : 0.0f);
            }
        }
        put(t1, pointer(c, t1 - lag));
        out.build(xs.data(), ys.data(), n, 2.0f, NAN);
    }

    // ------------------------------------------------------------------------------------------------ D/A panel
    void buildDac(DrawList& dl, const tk::Palette& p, RectF r, const Clock& c, float sig, bool compact) const
    {
        dl.fill(r, p.surface1, 4);
        dl.stroke(r, p.border, 1.0f, 4);

        const float padX = compact ? 8.0f : 12.0f;
        const float x0 = r.x + padX;
        const float x1 = r.right() - padX;
        const float sw = x1 - x0;
        if (sw < 20.0f)
            return;

        const float topCapY = r.y + (compact ? 9.0f : 14.0f);
        dl.text(x0, topCapY, Align::Left, TextStyleId::Caption, p.text2, "D/A STAIRCASE");
        char buf[32]{};
        std::snprintf(buf, sizeof buf, "AGE %d%%", static_cast<int>(std::lround(model_.pitchAge * 100.0f)));
        dl.text(x1, topCapY, Align::Right, TextStyleId::Caption, p.text3, buf);

        // Scope region: smooth input sine vs quantized D/A staircase reacting to signal level.
        const float scopeTop = r.y + (compact ? 20.0f : 32.0f);
        const float fbTop = r.bottom() - (compact ? 26.0f : 58.0f);
        const float scopeBot = std::max(scopeTop + 18.0f, fbTop - (compact ? 4.0f : 10.0f));
        const float sy = 0.5f * (scopeTop + scopeBot);
        const float sh = std::max(8.0f, 0.5f * (scopeBot - scopeTop) - 2.0f) * (0.50f + 0.50f * sig);
        hline(dl, x0, x1, sy, p.border);

        const float scroll = frac(c.t * 0.5f / c.slow * 0.25f);
        std::array<float, kScopePoints> xs{}, ys{};
        for (int i = 0; i < kScopePoints; ++i)
        {
            const float s = static_cast<float>(i) / static_cast<float>(kScopePoints - 1);
            xs[static_cast<std::size_t>(i)] = x0 + s * sw;
            ys[static_cast<std::size_t>(i)] = sy - sh * std::sin(kTwoPi * (2.0f * s + scroll));
        }
        scopeIn_.build(xs.data(), ys.data(), kScopePoints, 1.0f, NAN);
        scopeIn_.emit(dl, theme::withOpacity(p.text3, (0.45f + 0.35f * sig) * model_.opacity), 0);

        const int steps = std::max(8, static_cast<int>(std::lround(22.0f * c.ratio)));
        const float levels = 3.0f + 9.0f * (1.0f - std::clamp(model_.pitchAge, 0.0f, 1.0f));
        const float stepW = sw / static_cast<float>(steps);
        const std::uint32_t stairCol = ink(model_, p, 0.60f + 0.40f * sig);
        float prev = NAN;
        for (int k = 0; k < steps; ++k)
        {
            const float s = (static_cast<float>(k) + 0.5f) / static_cast<float>(steps);
            const float v = std::round(std::sin(kTwoPi * (2.0f * c.ratio * s + scroll)) * levels) / levels;
            const float y = sy - sh * v;
            const float x = x0 + static_cast<float>(k) * stepW;
            hline(dl, x, x + stepW, y, stairCol, 2.0f);
            if (! std::isnan(prev))
                vline(dl, x, std::min(prev, y), std::max(prev, y), ink(model_, p, 0.45f + 0.35f * sig), 1.0f);
            prev = y;
        }

        // Feedback harmonic cascade at bottom of D/A panel.
        const float fbBase = fbTop + (r.bottom() - fbTop) * 0.45f;
        const float fb = std::clamp(model_.pitchFeedback, -1.0f, 1.0f);
        if (std::fabs(fb) < 0.005f)
        {
            dl.text(x0, fbBase, Align::Left, TextStyleId::Caption, p.text3, "FEEDBACK OFF");
            return;
        }
        dl.text(x0, fbBase, Align::Left, TextStyleId::Caption, p.text3, "FB");
        hline(dl, x0 + 24.0f, x1, fbBase, theme::withOpacity(p.border, 0.6f));
        const float maxBarH = compact ? 10.0f : 22.0f;
        float g = 1.0f;
        const float semis = static_cast<float>(model_.pitchSemis) + static_cast<float>(model_.pitchCents) / 100.0f;
        const int maxPasses = 7;
        const float passStep = std::max(24.0f, (sw - 34.0f) / static_cast<float>(maxPasses));
        for (int k = 0; k < maxPasses; ++k)
        {
            const float bx = x0 + 30.0f + static_cast<float>(k) * passStep;
            if (bx > x1 - 10.0f)
                break;
            const float hgt = std::max(maxBarH * g, 2.0f);
            const bool down = fb < 0.0f && (k % 2 == 1);
            dl.fill({bx, down ? fbBase : fbBase - hgt, 6.0f, hgt}, ink(model_, p, k == 0 ? 1.0f : 0.78f), 2);
            if (! compact)
            {
                std::snprintf(buf, sizeof buf, "%+.0f", static_cast<double>(semis * static_cast<float>(k + 1)));
                dl.text(bx + 3.0f, r.bottom() - 9.0f, Align::Centre, TextStyleId::Caption, p.text3, buf);
            }
            g *= std::fabs(fb) * 0.92f;
            if (g < 0.03f)
                break;
        }
    }

    mutable double displaySeconds_ = 0.62; // idle frame: mid-tooth
    mutable double lastMs_ = -1.0;
    mutable Polyline sawA_, sawB_, jump_, scopeIn_;
};
} // namespace

std::unique_ptr<FxVisual> makePitchSplice(RectF zone)
{
    return std::make_unique<PitchSplice>(zone);
}
} // namespace gui::screens::fxvis
