#include "gui/widgets/ContextBar.h"

#include "gui/core/Layout.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;

bool in(const RectF& r, float x, float y) noexcept
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

std::uint32_t itemFill(const tk::Palette& p, bool selected, bool pressed) noexcept
{
    return pressed ? p.surface3 : (selected ? p.accentWeak : p.surface2);
}

void drawRigidBox(DrawList& dl, const tk::Palette& p, const ThemeStyle& style, const RectF& r, std::uint32_t fill,
                  bool selected, bool pressed)
{
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    dl.fill(r, fill, rad);
    const std::uint32_t edge = selected ? p.accent : (pressed ? p.borderStrong : p.border);
    const float strokeW = selected ? style.focusOutlineWidth : style.outlineWidth;
    dl.stroke(r, edge, strokeW, rad);
    if (selected)
        dl.fill({r.x, r.y, r.w, std::clamp(style.tabAccentHeight, 2.0f, 3.0f)}, p.accent);
}

// A rigid label badge (surface-3, 24 tall) right-aligned to `right`; returns its left edge.
float badgeLeft(DrawList& dl, const tk::Palette& p, const ThemeStyle& style, const TextMeasure& m, float right, float y,
                std::string_view text, std::uint32_t ink, bool glyph)
{
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    const float w = glyph ? 28.0f : (m ? m(TextStyleId::Label, text) : 9.0f * static_cast<float>(text.size())) + 16;
    const float x = right - w;
    dl.fill({x, y, w, 24}, p.surface3, rad);
    dl.stroke({x, y, w, 24}, p.border, 1.0f, rad);
    dl.text(x + w / 2, y + 12, Align::Centre, TextStyleId::Label, ink, text);
    return x;
}

// A ‹ or › step button of the PRESET card (surface-3, rigid corners, 2.5 lpx chevron).
void stepButton(DrawList& dl, const tk::Palette& p, const ThemeStyle& style, const RectF& r, bool next, bool pressed)
{
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS));
    dl.fill(r, pressed ? p.surface1 : p.surface3, rad);
    dl.stroke(r, p.borderStrong, style.outlineWidth, rad);
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2, d = next ? 1.0f : -1.0f;
    glyph::line(dl, cx - 4 * d, cy - 8, cx + 5 * d, cy, 2.5f, p.text1);
    glyph::line(dl, cx + 5 * d, cy, cx - 4 * d, cy + 8, 2.5f, p.text1);
}

void presetCard(DrawList& dl, const UiContext& ctx, const ContextBarModel& c)
{
    const auto& p = ctx.palette;
    const auto& style = ctx.style;
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    const auto& r = L::slotE;
    const bool trackChip = c.presetChip.empty();
    const auto colour = trackChip ? theme::trackColour(c.track) : p.borderStrong;
    dl.fill(r, c.pressed == ContextBar::PresetCard ? p.surface3 : p.surface2, rad);
    dl.stroke(r, colour, tk::borderTrackFrame, rad);
    // Chip 40 × 40 at x + 12, y + 12 (fits 64 lpx height cleanly).
    dl.fill({r.x + 12, r.y + 12, 40, 40}, trackChip ? colour : p.surface3,
            std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS)));
    char number[8];
    std::snprintf(number, sizeof number, "%d", c.track);
    if (trackChip)
        dl.text(r.x + 32, r.y + 33, Align::Centre, TextStyleId::Title, p.onAccent, number);
    else
        dl.text(r.x + 32, r.y + 33, Align::Centre, TextStyleId::Caption, p.text1, c.presetChip);
    const auto prev = ContextBar::presetPrevRect(), next = ContextBar::presetNextRect();
    stepButton(dl, p, style, prev, false, c.pressed == ContextBar::PresetPrev);
    stepButton(dl, p, style, next, true, c.pressed == ContextBar::PresetNext);
    const float x = r.x + 64, right = prev.x - 12;
    float captionRight = right;
    if (! c.presetOrigin.empty() && ! c.presetNone)
        captionRight = badgeLeft(dl, p, style, ctx.measure, right, r.y + 6, c.presetOrigin, p.text2, false) - 8;
    std::string_view caption = c.presetCaption;
    const float captionW = captionRight - x;
    if (ctx.measure && ctx.measure(TextStyleId::Caption, caption) > captionW)
        if (const auto dot = caption.find("\xC2\xB7 "); dot != std::string_view::npos)
            caption.remove_prefix(dot + 3);
    const auto captionStyle = fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, caption, captionW);
    char captionBuf[160];
    dl.text(x, r.y + 18, Align::Left, captionStyle, p.text2,
            TrackTile::middleTruncate(caption, captionW, captionStyle, ctx.measure, captionBuf, sizeof captionBuf));
    const float starW = c.presetModified ? 20.0f : 0.0f;
    char buf[160];
    const auto name =
        TrackTile::middleTruncate(c.presetName, right - x - starW, TextStyleId::Title, ctx.measure, buf, sizeof buf);
    dl.text(x, r.y + 44, Align::Left, TextStyleId::Title, c.presetNone ? p.text3 : p.text1, name);
    if (c.presetModified)
    {
        const float w = ctx.measure ? ctx.measure(TextStyleId::Title, name) : 12.0f * static_cast<float>(name.size());
        dl.text(x + w + 5, r.y + 44, Align::Left, TextStyleId::Title, p.warn, "*");
    }
}
} // namespace

