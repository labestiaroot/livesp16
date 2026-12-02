#include "gui/widgets/ContextBar.h"

#include "gui/core/Layout.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/TrackTile.h"

#include <cstdio>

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

std::uint32_t itemFill(const tk::Palette& p, bool selected, bool pressed)
{
    return pressed ? p.surface3 : (selected ? p.accentWeak : p.surface2);
}

void selectedBar(DrawList& dl, const tk::Palette& p, const RectF& r)
{
    dl.fill({r.x + tk::space[4], r.y, r.w - 2 * tk::space[4], 3}, p.accent, 1); // 2–3 lpx accent top bar
}

void splitItem(DrawList& dl, const tk::Palette& p, const TextMeasure& m, const RectF& r, std::string_view capA,
               std::string_view valA, std::string_view capB, std::string_view valB, bool selected, bool dim,
               int pressedHalf)
{
    dl.fill(r, itemFill(p, selected, pressedHalf >= 0), tk::radiusM);
    if (selected)
        selectedBar(dl, p, r);
    draw::vline(dl, r.x + r.w / 2, r.y + 12, r.y + 60, p.borderStrong);
    const auto cap = dim ? p.text3 : p.text2, val = dim ? p.text3 : p.text1;
    for (int i = 0; i < 2; ++i)
    {
        const float cx = r.x + r.w / 4 + r.w / 2 * static_cast<float>(i);
        const auto v = i == 0 ? valA : valB;
        dl.text(cx, L::captionY, Align::Centre, TextStyleId::Label, cap, i == 0 ? capA : capB);
        dl.text(cx, L::valueY, Align::Centre, fitStyle(m, {TextStyleId::ValueL, TextStyleId::Value}, v, r.w / 2 - 12),
                val, v);
    }
}

// A label badge (surface-3, radius 4, 26 tall) right-aligned to `right`; returns its left edge.
float badgeLeft(DrawList& dl, const tk::Palette& p, const TextMeasure& m, float right, float y, std::string_view text,
                std::uint32_t ink, bool glyph)
{
    const float w = glyph ? 28.0f : (m ? m(TextStyleId::Label, text) : 9.0f * static_cast<float>(text.size())) + 16;
    const float x = right - w;
    dl.fill({x, y, w, 26}, p.surface3, tk::radiusXs);
    dl.text(x + w / 2, y + 13, Align::Centre, TextStyleId::Label, ink, text);
    return x;
}
// A ‹ or › step button of the PRESET card (surface-3, a 2.5 lpx chevron).
void stepButton(DrawList& dl, const tk::Palette& p, const RectF& r, bool next, bool pressed)
{
    dl.fill(r, pressed ? p.surface1 : p.surface3, tk::radiusS);
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2, d = next ? 1.0f : -1.0f;
    glyph::line(dl, cx - 4 * d, cy - 9, cx + 5 * d, cy, 3, p.text1);
    glyph::line(dl, cx + 5 * d, cy, cx - 4 * d, cy + 9, 3, p.text1);
}

