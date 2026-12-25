#include "gui/widgets/ChannelStrip.h"

#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Meter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
constexpr float kPi = 3.14159265f;

// Matches gui::screens::volumeDb() (GainDb.h) 1:1 without depending on screens/.
float faderVolumeDb(float index) noexcept
{
    const long i = std::lround(index);
    if (i <= 0)
        return -120.0f;
    double g = 0.0;
    if (i < 10)
        g = std::pow(10.0, (-54.0 + static_cast<double>(i - 1) * (13.0 / 8.0)) / 20.0);
    else if (i <= 100)
        g = (static_cast<double>(i) / 100.0) * (static_cast<double>(i) / 100.0);
    else
        g = std::exp2(std::log(static_cast<double>(i > 127 ? 127 : i) / 100.0) / std::log(1.27));
    return static_cast<float>(20.0 * std::log10(g));
}
} // namespace

void ChannelStrip::arc(DrawList& dl, float cx, float cy, float r, float a0, float a1, float width, std::uint32_t c)
{
    if (a1 < a0)
        std::swap(a0, a1);
    const float len = (a1 - a0) * r, h = width * 0.5f;
    const int n = std::max(1, static_cast<int>(std::ceil(len / 1.5f)));
    for (int i = 0; i <= n; ++i)
    {
        const float a = a0 + (a1 - a0) * static_cast<float>(i) / static_cast<float>(n);
        dl.fill({cx + r * std::cos(a) - h, cy + r * std::sin(a) - h, width, width}, c, h);
    }
}

void ChannelStrip::miniRing(DrawList& dl, const UiContext& ctx, float cx, float cy, float v, bool bipolar,
                            std::uint32_t colour, std::string_view letter, bool dim)
{
    const auto& p = ctx.palette;
    constexpr float r = 12;
    dl.fill({cx - r, cy - r, 2 * r, 2 * r}, p.surface3, r);
    const float a0 = kPi * 0.75f, a1 = kPi * 2.25f;
    const float st = bipolar ? kPi * 1.5f : a0, en = a0 + (a1 - a0) * std::clamp(v, 0.0f, 1.0f);
    if (std::fabs(en - st) > 0.02f)
        arc(dl, cx, cy, r, st, en, 3, dim ? theme::withOpacity(colour, 0.4f) : colour);
    dl.text(cx, cy + 1, Align::Centre, TextStyleId::Caption, dim ? p.text3 : p.text2, letter);
}

void ChannelStrip::draw(DrawList& dl, const UiContext& ctx, const ChannelStripModel& m)
{
    drawInRect(dl, ctx, rect(m.track), m);
}

