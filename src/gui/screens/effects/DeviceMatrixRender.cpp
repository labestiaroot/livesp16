#include "DeviceMatrixInternal.h"

namespace gui::screens
{
namespace device_matrix_detail
{

void DeviceMatrixBody::drawSlotCell(DrawList& dl, const UiContext& ctx, const RectF& cell, const DeviceMatrixSlot& slot, bool targeted, float badgeW, bool compact) const {
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        if (! slot.available)
        {
            dl.fill(cell, p.surface1, rad);
            dl.stroke(cell, p.border, 1.0f, rad);
            dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    p.text3, "\xE2\x80\x94");
            return;
        }
        if (! slot.occupied)
        {
            dl.fill(cell, p.surface1, rad);
            dl.stroke(cell, targeted ? p.accent : p.border, targeted ? ctx.style.focusOutlineWidth : 1.0f, rad);
            dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    targeted ? p.text1 : p.text3, "+");
            return;
        }

        dl.fill(cell, p.surface2, rad);
        dl.stroke(cell, targeted ? p.accent : p.borderStrong, targeted ? ctx.style.focusOutlineWidth : 1.0f, rad);

        const RectF byp = slotBypassRect(cell, badgeW);
        const std::string_view raw = slot.name.view().empty() ? slot.effect.view() : slot.name.view();
        const float nameX = cell.x + 8.0f;
        const float maxW = std::max(24.0f, (byp.x - 4.0f) - nameX);
        char buf[32];
        const TextStyleId styleId = compact ? TextStyleId::Caption : TextStyleId::Label;
        const auto shown = TrackTile::middleTruncate(raw, maxW, styleId, ctx.measure, buf, sizeof buf);
        dl.text(nameX, cell.y + cell.h * 0.5f + 1.0f, Align::Left, styleId, slot.bypass ? p.text3 : p.text1, shown);

        dl.fill(byp, slot.bypass ? p.surface1 : p.surface3, rad);
        dl.stroke(byp, slot.bypass ? p.warn : p.accent, 1.0f, rad);
        dl.text(byp.x + byp.w * 0.5f, byp.y + byp.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                slot.bypass ? p.warn : p.accent, slot.bypass ? "BYP" : "ON");
    }

void DeviceMatrixBody::drawRightSlot(DrawList& dl, const UiContext& ctx, const DeviceMatrixView* mv) const {
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        const int tab = activeTab();
        const bool showRackNav = (tab == 0) || (tab == 3 && outputLayer_ == 1);
        if (showRackNav)
        {
            const int r0 = effectiveRack(mv);
            ButtonModel prev;
            prev.label = "<";
            prev.disabled = r0 <= 0;
            Button::draw(dl, ctx, kRackPrevBtn, prev);

            const auto& rk = host_->state().racks[static_cast<std::size_t>(r0)];
            const int colIdx = rk.colour >= 0 ? (rk.colour & (kRacks - 1)) + 1 : (r0 + 1);
            dl.fill(kRackNameBox, p.surface2, rad);
            dl.stroke(kRackNameBox, p.borderStrong, 1.0f, rad);
            dl.fill({kRackNameBox.x, kRackNameBox.y, 4.0f, kRackNameBox.h}, theme::trackColour(colIdx));
            const auto rname = rk.name.view();
            if (! rname.empty())
                rackTitle_.format("R%02d %.*s", r0 + 1, static_cast<int>(rname.size()), rname.data());
            else
                rackTitle_.format("RACK %02d", r0 + 1);
            char truncBuf[32];
            const auto shown = TrackTile::middleTruncate(rackTitle_.view(), kRackNameBox.w - 16.0f, TextStyleId::Label,
                                                         ctx.measure, truncBuf, sizeof truncBuf);
            dl.text(kRackNameBox.x + 12.0f, kRackNameBox.y + kRackNameBox.h * 0.5f + 1.0f, Align::Left,
                    TextStyleId::Label, p.text1, shown);

            ButtonModel next;
            next.label = ">";
            next.disabled = r0 >= kRacks - 1;
            Button::draw(dl, ctx, kRackNextBtn, next);
        }

        const int activeChains = mv != nullptr ? mv->activeChains : 0;
        const int maxChains = mv != nullptr ? mv->maxChains : base::kMaxActiveTrackChains;
        chainsText_.format("CHAINS %d/%d", activeChains, maxChains);
        const bool highBudget = maxChains > 0 && activeChains >= maxChains - 4;
        dl.fill(kChainsBadge, p.surface2, rad);
        dl.stroke(kChainsBadge, highBudget ? p.warn : p.borderStrong, 1.0f, rad);
        dl.text(kChainsBadge.x + kChainsBadge.w * 0.5f, kChainsBadge.y + kChainsBadge.h * 0.5f + 1.0f, Align::Centre,
                TextStyleId::Caption, highBudget ? p.warn : p.text2, chainsText_.view());
    }

