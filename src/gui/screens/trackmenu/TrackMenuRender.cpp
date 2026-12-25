#include "gui/screens/trackmenu/TrackMenuInternal.h"

#include "gui/core/Marquee.h"
#include "gui/screens/TrackInfo.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace gui::screens::trackmenu_detail
{
namespace
{
void drawVectorPencil(DrawList& dl, float cx, float cy, std::uint32_t colour)
{
    // Diagonal pencil body + tip + underline inside 44x44 tap box (vector lines only).
    glyph::line(dl, cx - 6.0f, cy + 6.0f, cx + 5.0f, cy - 5.0f, 2.0f, colour);
    glyph::line(dl, cx - 8.0f, cy + 8.0f, cx - 5.0f, cy + 7.0f, 2.0f, colour);
    glyph::line(dl, cx + 3.0f, cy - 7.0f, cx + 7.0f, cy - 3.0f, 2.0f, colour);
    glyph::line(dl, cx - 8.0f, cy + 10.0f, cx + 8.0f, cy + 10.0f, 1.5f, colour);
}

void drawFlowArrow(DrawList& dl, float x0, float x1, float cy, std::uint32_t colour)
{
    glyph::line(dl, x0, cy, x1 - 4.0f, cy, 2.0f, colour);
    glyph::line(dl, x1 - 8.0f, cy - 5.0f, x1 - 2.0f, cy, 2.0f, colour);
    glyph::line(dl, x1 - 8.0f, cy + 5.0f, x1 - 2.0f, cy, 2.0f, colour);
}
} // namespace

void TrackPanel::drawBand1(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const auto& st = state();
    const auto& summary = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))];

    // [01] Track chip
    dl.fill(kChipRect, colour, rad);
    chipNum_.format("%02d", t);
    dl.text(kChipRect.x + kChipRect.w * 0.5f, kChipRect.y + kChipRect.h * 0.5f + 1.0f, Align::Centre,
            TextStyleId::Title, p.onAccent, chipNum_.view());

    // Track name + type badge caption
    const std::string_view typeBadge = kTypeBadges[modeIndex(mode_)];
    dl.text(kNameRect.x, kNameRect.y + 12.0f, Align::Left, TextStyleId::Caption, p.text3, typeBadge);
    const std::string_view rawName =
        summary.name.empty() ? std::string_view(mode_ == 0 ? "No sample" : "Track") : summary.name;
    const std::uint32_t nameCol = summary.name.empty() ? p.text3 : p.text1;
    const float maxNameW = kNameRect.w - 4.0f;
    if (st.scrollNames && ! st.reduceMotion && ctx.measure && ctx.measure(TextStyleId::Title, rawName) > maxNameW)
    {
        if (gui::marquee::drawMarqueeText(dl, {kNameRect.x, kNameRect.y + 20.0f, maxNameW, 24.0f}, rawName,
                                          TextStyleId::Title, nameCol, ctx.measure, gui::marquee::toTimeMs(ctx.nowMs),
                                          st.scrollNames, st.reduceMotion))
            hasScrollingText_ = true;
    }
    else
    {
        char truncBuf[36];
        const auto shownName =
            TrackTile::middleTruncate(rawName, maxNameW, TextStyleId::Title, ctx.measure, truncBuf, sizeof truncBuf);
        dl.text(kNameRect.x, kNameRect.y + 32.0f, Align::Left, TextStyleId::Title, nameCol, shownName);
    }

    // Vector pencil rename icon button (44x44)
    dl.fill(kRenameBtn, p.surface2, rad);
    dl.stroke(kRenameBtn, p.borderStrong, 1.0f, rad);
    drawVectorPencil(dl, kRenameBtn.x + kRenameBtn.w * 0.5f, kRenameBtn.y + kRenameBtn.h * 0.5f, p.text1);

    // Rxx·Pyy badge
    const int rack1 = st.activeScene() + 1;
    const int pat1 = summary.activePattern > 0 ? summary.activePattern : st.pattern;
    rackPatText_.format("R%02d\xC2\xB7P%02d", rack1, pat1);
    dl.fill(kRackPatBadge, p.surface2, rad);
    dl.stroke(kRackPatBadge, p.border, 1.0f, rad);
    dl.text(kRackPatBadge.x + kRackPatBadge.w * 0.5f, kRackPatBadge.y + kRackPatBadge.h * 0.5f + 1.0f, Align::Centre,
            TextStyleId::Label, p.text2, rackPatText_.view());

    // MUTE: SOUND / STEPS indicator & toggle
    const bool muteSteps = trackFlag(*host_, "track.muteMode", t);
    dl.fill(kMuteBtn, p.surface2, rad);
    dl.stroke(kMuteBtn, focus_ == kFocusMute ? p.accent : p.borderStrong,
              focus_ == kFocusMute ? ctx.style.focusOutlineWidth : 1.0f, rad);
    dl.text(kMuteBtn.x + 12.0f, kMuteBtn.y + kMuteBtn.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text3,
            "MUTE:");
    dl.text(kMuteBtn.right() - 12.0f, kMuteBtn.y + kMuteBtn.h * 0.5f + 1.0f, Align::Right, TextStyleId::Label,
            muteSteps ? p.accent : p.text1, muteSteps ? "STEPS" : "SOUND");

    // Right Band 1 source actions (no duplicate MOTION REC toggle)
    const auto& lay = layout();
    for (int i = 0; i < lay.actionCount; ++i)
    {
        const auto& act = lay.actions[static_cast<std::size_t>(i)];
        const RectF r = actionRect(i);
        const bool focused = (focus_ == kFocusAct0 + i);
        dl.fill(r, p.surface2, rad);
        if (act.kind == AK::Toggle)
        {
            const bool on = ! act.binds.empty() && trackFlag(*host_, act.binds, t);
            dl.fill({r.x + 12.0f, r.y + 4.0f, r.w - 24.0f, 3.0f}, on ? p.accent : p.borderStrong, tk::radiusXs);
            dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f + 3.0f, Align::Centre, TextStyleId::Label,
                    on ? p.text1 : p.text2, act.label);
        }
        else if (act.kind == AK::Value)
        {
            const auto val = formatActionValue(i, t);
            dl.text(r.x + r.w * 0.5f, r.y + 14.0f, Align::Centre, TextStyleId::Caption, p.text3, act.label);
            dl.text(r.x + r.w * 0.5f, r.y + 32.0f, Align::Centre, TextStyleId::Label, p.text1, val);
        }
        else
        {
            dl.text(r.x + r.w * 0.5f, r.y + r.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Label, p.text1, act.label);
        }
        dl.stroke(r, focused ? p.accent : p.borderStrong, focused ? ctx.style.focusOutlineWidth : 1.0f, rad);
    }
}