void ChannelStrip::drawInRect(DrawList& dl, const UiContext& ctx, RectF r, const ChannelStripModel& m)
{
    const auto& p = ctx.palette;
    const auto& style = ctx.style;
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const float x = r.x, w = r.w, cx = x + w / 2;
    const bool output = m.variant == ChannelStripModel::Variant::Output;
    const bool dim = m.mute;

    // Neutral interior identical whether selected or unselected; selection is ONLY a rigid 2 lpx accent frame (D-07).
    dl.fill(r, p.surface2, rad);

    // Top row: Peak dB numeric readout (or outAssign badge in Output variant).
    if (output)
    {
        const bool assigned = m.outAssign != "--" && ! m.outAssign.empty();
        dl.fill({x + 2, r.y + 4, w - 4, 22}, p.surface3, rad);
        dl.text(cx, r.y + 15, Align::Centre, TextStyleId::Caption, assigned ? p.text1 : p.text3, m.outAssign);
    }
    else
    {
        const float peakVal = m.peakHoldDb > -119.0f ? m.peakHoldDb : std::max(m.peakDb[0], m.peakDb[1]);
        char dbBuf[12];
        formatPeakDb(m.mute ? -120.0f : peakVal, dbBuf, sizeof dbBuf);
        const std::uint32_t dbInk =
            m.mute ? p.text3 : (peakVal >= -0.05f ? p.meterHigh : (peakVal >= -6.0f ? p.warn : p.text2));
        dl.text(cx, r.y + 12, Align::Centre, TextStyleId::Caption, dbInk, dbBuf);
    }

    // Compact S / P mini rings side by side when w >= 56 (reclaims vertical space for long direct-over-VU fader).
    if (! output)
    {
        const float ringY = r.y + 38.0f;
        if (! m.midi)
        {
            miniRing(dl, ctx, x + w * 0.28f, ringY, m.send01, false, m.colour, "S", dim);
            miniRing(dl, ctx, x + w * 0.72f, ringY, 0.5f + 0.5f * std::clamp(m.pan, -1.0f, 1.0f), true, m.colour, "P",
                     dim);
        }
        else
            miniRing(dl, ctx, cx, ringY, 0.5f + 0.5f * std::clamp(m.pan, -1.0f, 1.0f), true, m.colour, "P", dim);

        constexpr float kRingR = 12.0f;
        const float a0 = kPi * 0.75f, a1 = kPi * 2.25f;
        if (m.hasPanMod)
        {
            const float panCx = m.midi ? cx : x + w * 0.72f;
            const float ang = a0 + (a1 - a0) * std::clamp(m.panMod01, 0.0f, 1.0f);
            dl.fill({panCx + kRingR * std::cos(ang) - 2.0f, ringY + kRingR * std::sin(ang) - 2.0f, 4.0f, 4.0f}, p.mod,
                    2.0f);
        }
        if (m.hasSendAMod && ! m.midi)
        {
            const float sendCx = x + w * 0.28f;
            const float ang = a0 + (a1 - a0) * std::clamp(m.sendAMod01, 0.0f, 1.0f);
            dl.fill({sendCx + kRingR * std::cos(ang) - 2.0f, ringY + kRingR * std::sin(ang) - 2.0f, 4.0f, 4.0f}, p.mod,
                    2.0f);
        }
        if (m.hasSendBMod && ! m.midi)
            dl.fill({x + w * 0.28f - 2.0f, ringY + 13.0f, 4.0f, 4.0f}, p.mod, 2.0f);

        // Passive micro-badges M / S (PR-D2 D-07: zero 32 touch MUTE/SOLO buttons; hardware MUTE + Pad toggles).
        const float badgeW = (w - 10.0f) / 2.0f;
        const float badgeY = r.y + 62.0f;
        const RectF mBadge{x + 4.0f, badgeY, badgeW, 18.0f};
        const RectF sBadge{x + 6.0f + badgeW, badgeY, badgeW, 18.0f};
        dl.fill(mBadge, m.mute ? p.accent : p.surface3, rad);
        dl.text(mBadge.x + mBadge.w / 2, mBadge.y + 10.0f, Align::Centre, TextStyleId::Caption,
                m.mute ? p.onAccent : p.text3, "M");
        dl.fill(sBadge, m.solo ? p.warn : p.surface3, rad);
        dl.text(sBadge.x + sBadge.w / 2, sBadge.y + 10.0f, Align::Centre, TextStyleId::Caption,
                m.solo ? p.onAccent : p.text3, "S");
    }

    // Optional mini gain-reduction bar (above VU when active).
    if (m.grDb < -0.1f)
    {
        const float grFrac = std::clamp(-m.grDb / 24.0f, 0.0f, 1.0f);
        const float grW = (w - 12.0f) * grFrac;
        dl.fill({x + 6.0f, r.y + 84.0f, w - 12.0f, 3.0f}, p.surface3);
        dl.fill({x + w - 6.0f - grW, r.y + 84.0f, grW, 3.0f}, p.warn);
    }

    // Direct-over-VU stereo meter with draggable horizontal fader cap (markerOver = true, PR-D2 D-07).
    const RectF mr = d2MeterRect(r);
    MeterModel mm;
    for (int ch = 0; ch < 2; ++ch)
    {
        mm.db[ch] = m.mute ? -120.0f : m.levelDb[ch];
        mm.peakDb[ch] = m.mute ? -120.0f : m.peakDb[ch];
    }
    mm.faderDb = m.faderDb;
    mm.dim = dim || m.otherSolo;
    mm.markerOver = true;
    mm.topDb = kMeterTopDb;
    Meter::drawBars(dl, ctx, x + (w - kBarsW) / 2, mr.y + 4.0f, mr.y + mr.h - 4.0f, 10.0f, mm);
    if (m.hasLevelMod)
    {
        const float modVol = std::clamp(m.levelMod01, 0.0f, 1.0f) * 127.0f;
        const float modDb = faderVolumeDb(modVol);
        const float modY =
            std::clamp(meterY(modDb, mr.y + 4.0f, mr.y + mr.h - 4.0f, kMeterTopDb), mr.y + 6.0f, mr.y + mr.h - 6.0f);
        dl.fill({x + (w - kBarsW) / 2.0f - 4.0f, modY - 1.5f, kBarsW + 8.0f, 3.0f}, p.mod, 1.0f);
    }

    // Pure square rigid footer at bottom (aligned with SND A / SND B / MST bus footers).
    const auto chip = m.hasContent ? m.colour : m.colourDim;
    const RectF footer{x + 2.0f, r.y + r.h - 32.0f, w - 4.0f, 30.0f};
    dl.fill(footer, m.mute ? theme::withOpacity(chip, 0.45f) : chip, rad);
    char number[8];
    std::string_view label = m.footerLabel;
    if (label.empty())
    {
        std::snprintf(number, sizeof number, "%d", m.track);
        label = number;
    }
    dl.text(cx, footer.y + footer.h / 2 + 1.0f, Align::Centre,
            fitStyle(ctx.measure, {TextStyleId::BodyStrong, TextStyleId::Label, TextStyleId::Caption}, label,
                     footer.w - 4.0f),
            m.hasContent ? p.onAccent : p.text1, label);
    if (m.mute)
    {
        const float chipR = footer.x + footer.w;
        glyph::line(dl, chipR - 10, footer.y + 4, chipR - 2, footer.y + 12, 1.5f, p.text1);
        glyph::line(dl, chipR - 2, footer.y + 4, chipR - 10, footer.y + 12, 1.5f, p.text1);
    }

    // Border: frame-only 2 lpx rigid accent border on selected strip, subtle 1 lpx border on unselected strips.
    if (m.selected)
        dl.stroke(r, p.accent, style.focusOutlineWidth, rad);
    else
        dl.stroke(r, p.border, 1.0f, rad);
}
} // namespace gui