void DeviceMatrixBody::drawTracksTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);

        // Column headers (zero dev/debug banners).
        dl.text(kTracksVpX + 8.0f, kTracksHeaderY + 12.0f, Align::Left, TextStyleId::Caption, p.text2, "TRACK");
        for (int u = 0; u < kTrackSlots; ++u)
        {
            char hdr[8];
            std::snprintf(hdr, sizeof hdr, "FX %d", u + 1);
            const float x = kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(u);
            dl.text(x + kTrackSlotW * 0.5f, kTracksHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2, hdr);
        }

        const RectF vp = tracksViewport(body);
        const float scroll = clampedTracksScroll(vp);
        const int selTrack = host_->state().selectedTrack;

        for (int t0 = 0; t0 < kTracks; ++t0)
        {
            const float ry = vp.y + static_cast<float>(t0) * kTrackRowPitch - scroll;
            if (ry < vp.y - 0.5f || ry + kTrackRowH > vp.bottom() + 0.5f)
                continue;

            const int t1 = t0 + 1;
            const bool selected = t1 == selTrack;
            const auto& ts = host_->state().tracks[static_cast<std::size_t>(t0)];
            const std::uint32_t tCol = theme::trackColour(padColour(*host_, t1));
            const RectF lblR {kTracksVpX, ry, kTrackLabelW, kTrackRowH};

            dl.fill(lblR, p.surface2, rad);
            dl.fill({lblR.x, lblR.y, 4.0f, lblR.h}, ts.hasContent ? tCol : theme::trackColour(padColour(*host_, t1), true));
            dl.stroke(lblR, selected ? p.accent : p.border, selected ? ctx.style.focusOutlineWidth : 1.0f, rad);

            char tNum[8];
            std::snprintf(tNum, sizeof tNum, "T%02d", t1);
            dl.text(lblR.x + 12.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Label,
                    selected ? p.accent : p.text1, tNum);

            if (! ts.name.empty())
            {
                char nBuf[28];
                const auto nm = TrackTile::middleTruncate(ts.name, lblR.w - 56.0f, TextStyleId::Caption, ctx.measure,
                                                          nBuf, sizeof nBuf);
                dl.text(lblR.x + 48.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption,
                        ts.hasContent ? p.text2 : p.text3, nm);
            }

            for (int u = 0; u < kTrackSlots; ++u)
            {
                const RectF cell {kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(u), ry, kTrackSlotW, kTrackRowH};
                const DeviceMatrixSlot empty {};
                const DeviceMatrixSlot& s = mv != nullptr ? mv->tracks[static_cast<std::size_t>(t0)][static_cast<std::size_t>(u)] : empty;
                const bool targeted = mv != nullptr && mv->targetScope == DeviceScope::Track && mv->targetBus == t0 &&
                                      mv->targetUnit == u;
                drawSlotCell(dl, ctx, cell, s, targeted, 36.0f, false);
            }
        }

        if (kTrackScrollTotal > vp.h)
        {
            Scrollbar::draw(dl, ctx, {kScrollbarX, vp.y, 4.0f, vp.h},
                            ScrollbarModel {.total = kTrackScrollTotal, .visible = vp.h, .first = scroll, .hover = dragging_});
        }
    }

void DeviceMatrixBody::racksRowMetrics(const RectF& body, float& y0, float& rowH, float& pitch) const noexcept {
        if (body.h >= 540.0f)
        {
            y0 = kRacksHeaderY + kRacksHeaderH + 4.0f; // 200
            rowH = 28.0f;
            pitch = 32.0f; // 16 * 32 = 512 -> ends 712 <= 752
        }
        else
        {
            y0 = kRacksHeaderY + kRacksHeaderH + 4.0f; // 200
            rowH = 24.0f;
            pitch = 28.0f; // 16 * 28 = 448 -> ends 648 <= 656
        }
    }