RectF ContextBar::presetNextRect() noexcept
{
    return {L::slotE.x + L::slotE.w - 8 - 48, L::slotE.y + 6, 48, 52};
}

RectF ContextBar::presetPrevRect() noexcept
{
    return {L::slotE.x + L::slotE.w - 8 - 48 - 8 - 48, L::slotE.y + 6, 48, 52};
}

RectF ContextBar::bounds() const noexcept
{
    return L::contextBar;
}

void ContextBar::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto& style = ctx.style;
    const auto& m = model_;
    const float rad = std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusM));
    dl.fill(L::contextBar, p.surface1);
    dl.fill({0, L::contextY + L::contextH - 1.5f, L::canvasW, 1.5f}, p.borderStrong);

    // Slot A: [PROJECT / ↩ BACK] (x=16, w=80, h=64)
    drawRigidBox(dl, p, style, L::slotA, m.pressed == SlotA ? p.surface3 : p.surface2, false, m.pressed == SlotA);
    if (m.back)
        glyph::draw(dl, glyph::Kind::Back, L::slotA.x + (L::slotA.w - tk::sizeIcon) / 2,
                    L::slotA.y + (L::slotA.h - tk::sizeIcon) / 2 - 4, tk::sizeIcon, p.text1);
    else
        glyph::draw(dl, glyph::Kind::Project, L::slotA.x + (L::slotA.w - tk::sizeIcon) / 2,
                    L::slotA.y + (L::slotA.h - tk::sizeIcon) / 2, tk::sizeIcon, p.text1);

    // Slot B: [BPM] only (x=104, w=136, h=64; QUANTIZE removed from ContextBar per D-03)
    drawRigidBox(dl, p, style, L::slotB, m.pressed == Bpm ? p.surface3 : p.surface2, false, m.pressed == Bpm);
    dl.text(L::slotB.x + L::slotB.w / 2, L::captionY, Align::Centre, TextStyleId::Caption, p.text2, "BPM");
    dl.text(L::slotB.x + L::slotB.w / 2, L::valueY, Align::Centre,
            fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, m.bpm, L::slotB.w - 16), p.text1, m.bpm);

    // Slot D: [BAR:BEAT:STEP] only (x=248, w=208, h=64; SCOPE pill & SCN·PAT removed per D-03)
    drawRigidBox(dl, p, style, L::slotD, m.pressed == Position ? p.surface3 : p.surface2, false, m.pressed == Position);
    dl.text(L::slotD.x + L::slotD.w / 2, L::captionY, Align::Centre, TextStyleId::Caption, p.text2, "BAR:BEAT:STEP");
    dl.text(L::slotD.x + L::slotD.w / 2, L::valueY, Align::Centre,
            fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, m.position, L::slotD.w - 16),
            m.playing ? p.play : p.text1, m.position);

    if (m.preset)
    {
        presetCard(dl, ctx, m);
        return;
    }
    switch (m.kind)
    {
    case ContextBarKind::Menu:
    {
        char busesLabel[32];
        std::snprintf(busesLabel, sizeof busesLabel, "BUSES (%d)", m.activeDevices < 0 ? 0 : m.activeDevices);
        struct MenuBtn
        {
            RectF rect;
            Item item;
            glyph::Kind icon;
            std::string_view text;
            int selectIdx;
        };
        const MenuBtn btns[] = {
            {L::mixerBtn, Mixer, glyph::Kind::Mixer, "MIXER", 0},
            {L::busesBtn, Buses, glyph::Kind::Tracks, busesLabel, 1},
            {L::songBtn, Song, glyph::Kind::Arranger, "SONG", 2},
            {L::utilityBtn, Utility, glyph::Kind::Utility, "UTILITY", 3},
        };
        for (const auto& b : btns)
        {
            const auto& r = b.rect;
            const bool sel = m.menuSelected == b.selectIdx;
            const bool pr = m.pressed == b.item;
            drawRigidBox(dl, p, style, r, itemFill(p, sel, pr), sel, pr);
            glyph::draw(dl, b.icon, r.x + r.w / 2.0f - static_cast<float>(tk::sizeIcon) / 2.0f, r.y + 8, tk::sizeIcon,
                        sel ? p.accent : p.text1);
            dl.text(r.x + r.w / 2, r.y + 48, Align::Centre,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, b.text, r.w - 12),
                    sel ? p.accent : p.text1, b.text);
        }
        // [XY FX] interactive slot (PR-HF4): active highlight when XY FX is running.
        {
            const bool pr = m.pressed == XyFx;
            const bool sel = m.xyFxActive;
            drawRigidBox(dl, p, style, L::xyFxReserved, itemFill(p, sel, pr), sel, pr);
            glyph::draw(dl, glyph::Kind::Mixer, L::xyFxReserved.x + L::xyFxReserved.w / 2.0f - static_cast<float>(tk::sizeIcon) / 2.0f,
                        L::xyFxReserved.y + 8, tk::sizeIcon, sel ? p.accent : p.text1);
            dl.text(L::xyFxReserved.x + L::xyFxReserved.w / 2, L::xyFxReserved.y + 48, Align::Centre,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, "XY FX", L::xyFxReserved.w - 12),
                    sel ? p.accent : p.text1, "XY FX");
        }
        break;
    }
    case ContextBarKind::TrackContext:
    {
        const auto& r = L::slotE;
        const auto colour = theme::trackColour(m.track);
        dl.fill(r, m.pressed == TrackBox ? p.surface3 : p.surface2, rad);
        dl.stroke(r, colour, tk::borderTrackFrame, rad);
        // TrackChip 40 × 40 at x + 12, y + 12.
        dl.fill({r.x + 12, r.y + 12, 40, 40}, colour,
                std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS)));
        char number[8];
        std::snprintf(number, sizeof number, "%d", m.track);
        dl.text(r.x + 32, r.y + 33, Align::Centre, TextStyleId::Title, p.onAccent, number);
        // Rxx·Pyy badge (relocated from global slotD into TrackContext per D-03 / D-05).
        float nameX = r.x + 64;
        if (! m.scene.empty() && ! m.pattern.empty())
        {
            char rp[24];
            std::snprintf(rp, sizeof rp, "R%.*s\xC2\xB7P%.*s", static_cast<int>(m.scene.size()), m.scene.data(),
                          static_cast<int>(m.pattern.size()), m.pattern.data());
            const float bw =
                (ctx.measure ? ctx.measure(TextStyleId::Caption, rp) : 7.5f * static_cast<float>(std::strlen(rp))) + 16;
            const RectF rpRect {nameX, r.y + 18, bw, 28};
            dl.fill(rpRect, p.surface3, std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS)));
            dl.stroke(rpRect, p.borderStrong, 1.0f,
                      std::clamp(style.cornerRadius, 0.0f, static_cast<float>(tk::radiusS)));
            dl.text(rpRect.x + rpRect.w / 2, rpRect.y + 15, Align::Centre, TextStyleId::Caption, p.text1, rp);
            nameX += bw + 12;
        }
        if (m.missing)
        {
            glyph::draw(dl, glyph::Kind::Caution, nameX, r.y + 24, tk::sizeIconS, p.warn);
            nameX += 24;
        }
        float right = r.x + r.w - 12;
        if (! m.loopGlyph.empty())
            right = badgeLeft(dl, p, style, ctx.measure, right, r.y + 20, m.loopGlyph, colour, true) - 6;
        if (! m.stretchBadge.empty())
            right = badgeLeft(dl, p, style, ctx.measure, right, r.y + 20, m.stretchBadge, p.text2, false) - 6;
        if (! m.typeBadge.empty())
            right = badgeLeft(dl, p, style, ctx.measure, right, r.y + 20, m.typeBadge, p.text2, false) - 6;
        char buf[96];
        const auto name =
            TrackTile::middleTruncate(m.trackName.empty() ? std::string_view("No sample") : m.trackName,
                                      std::max(40.0f, right - 8 - nameX), TextStyleId::Title, ctx.measure, buf,
                                      sizeof buf);
        dl.text(nameX, r.y + 33, Align::Left, TextStyleId::Title, m.trackName.empty() ? p.text3 : p.text1, name);
        break;
    }
    case ContextBarKind::TrackTypeBypass:
    {
        const auto& t = L::trackTypeBox;
        drawRigidBox(dl, p, style, t, m.pressed == TrackType ? p.surface3 : p.surface2, false, m.pressed == TrackType);
        dl.text(t.x + t.w / 2, L::captionY, Align::Centre, TextStyleId::Caption, p.text2, "TRACK TYPE");
        dl.text(t.x + t.w / 2, L::valueY, Align::Centre,
                fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, m.trackType, t.w - 16), p.text1,
                m.trackType);
        const auto& b = L::bypassBox;
        drawRigidBox(dl, p, style, b, m.pressed == Bypass ? p.surface3 : p.surface2, false, m.pressed == Bypass);
        if (m.bypass)
            dl.stroke(b, p.warn, style.focusOutlineWidth, rad);
        dl.fill({b.x + 16, b.y + 8, b.w - 32, 4}, m.bypass ? p.warn : p.borderStrong);
        dl.text(b.x + b.w / 2, b.y + b.h / 2 + 6, Align::Centre, TextStyleId::Label, m.bypass ? p.warn : p.text1,
                "BYPASS");
        break;
    }
    case ContextBarKind::None:
        break;
    }
}

