#include "gui/widgets/TrackTile.h"

#include "gui/core/UiState.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace gui
{
namespace
{
namespace tk = ::gui::tokens;

float textW(const UiContext& ctx, TextStyleId s, std::string_view t)
{
    return ctx.measure ? ctx.measure(s, t) : 8.0f * static_cast<float>(t.size());
}

// A header badge 28 tall at y + 12, its text in Label (Caption when Label overflows); w = 0 sizes it to the text + 16.
// Returns the next x.
float badge(DrawList& dl, const UiContext& ctx, float x, float y, std::string_view text, std::uint32_t fill,
            std::uint32_t ink, float w)
{
    const auto style = w > 0 ? fitStyle(ctx.measure, {TextStyleId::Label, TextStyleId::Caption}, text, w - 8)
                             : TextStyleId::Label;
    if (w <= 0)
        w = textW(ctx, style, text) + 16;
    dl.fill({x, y + 12, w, 28}, fill, tk::radiusXs);
    dl.text(x + w / 2, y + 26, Align::Centre, style, ink, text);
    return x + w + 6;
}
} // namespace

int TrackTile::levelSegments(float db) noexcept
{
    return db <= -48 ? 0 : std::min(kLevelSegments, 1 + static_cast<int>((db + 48.0f) / 5.0f));
}

std::string_view TrackTile::middleTruncate(std::string_view name, float maxW, TextStyleId style,
                                           const TextMeasure& measure, char* out, std::size_t n)
{
    if (! measure || name.size() + 4 > n || measure(style, name) <= maxW)
        return name;
    // Keep head and tail halves, drop characters from the middle until it fits (UTF-8 safe on code point bounds).
    std::size_t keep = name.size();
    while (keep > 2)
    {
        --keep;
        std::size_t head = (keep + 1) / 2, tail = keep - head;
        while (head > 0 && (static_cast<unsigned char>(name[head]) & 0xC0) == 0x80)
            --head;
        std::size_t from = name.size() - tail;
        while (from < name.size() && (static_cast<unsigned char>(name[from]) & 0xC0) == 0x80)
            ++from;
        static constexpr std::string_view kEllipsis = "\xE2\x80\xA6";
        const std::size_t tailLen = name.size() - from;
        std::copy_n(name.data(), head, out);
        std::copy_n(kEllipsis.data(), kEllipsis.size(), out + head);
        std::copy_n(name.data() + from, tailLen, out + head + kEllipsis.size());
        const std::size_t len = head + kEllipsis.size() + tailLen;
        out[len] = '\0';
        const std::string_view v{out, len};
        if (measure(style, v) <= maxW)
            return v;
    }
    if (name.empty())
        return {};
    std::size_t len = 1;
    while (len < name.size() && (static_cast<unsigned char>(name[len]) & 0xC0u) == 0x80u)
        ++len;
    return name.substr(0, len);
}

void TrackTile::draw(DrawList& dl, const UiContext& ctx, RectF b, const TrackTileModel& m)
{
    const auto& p = ctx.palette;
    static const TrackSummary kEmpty{};
    const auto& s = m.summary != nullptr ? *m.summary : kEmpty;
    const int colourIndex = m.colour > 0 ? m.colour : m.track;
    const auto colour = theme::trackColour(colourIndex);
    const bool setting = m.variant == TrackTileModel::Variant::Setting;

    dl.fill(b, s.muted ? theme::withOpacity(p.surface2, 0.4f) : p.surface2, tk::radiusM);
    if (m.flash > 0) // hit: fill flashes to the track colour at 30 % and decays (motion.pad-flash)
        dl.fill(b, theme::withOpacity(colour, 0.3f * std::min(1.0f, m.flash)), tk::radiusM);
    if (s.soloed)
        dl.fill({b.x + 8, b.y, b.w - 16, 2}, p.warn, 1);

    char number[4];
    std::snprintf(number, sizeof number, "%d", m.track);
    dl.fill({b.x + 12, b.y + 12, 36, 28}, s.hasContent ? colour : theme::trackColour(colourIndex, true), tk::radiusXs);
    dl.text(b.x + 30, b.y + 26, Align::Centre, TextStyleId::Label, s.hasContent ? p.onAccent : p.text1, number);

    // The mini level: a vertical bar of 10 segments along the right edge (lit from the bottom), so the header badges
    // and the name keep the tile's width.
    const float meterX = b.x + b.w - 20;
    if (setting)
    {
        const auto ink = s.hasContent ? p.text2 : p.text3;
        float x = badge(dl, ctx, b.x + 54, b.y, m.velBadge, p.surface1, ink, 72);
        x = badge(dl, ctx, x, b.y, m.chokeBadge, p.surface1, ink, 80);
        badge(dl, ctx, x, b.y, m.colourBadge, colour, p.onAccent, 48);
    }
    else if (! s.hasContent)
        badge(dl, ctx, b.x + 54, b.y, "SMPL", p.surface1, p.text3, 0);
    else
    {
        float x = badge(dl, ctx, b.x + 54, b.y, s.typeBadge, p.surface3, p.text1, 0);
        if (s.typeBadge == "SMPL")
        {
            x = badge(dl, ctx, x, b.y, s.stretchBadge, p.surface1, p.text2, 0);
            x = badge(dl, ctx, x, b.y, s.loopGlyph, p.surface1, colour, 32);
        }
        if (s.missing && x + tk::sizeIconS <= meterX - 4) // UID-504
            glyph::draw(dl, glyph::Kind::Caution, x, b.y + 18, tk::sizeIconS, p.warn);
        const int segs = levelSegments(m.levelDb);
        constexpr float segGap = 2;
        const float segH = (b.h - 24 - segGap * (kLevelSegments - 1)) / kLevelSegments;
        for (int k = 0; k < kLevelSegments; ++k)
            dl.fill({meterX, b.y + b.h - 12 - segH - (segH + segGap) * static_cast<float>(k), 8, segH},
                    k < segs ? colour : p.surface3, 1);
    }

    if (m.loading >= 0) // UI-410: a 4 lpx accent progress bar instead of the name
    {
        const float w = b.w - 32;
        dl.fill({b.x + 16, b.y + 68, w, 4}, p.surface3, 2);
        dl.fill({b.x + 16, b.y + 68, std::max(4.0f, w * std::min(1.0f, m.loading)), 4}, p.accent, 2);
    }
    else if (s.hasContent && ! s.name.empty())
    {
        // sampling.md "Take ready (unsaved)": an UNSAVED TAKE badge at the right of the name row until it is saved.
        float nameW = (setting ? b.w - 16 : meterX - b.x - 8) - 16;
        if (s.unsavedTake)
        {
            constexpr std::string_view kUnsaved = "UNSAVED TAKE";
            const float w = textW(ctx, TextStyleId::Caption, kUnsaved) + 16;
            badge(dl, ctx, b.x + 16 + nameW - w, b.y + 45, kUnsaved, p.surface1, p.warn, w);
            nameW -= w + 8;
        }
        char buf[96];
        const auto name = middleTruncate(s.name, nameW, TextStyleId::Title, ctx.measure, buf, sizeof buf);
        dl.text(b.x + 16, b.y + 72, Align::Left, TextStyleId::Title, s.missing ? p.text3 : p.text1, name);
    }

    // One thin outline inside the tile (1 device px at x0.625, as on MIXER): the track colour when
    // selected, else the accent when the rotary's focus is on it — no second ring outside the tile.
    if (m.selected || m.focused)
        dl.stroke({b.x + 0.8f, b.y + 0.8f, b.w - 1.6f, b.h - 1.6f}, m.selected ? colour : p.accent, 1.6f, tk::radiusM);
}
} // namespace gui