void DeviceMatrixBody::drawRacksTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);

        dl.text(kRackLabelX + 8.0f, kRacksHeaderY + 10.0f, Align::Left, TextStyleId::Caption, p.text2, "RACK");
        for (int u = 0; u < kRackSlots; ++u)
        {
            char hdr[8];
            std::snprintf(hdr, sizeof hdr, "FX %d", u + 1);
            const float x = kRackSlotX0 + kRackSlotPitch * static_cast<float>(u);
            dl.text(x + kRackSlotW * 0.5f, kRacksHeaderY + 10.0f, Align::Centre, TextStyleId::Caption, p.text2, hdr);
        }

        float y0 = 0.0f, rowH = 0.0f, pitch = 0.0f;
        racksRowMetrics(body, y0, rowH, pitch);
        const int selRack = effectiveRack(mv);

        for (int r0 = 0; r0 < kRacks; ++r0)
        {
            const float ry = y0 + static_cast<float>(r0) * pitch;
            const bool selected = r0 == selRack;
            const auto& rk = host_->state().racks[static_cast<std::size_t>(r0)];
            const int colIdx = rk.colour >= 0 ? (rk.colour & (kRacks - 1)) + 1 : (r0 + 1);
            const RectF lblR {kRackLabelX, ry, kRackLabelW, rowH};

            dl.fill(lblR, p.surface2, rad);
            dl.fill({lblR.x, lblR.y, 4.0f, lblR.h}, theme::trackColour(colIdx));
            dl.stroke(lblR, selected ? p.accent : p.border, selected ? ctx.style.focusOutlineWidth : 1.0f, rad);

            char rNum[8];
            std::snprintf(rNum, sizeof rNum, "R%02d", r0 + 1);
            dl.text(lblR.x + 12.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption,
                    selected ? p.accent : p.text1, rNum);
            const auto rname = rk.name.view();
            if (! rname.empty())
            {
                char nBuf[24];
                const auto shown = TrackTile::middleTruncate(rname, lblR.w - 52.0f, TextStyleId::Caption, ctx.measure,
                                                             nBuf, sizeof nBuf);
                dl.text(lblR.x + 48.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text2,
                        shown);
            }

            for (int u = 0; u < kRackSlots; ++u)
            {
                const RectF cell {kRackSlotX0 + kRackSlotPitch * static_cast<float>(u), ry, kRackSlotW, rowH};
                const DeviceMatrixSlot empty {};
                const DeviceMatrixSlot& s = mv != nullptr ? mv->racks[static_cast<std::size_t>(r0)][static_cast<std::size_t>(u)] : empty;
                const bool targeted = mv != nullptr && mv->targetScope == DeviceScope::Scene && mv->targetRack == r0 &&
                                      mv->targetUnit == u;
                drawSlotCell(dl, ctx, cell, s, targeted, 36.0f, true);
            }
        }
    }

void DeviceMatrixBody::drawBusMeterBlock(DrawList& dl, const UiContext& ctx, const RectF& row, std::string_view title, const EngineFeeds::Level& lvl, float peakHoldDb) const {
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        const RectF badge {row.x + 8.0f, row.y + 8.0f, kBusBadgeW - 16.0f, row.h - 16.0f};
        dl.fill(badge, p.surface2, rad);
        dl.stroke(badge, p.borderStrong, 1.0f, rad);

        dl.text(badge.x + 12.0f, badge.y + 24.0f, Align::Left, TextStyleId::BodyStrong, p.text1, title);

        char dbBuf[12];
        const float hold = std::max(peakHoldDb, std::max(lvl.peakDb[0], lvl.peakDb[1]));
        formatPeakDb(hold, dbBuf, sizeof dbBuf);
        const std::uint32_t dbInk = hold >= -0.05f ? p.meterHigh : (hold >= -6.0f ? p.warn : p.text2);
        dl.text(badge.x + 12.0f, badge.y + 48.0f, Align::Left, TextStyleId::Caption, dbInk, dbBuf);

        // Compact live stereo horizontal VU bars inside the bus badge.
        const float barX = badge.x + 12.0f;
        const float barW = badge.w - 24.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float by = badge.y + 62.0f + static_cast<float>(ch) * 8.0f;
            dl.fill({barX, by, barW, 4.0f}, p.surface3);
            const float norm = std::clamp((lvl.db[ch] + 50.0f) / 56.0f, 0.0f, 1.0f);
            if (norm > 0.01f)
            {
                const std::uint32_t col = lvl.db[ch] >= -1.0f ? p.meterHigh : (lvl.db[ch] >= -9.0f ? p.meterMid : p.meterLow);
                dl.fill({barX, by, barW * norm, 4.0f}, col);
            }
        }
    }

