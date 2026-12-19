#include "gui/screens/trackmenu/TrackMenuInternal.h"

#include "gui/popups/PluginSelectView.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ModuleCard.h"
#include "gui/widgets/TrackTile.h"
#include "gui/widgets/WaveformEditor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace gui::screens::trackmenu_detail
{
void TrackPanel::drawSignalCard(DrawList& dl, const UiContext& ctx, int idx, int t, std::uint32_t colour,
                                bool locked) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const auto& cd = layout().cards[static_cast<std::size_t>(idx)];
    const RectF r = cardRect(idx);
    const bool focused = (focus_ == kFocusCard0 + idx);
    const bool bypassed = cardBypassed(idx);
    const bool bypassable = ! bypassParamOfCard(idx).empty();

    dl.fill(r, p.surface2, rad);
    // Header strip inside card
    dl.fill({r.x, r.y, r.w, 36.0f}, p.surface3, rad);
    draw::hline(dl, r.x, r.right(), r.y + 36.0f, p.border);
    dl.text(r.x + 12.0f, r.y + 19.0f, Align::Left, TextStyleId::Label, bypassed ? p.text3 : p.text1, cd.title);

    if (locked)
        dl.fill({r.right() - 12.0f, r.y + 12.0f, 8.0f, 8.0f}, p.mod, tk::radiusXs);

    const RectF body{r.x + 12.0f, r.y + 48.0f, r.w - 24.0f, r.h - 88.0f};
    dl.fill(body, p.surface1, rad);
    dl.stroke(body, p.border, 1.0f, rad);

    const std::uint32_t ink = bypassed ? theme::withOpacity(colour, 0.35f) : colour;
    if (cd.id == "playback")
    {
        const auto sv = sampleOf(*host_, t);
        if (! sv.empty() && sv.overview != nullptr && sv.frames > 0)
        {
            const int cols = std::max(8, static_cast<int>((body.w - 16.0f) / 3.0f));
            WaveformEditor::drawColumns(dl, *sv.overview, 0.0, static_cast<double>(sv.frames), cols, body.x + 8.0f,
                                        3.0f, 2.0f, body.y + body.h * 0.5f, body.h * 0.38f, 0, sv.frames, ink);
            draw::hline(dl, body.x + 4.0f, body.right() - 4.0f, body.y + body.h * 0.5f, p.border);
        }
        else
        {
            dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f, Align::Centre, TextStyleId::Caption, p.text3,
                    "NO SAMPLE");
        }
        const bool loopOn = trackFlag(*host_, "playback.loop", t);
        const bool revOn = trackFlag(*host_, "playback.reverse", t);
        dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2,
                loopOn ? "LOOP" : "1-SHOT");
        if (revOn)
            dl.text(r.right() - 12.0f, r.bottom() - 18.0f, Align::Right, TextStyleId::Caption, p.accent, "REV");
    }
    else if (cd.id == "ampEnvelope")
    {
        EnvelopeEditor::drawThumb(dl, ctx, {body.x + 8.0f, body.y + 12.0f, body.w - 16.0f, body.h - 24.0f},
                                  envelopeModel(t, ink));
        const int a = static_cast<int>(std::lround(trackParam(*host_, "env.attack", t)));
        const int rVal = static_cast<int>(std::lround(trackParam(*host_, "env.release", t, 64)));
        cardFoot_[1].format("A:%d  R:%d", a, rVal);
        dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2, cardFoot_[1].view());
    }
    else if (cd.id == "lfo")
    {
        const float cy = body.y + body.h * 0.5f;
        draw::hline(dl, body.x + 8.0f, body.right() - 8.0f, cy, p.border);
        const int pts = 48;
        const float amp = body.h * 0.30f;
        const float w = body.w - 16.0f;
        for (int k = 0; k < pts; ++k)
        {
            const float x0 = body.x + 8.0f + w * static_cast<float>(k) / static_cast<float>(pts);
            const float x1 = body.x + 8.0f + w * static_cast<float>(k + 1) / static_cast<float>(pts);
            const float y0 = cy - amp * std::sin(static_cast<float>(k) * 4.0f * 3.14159265f / static_cast<float>(pts));
            const float y1 =
                cy - amp * std::sin(static_cast<float>(k + 1) * 4.0f * 3.14159265f / static_cast<float>(pts));
            glyph::line(dl, x0, y0, x1, y1, 2.0f, ink);
        }
        const int depth = static_cast<int>(std::lround(trackParam(*host_, "lfo.depth", t)));
        cardFoot_[2].format("DEPTH %d", depth);
        dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2, cardFoot_[2].view());
    }
    else if (cd.id == "note")
    {
        // Clean rigid mini piano keyboard inside wide MIDI NOTE card
        constexpr int kKeys = 14;
        const float kw = (body.w - 24.0f) / static_cast<float>(kKeys);
        const float kx0 = body.x + 12.0f;
        const float ky = body.y + 24.0f;
        const float kh = body.h - 48.0f;
        for (int k = 0; k < kKeys; ++k)
        {
            const RectF key{kx0 + kw * static_cast<float>(k), ky, kw - 2.0f, kh};
            dl.fill(key, k == 0 ? ink : p.surface3, tk::radiusXs);
            dl.stroke(key, p.border, 1.0f, tk::radiusXs);
        }
        constexpr bool kHasBlackAfter[7] = {true, true, false, true, true, true, false};
        for (int k = 0; k < kKeys - 1; ++k)
        {
            if (! kHasBlackAfter[k % 7])
                continue;
            dl.fill({kx0 + kw * (static_cast<float>(k) + 0.65f), ky, kw * 0.65f, kh * 0.58f}, p.bg, tk::radiusXs);
        }
        dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2,
                "4-VOICE POLYPHONIC NOTE");
    }
    else if (cd.id == "cc1" || cd.id == "cc2")
    {
        const int page = cd.port;
        cardFoot_[page & 3].format("CC PAGE %d", page);
        dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f - 10.0f, Align::Centre, TextStyleId::Value, ink,
                page == 1 ? "CC 1-6" : "CC 7-12");
        dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f + 16.0f, Align::Centre, TextStyleId::Caption, p.text3,
                "MODAL 1:1");
        dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2, "6 CC CONTROLLERS");
    }
    else if (cd.id == "thruSource")
    {
        const int code = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
        char chBuf[24];
        popups::sourceShort(code, chBuf, sizeof chBuf, popups::SourceUse::Thru);
        cardFoot_[0].set(chBuf);
        dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f - 8.0f, Align::Centre, TextStyleId::Title, p.text1,
                cardFoot_[0].view());
        dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f + 18.0f, Align::Centre, TextStyleId::Caption, p.text3,
                "EXTERNAL INPUT MONITOR");
        dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2, "TAP TO SELECT INPUT");
    }
    else if (cd.id == "plugin")
    {
        const auto* pv = host_->viewAs<popups::PluginSelectView>("plugin.select");
        const std::string_view pname =
            (pv != nullptr && ! pv->currentName.empty()) ? std::string_view(pv->currentName) : "NONE";
        char tBuf[36];
        const auto shown =
            TrackTile::middleTruncate(pname, body.w - 24.0f, TextStyleId::Title, ctx.measure, tBuf, sizeof tBuf);
        dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f - 8.0f, Align::Centre, TextStyleId::Title,
                pv != nullptr && ! pv->currentName.empty() ? p.text1 : p.text3, shown);
        dl.text(body.x + body.w * 0.5f, body.y + body.h * 0.5f + 18.0f, Align::Centre, TextStyleId::Caption, p.text3,
                "CLAP INSTRUMENT");
        dl.text(r.x + 12.0f, r.bottom() - 18.0f, Align::Left, TextStyleId::Caption, p.text2,
                hasPluginLoaded() ? "TAP TO OPEN UI" : "TAP TO LOAD PLUGIN");
    }

    if (bypassed)
    {
        const RectF bypBadge{r.right() - 72.0f, r.y + 6.0f, 64.0f, 24.0f};
        dl.fill(bypBadge, p.surface1, rad);
        dl.stroke(bypBadge, p.warn, 1.0f, rad);
        dl.text(bypBadge.x + bypBadge.w * 0.5f, bypBadge.y + bypBadge.h * 0.5f + 1.0f, Align::Centre,
                TextStyleId::Caption, p.warn, "BYPASS");
    }

    if (state().bypassMode && bypassable)
        ModuleCard::dashedRect(dl, r, p.warn);
    else
        dl.stroke(r, focused ? p.accent : p.borderStrong, focused ? ctx.style.focusOutlineWidth : 1.0f, rad);

    if (focused)
        ModuleCard::cornerTriangle(dl, r, p.accent);
}