void presetCard(DrawList& dl, const tk::Palette& p, const TextMeasure& m, const ContextBarModel& c)
{
    const auto& r = L::slotE;
    const bool trackChip = c.presetChip.empty();
    const auto colour = trackChip ? theme::trackColour(c.track) : p.borderStrong;
    dl.fill(r, c.pressed == ContextBar::PresetCard ? p.surface3 : p.surface2, tk::radiusM);
    dl.stroke(r, colour, tk::borderTrackFrame, tk::radiusM);
    // The chip 40 × 40 at x + 16: the track's, or the bus's (neutral).
    dl.fill({r.x + 16, r.y + 16, 40, 40}, trackChip ? colour : p.surface3, tk::radiusXs);
    char number[8];
    std::snprintf(number, sizeof number, "%d", c.track);
    if (trackChip)
        dl.text(r.x + 36, r.y + 37, Align::Centre, TextStyleId::Title, p.onAccent, number);
    else
        dl.text(r.x + 36, r.y + 37, Align::Centre, TextStyleId::Caption, p.text1, c.presetChip);
    const auto prev = ContextBar::presetPrevRect(), next = ContextBar::presetNextRect();
    stepButton(dl, p, prev, false, c.pressed == ContextBar::PresetPrev);
    stepButton(dl, p, next, true, c.pressed == ContextBar::PresetNext);
    const float x = r.x + 72, right = prev.x - 12;
    float captionRight = right;
    if (! c.presetOrigin.empty() && ! c.presetNone)
        captionRight = badgeLeft(dl, p, m, right, r.y + 8, c.presetOrigin, p.text2, false) - 8;
    // The caption stops before the badge: a long one drops its "PRESET · " (the target alone, "SH-1 TEMPLATE"), then
    // is cut in the middle, in the smaller style.
    std::string_view caption = c.presetCaption;
    const float captionW = captionRight - x;
    if (m && m(TextStyleId::Caption, caption) > captionW)
        if (const auto dot = caption.find("\xC2\xB7 "); dot != std::string_view::npos)
            caption.remove_prefix(dot + 3);
    const auto captionStyle = fitStyle(m, {TextStyleId::Label, TextStyleId::Caption}, caption, captionW);
    char captionBuf[160];
    dl.text(x, r.y + 21, Align::Left, captionStyle, p.text2,
            TrackTile::middleTruncate(caption, captionW, captionStyle, m, captionBuf, sizeof captionBuf));
    // The name, with the modified mark after it in warn.
    const float starW = c.presetModified ? 20.0f : 0.0f;
    char buf[160];
    const auto name =
        TrackTile::middleTruncate(c.presetName, right - x - starW, TextStyleId::Title, m, buf, sizeof buf);
    dl.text(x, r.y + 50, Align::Left, TextStyleId::Title, c.presetNone ? p.text3 : p.text1, name);
    if (c.presetModified)
    {
        const float w = m ? m(TextStyleId::Title, name) : 12.0f * static_cast<float>(name.size());
        dl.text(x + w + 5, r.y + 50, Align::Left, TextStyleId::Title, p.warn, "*");
    }
}
} // namespace

RectF ContextBar::presetNextRect() noexcept
{
    return {L::slotE.x + L::slotE.w - 8 - 48, L::slotE.y + 8, 48, 56};
}

RectF ContextBar::presetPrevRect() noexcept
{
    return {L::slotE.x + L::slotE.w - 8 - 48 - 8 - 48, L::slotE.y + 8, 48, 56};
}

RectF ContextBar::bounds() const noexcept
{
    return L::contextBar;
}