void DeviceMatrixBody::drawGlobalBusesTab(DrawList& dl, const UiContext& ctx, const RectF&, const DeviceMatrixView* mv) const {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const auto& f = host_->feeds();
        const float rad = rigidRadius(ctx);

        const auto drawBusRow = [&](const RectF& row, std::string_view title, DeviceScope scope,
                                    const EngineFeeds::Level& lvl, float holdDb,
                                    std::span<const DeviceMatrixSlot> slots, float slotW, float slotPitch)
        {
            dl.fill(row, p.surface1, rad);
            dl.stroke(row, p.borderStrong, 1.0f, rad);
            drawBusMeterBlock(dl, ctx, row, title, lvl, holdDb);
            for (int u = 0; u < static_cast<int>(slots.size()); ++u)
            {
                const RectF cell {kBusSlotX0 + slotPitch * static_cast<float>(u), row.y + 12.0f, slotW, row.h - 24.0f};
                const bool targeted = mv != nullptr && mv->targetScope == scope && mv->targetUnit == u;
                drawSlotCell(dl, ctx, cell, slots[static_cast<std::size_t>(u)], targeted, 40.0f, false);
            }
        };

        const std::array<DeviceMatrixSlot, kSendSlots> emptySend {};
        const std::array<DeviceMatrixSlot, kMasterSlots> emptyMaster {};
        drawBusRow(kSendARow, "SEND A", DeviceScope::SendA, f.send(), f.sendPeakHoldDb(),
                   mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendA) : std::span<const DeviceMatrixSlot>(emptySend),
                   kSendSlotW, kSendSlotPitch);
        drawBusRow(kSendBRow, "SEND B", DeviceScope::SendB, f.sendB(), f.sendBPeakHoldDb(),
                   mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendB) : std::span<const DeviceMatrixSlot>(emptySend),
                   kSendSlotW, kSendSlotPitch);
        drawBusRow(kMasterRow, "MASTER", DeviceScope::Master, f.master(), f.masterPeakHoldDb(),
                   mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->master) : std::span<const DeviceMatrixSlot>(emptyMaster),
                   kMasterSlotW, kMasterSlotPitch);

        // Dedicated PROPHET-6 AFS Hardware Card.
        const bool afsActive = mv != nullptr ? mv->afs.active : (afsValue(host_, "afs.active") >= 0.5f);
        dl.fill(kAfsCard, p.surface2, rad);
        dl.stroke(kAfsCard, afsActive ? p.accent : p.borderStrong, afsActive ? ctx.style.focusOutlineWidth : 1.0f, rad);
        dl.fill({kAfsCard.x, kAfsCard.y, 4.0f, kAfsCard.h}, afsActive ? p.accent : p.borderStrong);

        dl.text(kAfsCard.x + 20.0f, kAfsCard.y + 28.0f, Align::Left, TextStyleId::Title, p.text1, "PROPHET-6 AFS");

        // Owner & pre/post routing summary.
        char ownerBuf[32];
        std::string_view ownerStr = "NONE";
        if (afsActive)
        {
            if (mv != nullptr)
            {
                const int trk1 = mv->afs.track >= 0 ? mv->afs.track + 1 : 0;
                ownerStr = formatAfsTarget(mv->afs.targetKind, mv->afs.rack, trk1, ownerBuf, sizeof ownerBuf);
            }
            else
            {
                ownerStr = formatAfsOwner(host_, ownerBuf, sizeof ownerBuf);
            }
        }
        const bool postFx = mv != nullptr ? mv->afs.postFx : (afsValue(host_, "afs.insertOrder") >= 0.5f);
        if (afsActive)
            afsOwnerLine_.format("OWNER: %.*s  \xC2\xB7  %s", static_cast<int>(ownerStr.size()), ownerStr.data(),
                                 postFx ? "POST FX" : "PRE FX");
        else
            afsOwnerLine_.set("OWNER: NONE  \xC2\xB7  BYPASSED");
        dl.text(kAfsCard.x + 20.0f, kAfsCard.y + 64.0f, Align::Left, TextStyleId::BodyStrong,
                afsActive ? p.accent : p.text2, afsOwnerLine_.view());

        // Analog filter parameter summary (DRIVE, HP CUTOFF; LP/RES hardware pots).
        char driveBuf[20] {}, hpBuf[20] {};
        if (const auto* drvSpec = afsParam("afs.drive"))
            drvSpec->column.formatValue(afsValue(host_, "afs.drive"), driveBuf, static_cast<int>(sizeof driveBuf));
        if (const auto* hpSpec = afsParam("afs.hpCutoff"))
            hpSpec->column.formatValue(afsValue(host_, "afs.hpCutoff"), hpBuf, static_cast<int>(sizeof hpBuf));
        afsSummaryLine_.format("DRIVE %s  \xC2\xB7  HP CUTOFF %s  \xC2\xB7  LP / RES HARDWARE POTS",
                               driveBuf[0] != 0 ? driveBuf : "0", hpBuf[0] != 0 ? hpBuf : "OFF");
        dl.text(kAfsCard.x + 20.0f, kAfsCard.y + 96.0f, Align::Left, TextStyleId::Caption, p.text2,
                afsSummaryLine_.view());

        ButtonModel toggleBtn;
        toggleBtn.label = afsActive ? "AFS ACTIVE" : "AFS BYPASS";
        toggleBtn.style = afsActive ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, kAfsToggleBtn, toggleBtn);

        ButtonModel inspectBtn;
        inspectBtn.label = "INSPECT AFS";
        Button::draw(dl, ctx, kAfsInspectBtn, inspectBtn);
    }