std::string_view TrackPanel::formatActionValue(int idx, int t) const
{
    const auto& act = layout().actions[static_cast<std::size_t>(idx)];
    auto& buf = actVal_[static_cast<std::size_t>(idx & 3)];
    if (act.opens == "midi.bankSelect")
    {
        const int msb = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "midi.bankMsb", t))), 0, 127);
        const int lsb = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "midi.bankLsb", t))), 0, 127);
        buf.format("M%03d L%03d", msb, lsb);
        return buf.view();
    }
    if (act.opens == "midi.progChange")
    {
        const int prog = std::clamp(static_cast<int>(std::lround(trackParam(*host_, "midi.program", t))), 0, 127);
        buf.format("%03d", prog);
        return buf.view();
    }
    if (act.opens == "as1.bankSelect")
    {
        const int lsb = static_cast<int>(std::lround(trackParam(*host_, "midi.bankLsb", t)));
        const int msb = static_cast<int>(std::lround(trackParam(*host_, "midi.bankMsb", t)));
        if (msb == 0 && lsb >= 0 && lsb < static_cast<int>(std::size(kAs1Banks)))
            return kAs1Banks[static_cast<std::size_t>(lsb)];
        return "---";
    }
    if (act.opens == "as1.progChange")
    {
        const int prog = static_cast<int>(std::lround(trackParam(*host_, "midi.program", t)));
        if (prog >= 0 && prog < kAs1Programs)
        {
            buf.format("P%02d", prog + 1);
            return buf.view();
        }
        return "---";
    }
    if (act.opens == popups::kSourcePopup)
    {
        const int code = static_cast<int>(std::lround(trackParam(*host_, "track.input", t)));
        char tmp[24];
        popups::sourceShort(code, tmp, sizeof tmp, popups::SourceUse::Thru);
        buf.set(tmp);
        return buf.view();
    }
    return "---";
}