void ContextBar::build(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const auto& m = model_;
    dl.fill(L::contextBar, p.surface1);
    draw::hline(dl, 0, L::canvasW, L::contextY + L::contextH, p.border);

    // Slot A: PROJECT (document icon) or BACK (↩ arrow).
    dl.fill(L::slotA, m.pressed == SlotA ? p.surface3 : p.surface2, tk::radiusM);
    if (m.back)
        glyph::draw(dl, glyph::Kind::Back, L::slotA.x + 38, L::slotA.y + 16, tk::sizeIcon, p.text1);
    else
        glyph::draw(dl, glyph::Kind::Project, L::slotA.x + 40, L::slotA.y + 22, tk::sizeIcon, p.text1);

    splitItem(dl, p, ctx.measure, L::slotB, "BPM", m.bpm, "QUANTIZE", m.quantize, false, false,
              m.pressed == Bpm || m.pressed == Quantize ? 0 : -1);
    splitItem(dl, p, ctx.measure, L::slotC, "SCENE", m.scene, "PATTERN", m.pattern, m.sceneSelected, m.sceneDimmed,
              m.pressed == Scene || m.pressed == Pattern ? 0 : -1);
    const float readoutW = L::slotD.x + L::slotD.w - L::readoutX;
    dl.text(L::readoutX, L::captionY, Align::Left,
            fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, "BAR:BEAT:STEP", readoutW), p.text2,
            "BAR:BEAT:STEP");
    dl.text(L::readoutX, L::valueY, Align::Left,
            fitStyle(ctx.measure, {TextStyleId::ValueL, TextStyleId::Value, TextStyleId::ValueS}, m.position, readoutW),
            m.playing ? p.play : p.text1, m.position);

    if (m.preset)
    {
        presetCard(dl, p, ctx.measure, m);
        return;
    }
    switch (m.kind)
    {
    case ContextBarKind::Menu:
    {
        static constexpr std::string_view captions[] = {"TRACKS", "MIXER", "ARRANGER", "UTILITY"};
        static constexpr glyph::Kind icons[] = {glyph::Kind::Tracks, glyph::Kind::Mixer, glyph::Kind::Arranger,
                                                glyph::Kind::Utility};
        for (int i = 0; i < 4; ++i)
        {
            const auto r = L::menuButton(i);
            const bool sel = m.menuSelected == i;
            dl.fill(r, itemFill(p, sel, m.pressed == Menu0 + i), tk::radiusM);
            if (sel)
                selectedBar(dl, p, r);
            glyph::draw(dl, icons[i], r.x + 40, r.y + 12, tk::sizeIcon, sel ? p.accent : p.text1);
            dl.text(r.x + r.w / 2, r.y + 54, Align::Centre,
                    fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, captions[i], r.w - 8),
                    sel ? p.accent : p.text1, captions[i]);
        }
        break;
    }
    case ContextBarKind::TrackContext:
    {
        const auto& r = L::slotE;
        const auto colour = theme::trackColour(m.track);
        dl.fill(r, m.pressed == TrackBox ? p.surface3 : p.surface2, tk::radiusM);
        dl.stroke(r, colour, tk::borderTrackFrame, tk::radiusM);
        // TrackChip 40 × 40 at x + 16.
        dl.fill({r.x + 16, r.y + 16, 40, 40}, colour, tk::radiusXs);
        char number[4];
        std::snprintf(number, sizeof number, "%d", m.track);
        dl.text(r.x + 36, r.y + 37, Align::Centre, TextStyleId::Title, p.onAccent, number);
        float nameX = r.x + 72;
        if (m.missing) // ⚠ before the name (popups-and-feedback.md "Missing-sample warning")
        {
            glyph::draw(dl, glyph::Kind::Caution, nameX, r.y + 28, tk::sizeIconS, p.warn);
            nameX += 24;
        }
        float right = r.x + r.w - 16;
        if (! m.loopGlyph.empty())
            right = badgeLeft(dl, p, ctx.measure, right, r.y + 23, m.loopGlyph, colour, true) - 6;
        if (! m.stretchBadge.empty())
            right = badgeLeft(dl, p, ctx.measure, right, r.y + 23, m.stretchBadge, p.text2, false) - 6;
        if (! m.typeBadge.empty())
            right = badgeLeft(dl, p, ctx.measure, right, r.y + 23, m.typeBadge, p.text2, false) - 6;
        char buf[96];
        const auto name =
            TrackTile::middleTruncate(m.trackName.empty() ? std::string_view("No sample") : m.trackName,
                                      right - 8 - nameX, TextStyleId::Title, ctx.measure, buf, sizeof buf);
        dl.text(nameX, r.y + 36, Align::Left, TextStyleId::Title, m.trackName.empty() ? p.text3 : p.text1, name);
        break;
    }
    case ContextBarKind::TrackTypeBypass:
    {
        const auto& t = L::trackTypeBox;
        dl.fill(t, m.pressed == TrackType ? p.surface3 : p.surface2, tk::radiusM);
        dl.text(t.x + t.w / 2, L::captionY, Align::Centre, TextStyleId::Label, p.text2, "TRACK TYPE");
        dl.text(t.x + t.w / 2, L::valueY, Align::Centre,
                fitStyle(ctx.measure, {TextStyleId::Value, TextStyleId::ValueS}, m.trackType, t.w - 16), p.text1,
                m.trackType);
        // BYPASS: a Toggle-styled item, warn LED bar when active (a bypassed track is a caution state).
        const auto& b = L::bypassBox;
        dl.fill(b, m.pressed == Bypass ? p.surface3 : p.surface2, tk::radiusS);
        dl.fill({b.x + 16, b.y + 8, b.w - 32, 4}, m.bypass ? p.warn : p.borderStrong, 2);
        dl.text(b.x + b.w / 2, b.y + b.h / 2 + 4, Align::Centre, TextStyleId::Label, p.text1, "BYPASS");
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
        return x < L::slotB.x + L::slotB.w / 2 ? Bpm : Quantize;
    if (in(L::slotC, x, y))
        return x < L::slotC.x + L::slotC.w / 2 ? Scene : Pattern;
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
        for (int i = 0; i < 4; ++i)
            if (in(L::menuButton(i), x, y))
                return static_cast<Item>(Menu0 + i);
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