void TrackPanel::drawDeviceChain(DrawList& dl, const UiContext& ctx) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const bool focused = (focus_ == kFocusChain);

    dl.fill(kDeviceChainBox, p.surface2, rad);
    dl.fill({kDeviceChainBox.x, kDeviceChainBox.y, kDeviceChainBox.w, 40.0f}, p.surface3, rad);
    draw::hline(dl, kDeviceChainBox.x, kDeviceChainBox.right(), kDeviceChainBox.y + 40.0f, p.border);

    // Resolve device.chain once per frame instead of 12 times across count + draw loops.
    const auto* dc = host_->viewAs<DeviceChainView>("device.chain");
    const DeviceMatrixView* mv = nullptr;
    const FxSlotsView* fxs = nullptr;
    bool mvResolved = false;
    bool fxsResolved = false;
    std::array<SlotInfo, kMaxSlots> slots{};
    int activeCount = 0;
    for (int u = 0; u < kMaxSlots; ++u)
    {
        slots[static_cast<std::size_t>(u)] = readDeviceSlotFrom(u, dc, mv, mvResolved, fxs, fxsResolved);
        if (slots[static_cast<std::size_t>(u)].occupied && ! slots[static_cast<std::size_t>(u)].bypass)
            ++activeCount;
    }
    chainHeader_.format("DEVICE CHAIN  (%d/6)", activeCount);
    dl.text(kDeviceChainBox.x + 12.0f, kDeviceChainBox.y + 20.0f, Align::Left, TextStyleId::Label, p.text1,
            chainHeader_.view());

    dl.fill(kMatrixLinkBtn, p.surface2, rad);
    dl.stroke(kMatrixLinkBtn, p.borderStrong, 1.0f, rad);
    dl.text(kMatrixLinkBtn.x + kMatrixLinkBtn.w * 0.5f, kMatrixLinkBtn.y + kMatrixLinkBtn.h * 0.5f + 1.0f,
            Align::Centre, TextStyleId::Caption, p.accent, "BUSES MATRIX \xE2\x80\xBA");

    for (int u = 0; u < kMaxSlots; ++u)
    {
        const RectF sr = fxSlotRect(u);
        const auto& sl = slots[static_cast<std::size_t>(u)];
        dl.fill(sr, sl.occupied ? p.surface1 : p.bg, rad);
        dl.stroke(sr, sl.occupied ? (sl.bypass ? p.warn : p.borderStrong) : p.border, 1.0f, rad);

        char idxBuf[8];
        std::snprintf(idxBuf, sizeof idxBuf, "FX %d", u + 1);
        dl.text(sr.x + 12.0f, sr.y + 20.0f, Align::Left, TextStyleId::Caption, p.text3, idxBuf);

        if (sl.occupied)
        {
            const RectF byp = fxBypassRect(u);
            dl.fill(byp, sl.bypass ? p.surface2 : p.surface3, rad);
            dl.stroke(byp, sl.bypass ? p.warn : p.accent, 1.0f, rad);
            dl.text(byp.x + byp.w * 0.5f, byp.y + byp.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    sl.bypass ? p.warn : p.accent, sl.bypass ? "BYP" : "ON");

            char nBuf[28];
            const auto shown =
                TrackTile::middleTruncate(sl.name, sr.w - 24.0f, TextStyleId::BodyStrong, ctx.measure, nBuf,
                                          sizeof nBuf);
            dl.text(sr.x + 12.0f, sr.y + 68.0f, Align::Left, TextStyleId::BodyStrong, sl.bypass ? p.text3 : p.text1,
                    shown);
            dl.text(sr.x + 12.0f, sr.bottom() - 16.0f, Align::Left, TextStyleId::Caption, p.text3, "TAP TO EDIT");
        }
        else
        {
            dl.text(sr.x + sr.w * 0.5f, sr.y + sr.h * 0.5f + 6.0f, Align::Centre, TextStyleId::Label, p.text3,
                    "+ ADD FX");
        }
    }

    dl.stroke(kDeviceChainBox, focused ? p.accent : p.borderStrong, focused ? ctx.style.focusOutlineWidth : 1.0f, rad);
    if (focused)
        ModuleCard::cornerTriangle(dl, kDeviceChainBox, p.accent);
}
} // namespace gui::screens::trackmenu_detail