void TrackPanel::drawBand2(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
{
    const auto& p = ctx.palette;
    const auto& lay = layout();
    const auto lockMask = lockedCards();
    const float arrowCy = kCardY + kCardH * 0.5f;

    for (int i = 0; i < lay.cardCount; ++i)
    {
        drawSignalCard(dl, ctx, i, t, colour, ((lockMask >> i) & 1u) != 0);
        if (i + 1 < lay.cardCount)
        {
            const auto a = cardRect(i);
            const auto b = cardRect(i + 1);
            drawFlowArrow(dl, a.right() + 4.0f, b.x - 4.0f, arrowCy, p.borderStrong);
        }
    }
    if (lay.hasDeviceChain)
    {
        const auto lastCard = cardRect(lay.cardCount - 1);
        drawFlowArrow(dl, lastCard.right() + 4.0f, kDeviceChainBox.x - 4.0f, arrowCy, p.accent);
        drawDeviceChain(dl, ctx);
    }
}

void TrackPanel::drawBand3(DrawList& dl, const UiContext& ctx, int t, std::uint32_t colour) const
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    const auto& lay = layout();
    const auto& st = state();

    // Left block: SEQUENCE · Pxx (16 square step LEDs grouped 4+4+4+4 + passive BAR x/y)
    dl.fill(kSeqBlock, lay.hasSequence ? p.surface2 : p.surface1, rad);
    const bool seqFocus = (focus_ == kFocusSeq);
    dl.stroke(kSeqBlock, seqFocus ? p.accent : p.borderStrong, seqFocus ? ctx.style.focusOutlineWidth : 1.0f, rad);

    const auto& summary = st.tracks[static_cast<std::size_t>((t - 1) & (base::kTracks - 1))];
    const int pat1 = summary.activePattern > 0 ? summary.activePattern : st.pattern;
    const int bars = sequenceBarCount();
    const int bar0 = effectiveBar0();
    seqHeader_.format("SEQUENCE \xC2\xB7 P%02d", pat1);
    dl.text(kSeqBlock.x + 16.0f, kSeqBlock.y + 22.0f, Align::Left, TextStyleId::Label,
            lay.hasSequence ? p.text1 : p.text3, seqHeader_.view());

    barReadout_.format("BAR %d/%d%s", bar0 + 1, bars, st.sequenceFollow ? " \xC2\xB7 FOLLOW" : "");
    dl.text(kSeqBlock.right() - 16.0f, kSeqBlock.y + 22.0f, Align::Right, TextStyleId::Caption,
            st.sequenceFollow ? p.accent : p.text2, barReadout_.view());

    const auto* sv = host_->viewAs<SequenceView>("sequence");
    const int patLen = sv != nullptr ? std::clamp(sv->length, 1, base::kStepsPerPattern) : kStepsPerBar;
    const int playStep1 = (sv != nullptr && st.playing) ? sv->playStep : 0;

    for (int k = 0; k < kStepsPerBar; ++k)
    {
        const RectF sr = seqStepRect(k);
        const int absStep = bar0 * kStepsPerBar + k;
        const bool beyond = absStep >= patLen;
        StepCellView cell{};
        if (sv != nullptr && ! beyond && absStep < base::kStepsPerPattern)
            cell = sv->cells[static_cast<std::size_t>(absStep)];

        if (! lay.hasSequence || beyond)
        {
            dl.fill(sr, p.surface1, rad);
            dl.stroke(sr, p.border, 1.0f, rad);
            continue;
        }

        const std::uint32_t stepCol = cell.locked ? (0xFF000000u | theme::lockedTint(colour)) : colour;
        if (cell.kind == StepKind::Full)
        {
            dl.fill(sr, stepCol, rad);
        }
        else if (cell.kind == StepKind::Half)
        {
            dl.fill(sr, p.surface1, rad);
            dl.fill({sr.x, sr.y + sr.h * 0.5f, sr.w, sr.h * 0.5f}, stepCol, rad);
        }
        else if (cell.kind == StepKind::Param)
        {
            dl.fill(sr, p.surface1, rad);
            dl.stroke(sr, p.mod, 2.0f, rad);
            dl.fill({sr.x + sr.w * 0.5f - 4.0f, sr.y + sr.h * 0.5f - 4.0f, 8.0f, 8.0f}, p.mod, tk::radiusXs);
        }
        else
        {
            dl.fill(sr, (k % 4 == 0) ? p.surface3 : p.surface1, rad);
            dl.stroke(sr, p.border, 1.0f, rad);
        }

        if (playStep1 == absStep + 1)
            dl.stroke(sr, p.playhead, 2.0f, rad);
    }

    // Right block: MOTION (compact: ● REC + N PARAMS + [EDIT])
    dl.fill(kMotionBlock, lay.hasSequence ? p.surface2 : p.surface1, rad);
    const bool motFocus = (focus_ == kFocusMotion);
    dl.stroke(kMotionBlock, motFocus ? p.accent : p.borderStrong, motFocus ? ctx.style.focusOutlineWidth : 1.0f, rad);

    dl.text(kMotionBlock.x + 16.0f, kMotionBlock.y + 22.0f, Align::Left, TextStyleId::Label,
            lay.hasSequence ? p.text1 : p.text3, "MOTION");

    const auto* mv = host_->viewAs<MotionView>("motion");
    const int laneCount = mv != nullptr ? static_cast<int>(std::popcount(mv->lanes)) : 0;
    motionCount_.format("%d PARAM%s", laneCount, laneCount == 1 ? "" : "S");
    dl.text(kMotionBlock.right() - 16.0f, kMotionBlock.y + 22.0f, Align::Right, TextStyleId::Caption,
            laneCount > 0 ? p.mod : p.text3, motionCount_.view());

    // ● REC toggle
    const bool recOn = lay.hasSequence && trackFlag(*host_, "track.motionRec", t);
    dl.fill(kMotionRecBtn, recOn ? theme::withOpacity(p.rec, 0.22f) : p.surface1, rad);
    dl.stroke(kMotionRecBtn, recOn ? p.rec : p.borderStrong, recOn ? 2.0f : 1.0f, rad);
    dl.fill({kMotionRecBtn.x + 20.0f, kMotionRecBtn.y + 15.0f, 10.0f, 10.0f},
            recOn ? p.rec : (lay.hasSequence ? p.text3 : p.border), tk::radiusS);
    dl.text(kMotionRecBtn.x + 40.0f, kMotionRecBtn.y + kMotionRecBtn.h * 0.5f + 1.0f, Align::Left, TextStyleId::Label,
            recOn ? p.rec : (lay.hasSequence ? p.text1 : p.text3), "REC");

    // [EDIT] button -> opens track.motion
    dl.fill(kMotionEditBtn, lay.hasSequence ? p.surface3 : p.surface1, rad);
    dl.stroke(kMotionEditBtn, lay.hasSequence ? p.borderStrong : p.border, 1.0f, rad);
    dl.text(kMotionEditBtn.x + kMotionEditBtn.w * 0.5f, kMotionEditBtn.y + kMotionEditBtn.h * 0.5f + 1.0f,
            Align::Centre, TextStyleId::Label, lay.hasSequence ? p.text1 : p.text3, "EDIT \xE2\x80\xBA");
}
} // namespace gui::screens::trackmenu_detail