ContextBar::Item ContextBar::hit(float x, float y) const noexcept
{
    if (in(L::slotA, x, y))
        return SlotA;
    if (in(L::slotB, x, y))
        return Bpm;
    if (in(L::slotD, x, y))
        return Position;
    if (model_.preset)
    {
        if (in(presetPrevRect(), x, y))
            return PresetPrev;
        if (in(presetNextRect(), x, y))
            return PresetNext;
        return in(L::slotE, x, y) ? PresetCard : None;
    }
    switch (model_.kind)
    {
    case ContextBarKind::Menu:
        if (in(L::mixerBtn, x, y))
            return Mixer;
        if (in(L::busesBtn, x, y))
            return Buses;
        if (in(L::xyFxReserved, x, y))
            return XyFx;
        if (in(L::songBtn, x, y))
            return Song;
        if (in(L::utilityBtn, x, y))
            return Utility;
        break;
    case ContextBarKind::TrackContext:
        if (in(L::slotE, x, y))
            return TrackBox;
        break;
    case ContextBarKind::TrackTypeBypass:
        if (in(L::trackTypeBox, x, y))
            return TrackType;
        if (in(L::bypassBox, x, y))
            return Bypass;
        break;
    case ContextBarKind::None:
        break;
    }
    return None;
}
} // namespace gui