void DeviceMatrixBody::drawOutputsTab(DrawList& dl, const UiContext& ctx, const RectF& body, const DeviceMatrixView* mv) const {
        paintedChanges_ = mv != nullptr ? mv->changes : 0;
        const auto& p = ctx.palette;
        const float rad = rigidRadius(ctx);
        const int mode = assignMode(mv);
        const int cue = headphoneCue(mv);

        // Top sub-bar: ASSIGN MODE, HP CUE, LAYER [RACKS | TRACKS].
        assignBtnText_.format("ASSIGN: %s", mode == 0 ? "M+6CH" : "8CH");
        ButtonModel assignBtn;
        assignBtn.label = assignBtnText_.view();
        Button::draw(dl, ctx, kOutAssignBtn, assignBtn);

        const auto cueName = kOutputEnumNames[static_cast<std::size_t>(cue)];
        cueBtnText_.format("HP CUE: %.*s", static_cast<int>(cueName.size()), cueName.data());
        ButtonModel cueBtn;
        cueBtn.label = cueBtnText_.view();
        Button::draw(dl, ctx, kOutCueBtn, cueBtn);

        ButtonModel rackLayerBtn;
        rackLayerBtn.label = "RACKS";
        rackLayerBtn.style = outputLayer_ == 0 ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, kOutLayerRackBtn, rackLayerBtn);

        ButtonModel trackLayerBtn;
        trackLayerBtn.label = "TRACKS";
        trackLayerBtn.style = outputLayer_ == 1 ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, kOutLayerTrackBtn, trackLayerBtn);

        // Matrix header.
        const auto& labels = mode == 0 ? kOutLabelsM6 : kOutLabels8Ch;
        const auto& values = mode == 0 ? kOutValuesM6 : kOutValues8Ch;
        dl.text(kOutLabelX + 8.0f, kOutHeaderY + 12.0f, Align::Left, TextStyleId::Caption, p.text2,
                outputLayer_ == 0 ? "RACK" : "TRACK");
        for (int c = 0; c < kOutCols; ++c)
        {
            const float cx = kOutColX0 + kOutColPitch * static_cast<float>(c) + kOutColW * 0.5f;
            dl.text(cx, kOutHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2, labels[static_cast<std::size_t>(c)]);
        }
        dl.text(kOutThruX + kOutThruW * 0.5f, kOutHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2, "THRU");

        const RectF vp = outputsViewport(body);
        const float maxSc = maxOutputsScroll(vp);
        const float scroll = std::clamp(outputScroll_, 0.0f, maxSc);
        const int selRow = outputLayer_ == 0 ? effectiveRack(mv) : (host_->state().selectedTrack - 1);

        for (int row = 0; row < kTracks; ++row)
        {
            const float ry = vp.y + static_cast<float>(row) * kOutRowPitch - scroll;
            if (ry < vp.y - 0.5f || ry + kOutRowH > vp.bottom() + 0.5f)
                continue;

            const DeviceMatrixOutputRow emptyRow {};
            const DeviceMatrixOutputRow& rData =
                mv != nullptr ? (outputLayer_ == 0 ? mv->rackOutputs[static_cast<std::size_t>(row)]
                                                   : mv->trackOutputs[static_cast<std::size_t>(row)])
                              : emptyRow;
            const bool selected = row == selRow;
            const RectF lblR {kOutLabelX, ry, kOutLabelW, kOutRowH};
            const std::uint32_t col =
                outputLayer_ == 0
                    ? theme::trackColour(host_->state().racks[static_cast<std::size_t>(row)].colour >= 0
                                             ? (host_->state().racks[static_cast<std::size_t>(row)].colour & (kRacks - 1)) + 1
                                             : (row + 1))
                    : theme::trackColour(padColour(*host_, row + 1));

            dl.fill(lblR, p.surface2, rad);
            dl.fill({lblR.x, lblR.y, 4.0f, lblR.h}, col);
            dl.stroke(lblR, selected ? p.accent : p.border, selected ? ctx.style.focusOutlineWidth : 1.0f, rad);

            char idxBuf[8];
            std::snprintf(idxBuf, sizeof idxBuf, "%c%02d", outputLayer_ == 0 ? 'R' : 'T', row + 1);
            dl.text(lblR.x + 12.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption,
                    selected ? p.accent : p.text1, idxBuf);
            const auto rname = rData.name.view();
            if (! rname.empty())
            {
                char nBuf[24];
                const auto shown = TrackTile::middleTruncate(rname, lblR.w - 50.0f, TextStyleId::Caption, ctx.measure,
                                                             nBuf, sizeof nBuf);
                dl.text(lblR.x + 46.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text2,
                        shown);
            }

            for (int c = 0; c < kOutCols; ++c)
            {
                const RectF cell {kOutColX0 + kOutColPitch * static_cast<float>(c), ry, kOutColW, kOutRowH};
                const bool active = rData.output == static_cast<std::uint8_t>(values[static_cast<std::size_t>(c)]);
                dl.fill(cell, active ? p.accent : p.surface2, rad);
                dl.stroke(cell, active ? p.accent : p.border, 1.0f, rad);
                dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                        active ? p.onAccent : p.text3, labels[static_cast<std::size_t>(c)]);
            }

            const RectF thruCell {kOutThruX, ry, kOutThruW, kOutRowH};
            if (outputLayer_ == 1 && rData.isThru)
            {
                dl.fill(thruCell, rData.thruBypass ? p.warn : p.surface3, rad);
                dl.stroke(thruCell, rData.thruBypass ? p.warn : p.borderStrong, 1.0f, rad);
                dl.text(thruCell.x + thruCell.w * 0.5f, thruCell.y + thruCell.h * 0.5f + 1.0f, Align::Centre,
                        TextStyleId::Caption, rData.thruBypass ? p.onAccent : p.text1,
                        rData.thruBypass ? "BYP" : "THRU");
            }
            else
            {
                dl.fill(thruCell, p.surface1, rad);
                dl.stroke(thruCell, p.border, 1.0f, rad);
                dl.text(thruCell.x + thruCell.w * 0.5f, thruCell.y + thruCell.h * 0.5f + 1.0f, Align::Centre,
                        TextStyleId::Caption, p.text3, "\xE2\x80\x94");
            }
        }

        if (maxSc > 0.5f)
        {
            Scrollbar::draw(dl, ctx, {kScrollbarX, vp.y, 4.0f, vp.h},
                            ScrollbarModel {.total = kOutScrollTotal, .visible = vp.h, .first = scroll, .hover = dragging_});
        }
    }
} // namespace device_matrix_detail
} // namespace gui::screens
