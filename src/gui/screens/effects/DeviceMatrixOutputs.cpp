// BUSES -> OUTPUTS Tab (Tab 3, PR-B3B):
//   - Linux 3.0.101 analog-only cleanup: hides dead USB 1-2..15-16 columns whenever hasUsbOutputs == false,
//     distributing the 4 analog columns (MST/RACK, 3-4, 5-6, 7-8) cleanly across the full row width.
//   - Three sub-tabs: RACKS (16 Racks + live meters), TRACKS (Rack selector + 16 Tracks + live meters + THRU),
//     and BUSES (SEND A, SEND B, MASTER fixed OUT 1-2, and PROPHET-6 AFS owner readout + tap-to-open).
#include "DeviceMatrixInternal.h"

namespace gui::screens
{
namespace device_matrix_detail
{
namespace
{
struct OutputColsLayout
{
    float labelW = kOutLabelW;
    float meterX = kOutMeterX;
    float meterW = kOutMeterW;
    float colX0 = kOutAnalogX0;
    float colW = kOutAnalogRackW;
    float colPitch = kOutAnalogRackPitch;
    int colCount = kOutAnalogCols;
    std::span<const std::string_view> labels{};
    std::span<const int> values{};
};

OutputColsLayout outputsLayout(int layer, bool hasUsb) noexcept
{
    OutputColsLayout lo;
    if (hasUsb)
    {
        lo.labelW = kOutUsbLabelW;
        lo.meterX = kOutUsbMeterX;
        lo.meterW = kOutUsbMeterW;
        lo.colX0 = kOutUsbColX0;
        lo.colW = kOutUsbColW;
        lo.colPitch = kOutUsbColPitch;
        lo.colCount = kOutUsbTotalCols;
        lo.labels = layer == 0 ? std::span<const std::string_view>(kOutUsbRackLabels)
                               : std::span<const std::string_view>(kOutUsbTrackLabels);
        lo.values = std::span<const int>(kOutUsbValues);
        return lo;
    }
    lo.labelW = kOutLabelW;
    lo.meterX = kOutMeterX;
    lo.meterW = kOutMeterW;
    lo.colX0 = kOutAnalogX0;
    lo.colW = layer == 0 ? kOutAnalogRackW : kOutAnalogTrackW;
    lo.colPitch = layer == 0 ? kOutAnalogRackPitch : kOutAnalogTrackPitch;
    lo.colCount = kOutAnalogCols;
    lo.labels = layer == 0 ? std::span<const std::string_view>(kOutRackLabels)
                           : std::span<const std::string_view>(kOutTrackLabels);
    lo.values = std::span<const int>(kOutAnalogValues);
    return lo;
}

bool outputPillMatches(std::uint8_t assigned, int colIndex, int colValue) noexcept
{
    if (assigned == static_cast<std::uint8_t>(colValue))
        return true;
    // Out12 (1) folds into the primary MST / RACK column (0) in the 4-pair analog view.
    return colIndex == 0 && assigned == 1u;
}

constexpr RectF busRowRect(int index) noexcept
{
    return {kOutBusRowX, kOutBusRowY0 + kOutBusRowPitch * static_cast<float>(index), kOutBusRowW, kOutBusRowH};
}

constexpr RectF busPillRect(const RectF& row, int col) noexcept
{
    return {kOutAnalogX0 + kOutAnalogRackPitch * static_cast<float>(col), row.y + 16.0f, kOutAnalogRackW, 56.0f};
}
} // namespace

int DeviceMatrixBody::sendBusOutput(const DeviceMatrixView* mv, int sendIdx) const noexcept
{
    const std::string_view key =
        sendIdx == 0 ? std::string_view("project.sendAOutput") : std::string_view("project.sendBOutput");
    if (host_ != nullptr && host_->values().spec(key) != nullptr)
        return std::clamp(static_cast<int>(std::lround(host_->values().get(key, 0))), 0, 4);
    if (mv != nullptr)
        return std::clamp<int>(sendIdx == 0 ? mv->sendAOutput : mv->sendBOutput, 0, 4);
    return 0;
}

bool DeviceMatrixBody::outputMetersActive() const noexcept
{
    if (host_ == nullptr)
        return false;
    const auto& f = host_->feeds();
    if (outputLayer_ == 2)
    {
        return f.send().db[0] > -120.0f || f.send().db[1] > -120.0f || f.sendB().db[0] > -120.0f ||
               f.sendB().db[1] > -120.0f || f.master().db[0] > -120.0f || f.master().db[1] > -120.0f ||
               f.sendPeakHoldDb() > -120.0f || f.sendBPeakHoldDb() > -120.0f || f.masterPeakHoldDb() > -120.0f;
    }
    if (outputLayer_ == 0)
    {
        for (int r = 0; r < kRacks; ++r)
        {
            const auto& rk = host_->state().racks[static_cast<std::size_t>(r)];
            if (rk.mute)
                continue;
            if (f.live())
            {
                const auto& lv = f.rack(r + 1);
                if (lv.db[0] > -120.0f || lv.db[1] > -120.0f)
                    return true;
            }
            else if (rk.levelDb > -120.0f)
                return true;
        }
        return false;
    }
    for (int t = 1; t <= kTracks; ++t)
    {
        const auto& lv = f.track(t);
        if (lv.db[0] > -120.0f || lv.db[1] > -120.0f)
            return true;
    }
    return false;
}

void DeviceMatrixBody::drawRowStereoMeter(DrawList& dl, const UiContext& ctx, const RectF& area, float dbL, float dbR,
                                          bool muted) const
{
    const auto& p = ctx.palette;
    const float rad = rigidRadius(ctx);
    dl.fill(area, p.surface1, rad);
    dl.stroke(area, p.border, 1.0f, rad);

    const float padX = 6.0f;
    const float barW = std::max(8.0f, area.w - padX * 2.0f);
    const float barH = std::max(4.0f, (area.h - 10.0f) * 0.5f);
    const float dbs[2] = {muted ? -120.0f : dbL, muted ? -120.0f : dbR};
    for (int ch = 0; ch < 2; ++ch)
    {
        const float by = area.y + 4.0f + static_cast<float>(ch) * (barH + 2.0f);
        dl.fill({area.x + padX, by, barW, barH}, p.surface3);
        const float norm = std::clamp((dbs[ch] + 50.0f) / 56.0f, 0.0f, 1.0f);
        if (norm > 0.01f)
        {
            const std::uint32_t col = dbs[ch] >= -1.0f ? p.meterHigh : (dbs[ch] >= -9.0f ? p.meterMid : p.meterLow);
            dl.fill({area.x + padX, by, barW * norm, barH}, col);
        }
    }
}

void DeviceMatrixBody::drawOutputsBusesSubTab(DrawList& dl, const UiContext& ctx, const DeviceMatrixView* mv) const
{
    const auto& p = ctx.palette;
    const auto& f = host_->feeds();
    const float rad = rigidRadius(ctx);

    const auto drawSendBusRow =
        [&](int rowIdx, std::string_view title, int sendIdx, const EngineFeeds::Level& lvl, float holdDb)
    {
        const RectF row = busRowRect(rowIdx);
        dl.fill(row, p.surface1, rad);
        dl.stroke(row, p.borderStrong, 1.0f, rad);

        const RectF badge{row.x + 8.0f, row.y + 8.0f, kOutLabelW - 8.0f, row.h - 16.0f};
        dl.fill(badge, p.surface2, rad);
        dl.stroke(badge, p.border, 1.0f, rad);
        dl.text(badge.x + 12.0f, badge.y + 24.0f, Align::Left, TextStyleId::BodyStrong, p.text1, title);

        char dbBuf[12];
        const float hold = std::max(holdDb, std::max(lvl.peakDb[0], lvl.peakDb[1]));
        formatPeakDb(hold, dbBuf, sizeof dbBuf);
        const std::uint32_t dbInk = hold >= -0.05f ? p.meterHigh : (hold >= -6.0f ? p.warn : p.text2);
        dl.text(badge.x + 12.0f, badge.y + 50.0f, Align::Left, TextStyleId::Caption, dbInk, dbBuf);

        drawRowStereoMeter(dl, ctx, {kOutMeterX, row.y + 22.0f, kOutMeterW, 44.0f}, lvl.db[0], lvl.db[1], false);

        const int current = sendBusOutput(mv, sendIdx);
        for (int c = 0; c < kOutAnalogCols; ++c)
        {
            const RectF pill = busPillRect(row, c);
            const bool active =
                outputPillMatches(static_cast<std::uint8_t>(current), c, kOutAnalogValues[static_cast<std::size_t>(c)]);
            dl.fill(pill, active ? p.accent : p.surface2, rad);
            dl.stroke(pill, active ? p.accent : p.borderStrong, active ? ctx.style.focusOutlineWidth : 1.0f, rad);
            dl.text(pill.x + pill.w * 0.5f, pill.y + pill.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Label,
                    active ? p.onAccent : p.text2, kOutRackLabels[static_cast<std::size_t>(c)]);
        }
    };

    drawSendBusRow(0, "SEND A", 0, f.send(), f.sendPeakHoldDb());
    drawSendBusRow(1, "SEND B", 1, f.sendB(), f.sendBPeakHoldDb());

    // Row 2: MASTER (fixed OUT 1-2 + live Master meter).
    {
        const RectF row = busRowRect(2);
        dl.fill(row, p.surface1, rad);
        dl.stroke(row, p.borderStrong, 1.0f, rad);

        const RectF badge{row.x + 8.0f, row.y + 8.0f, kOutLabelW - 8.0f, row.h - 16.0f};
        dl.fill(badge, p.surface2, rad);
        dl.stroke(badge, p.border, 1.0f, rad);
        dl.text(badge.x + 12.0f, badge.y + 24.0f, Align::Left, TextStyleId::BodyStrong, p.text1, "MASTER");

        const auto& lvl = f.master();
        char dbBuf[12];
        const float hold = std::max(f.masterPeakHoldDb(), std::max(lvl.peakDb[0], lvl.peakDb[1]));
        formatPeakDb(hold, dbBuf, sizeof dbBuf);
        const std::uint32_t dbInk = hold >= -0.05f ? p.meterHigh : (hold >= -6.0f ? p.warn : p.text2);
        dl.text(badge.x + 12.0f, badge.y + 50.0f, Align::Left, TextStyleId::Caption, dbInk, dbBuf);

        drawRowStereoMeter(dl, ctx, {kOutMeterX, row.y + 22.0f, kOutMeterW, 44.0f}, lvl.db[0], lvl.db[1], false);

        const RectF fixedBadge{kOutAnalogX0, row.y + 16.0f, 240.0f, 56.0f};
        dl.fill(fixedBadge, p.surface3, rad);
        dl.stroke(fixedBadge, p.accent, 1.0f, rad);
        dl.text(fixedBadge.x + fixedBadge.w * 0.5f, fixedBadge.y + fixedBadge.h * 0.5f + 1.0f, Align::Centre,
                TextStyleId::BodyStrong, p.text1, "OUT 1-2");
        dl.text(fixedBadge.right() + 20.0f, row.y + row.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text2,
                "MAIN ANALOG OUTPUT (FIXED)");
    }

    // Row 3: AFS (current owner readout via formatAfsTarget + tap to open mixer.afs).
    {
        const RectF row = busRowRect(3);
        const bool afsActive = mv != nullptr ? mv->afs.active : (afsValue(host_, "afs.active") >= 0.5f);
        dl.fill(row, p.surface2, rad);
        dl.stroke(row, afsActive ? p.accent : p.borderStrong, afsActive ? ctx.style.focusOutlineWidth : 1.0f, rad);
        dl.fill({row.x, row.y, 4.0f, row.h}, afsActive ? p.accent : p.borderStrong);

        dl.text(row.x + 20.0f, row.y + 30.0f, Align::Left, TextStyleId::BodyStrong, p.text1, "PROPHET-6 AFS");
        dl.text(row.x + 20.0f, row.y + 58.0f, Align::Left, TextStyleId::Caption, afsActive ? p.accent : p.text3,
                afsActive ? "ANALOG FILTER ACTIVE" : "BYPASSED");

        char ownerBuf[32];
        std::string_view ownerStr;
        if (mv != nullptr)
        {
            const int trk1 = mv->afs.track >= 0 ? mv->afs.track + 1 : 0;
            ownerStr = formatAfsTarget(mv->afs.targetKind, mv->afs.rack, trk1, ownerBuf, sizeof ownerBuf);
        }
        else
        {
            ownerStr = formatAfsOwner(host_, ownerBuf, sizeof ownerBuf);
        }
        const std::string_view shortOwner =
            (ownerStr == "MASTER" || ownerStr == "Master") ? std::string_view("MST") : ownerStr;
        outAfsOwner_.format("OWNER: %.*s", static_cast<int>(shortOwner.size()), shortOwner.data());

        const RectF ownerBox{kOutAnalogX0, row.y + 16.0f, 360.0f, 56.0f};
        dl.fill(ownerBox, p.surface1, rad);
        dl.stroke(ownerBox, afsActive ? p.accent : p.border, 1.0f, rad);
        dl.text(ownerBox.x + 16.0f, ownerBox.y + ownerBox.h * 0.5f + 1.0f, Align::Left, TextStyleId::BodyStrong,
                afsActive ? p.accent : p.text2, outAfsOwner_.view());

        const RectF openBtn = busPillRect(row, 3);
        ButtonModel btn;
        btn.label = "OPEN AFS";
        btn.style = afsActive ? ButtonStyle::Primary : ButtonStyle::Plain;
        Button::draw(dl, ctx, openBtn, btn);
    }
}

void DeviceMatrixBody::drawOutputsTab(DrawList& dl, const UiContext& ctx, const RectF& body,
                                      const DeviceMatrixView* mv) const
{
    paintedChanges_ = mv != nullptr ? mv->changes : 0;
    hadOutputMeterActivity_ = outputMetersActive();
    const auto& p = ctx.palette;
    const float rad = rigidRadius(ctx);
    const int mode = assignMode(mv);
    const int cue = headphoneCue(mv);

    // Top sub-bar: ASSIGN MODE, HP CUE, LAYER [RACKS | TRACKS | BUSES].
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

    ButtonModel busLayerBtn;
    busLayerBtn.label = "BUSES";
    busLayerBtn.style = outputLayer_ == 2 ? ButtonStyle::Primary : ButtonStyle::Plain;
    Button::draw(dl, ctx, kOutLayerBusBtn, busLayerBtn);

    if (outputLayer_ == 2)
    {
        drawOutputsBusesSubTab(dl, ctx, mv);
        return;
    }

    const bool hasUsb = mv != nullptr && mv->hasUsbOutputs;
    const auto lo = outputsLayout(outputLayer_, hasUsb);

    // Column headers.
    dl.text(kOutLabelX + 8.0f, kOutHeaderY + 12.0f, Align::Left, TextStyleId::Caption, p.text2,
            outputLayer_ == 0 ? "RACK" : "TRACK");
    dl.text(lo.meterX + lo.meterW * 0.5f, kOutHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2, "LEVEL");
    for (int c = 0; c < lo.colCount; ++c)
    {
        const float cx = lo.colX0 + lo.colPitch * static_cast<float>(c) + lo.colW * 0.5f;
        dl.text(cx, kOutHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2,
                lo.labels[static_cast<std::size_t>(c)]);
    }
    if (outputLayer_ == 1)
        dl.text(kOutThruX + kOutThruW * 0.5f, kOutHeaderY + 12.0f, Align::Centre, TextStyleId::Caption, p.text2,
                "THRU");

    const RectF vp = outputsViewport(body);
    const float maxSc = maxOutputsScroll(vp);
    const float scroll = std::clamp(outputScroll_, 0.0f, maxSc);
    const int selRow = outputLayer_ == 0 ? effectiveRack(mv) : (host_->state().selectedTrack - 1);
    const auto& feeds = host_->feeds();

    for (int row = 0; row < kTracks; ++row)
    {
        const float ry = vp.y + static_cast<float>(row) * kOutRowPitch - scroll;
        if (ry < vp.y - 0.5f || ry + kOutRowH > vp.bottom() + 0.5f)
            continue;

        const DeviceMatrixOutputRow emptyRow{};
        const DeviceMatrixOutputRow& rData = mv != nullptr
                                                 ? (outputLayer_ == 0 ? mv->rackOutputs[static_cast<std::size_t>(row)]
                                                                      : mv->trackOutputs[static_cast<std::size_t>(row)])
                                                 : emptyRow;
        const bool selected = row == selRow;
        const RectF lblR{kOutLabelX, ry, lo.labelW, kOutRowH};
        const int trackColIdx = rData.colour > 0 ? static_cast<int>(rData.colour) : padColour(*host_, row + 1);
        const std::uint32_t col =
            outputLayer_ == 0
                ? theme::trackColour(host_->state().racks[static_cast<std::size_t>(row)].colour >= 0
                                         ? (host_->state().racks[static_cast<std::size_t>(row)].colour & (kRacks - 1)) +
                                               1
                                         : (row + 1))
                : theme::trackColour(trackColIdx);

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
            const auto shown =
                TrackTile::middleTruncate(rname, lblR.w - 50.0f, TextStyleId::Caption, ctx.measure, nBuf, sizeof nBuf);
            dl.text(lblR.x + 46.0f, lblR.y + lblR.h * 0.5f + 1.0f, Align::Left, TextStyleId::Caption, p.text2, shown);
        }

        // Live per-row stereo meter sourced from real UiFeed / EngineFeeds.
        float dbL = -120.0f, dbR = -120.0f;
        bool muted = false;
        if (outputLayer_ == 0)
        {
            const auto& rk = host_->state().racks[static_cast<std::size_t>(row)];
            muted = rk.mute;
            if (feeds.live())
            {
                const auto& lv = feeds.rack(row + 1);
                dbL = lv.db[0];
                dbR = lv.db[1];
            }
            else
            {
                dbL = rk.levelDb;
                dbR = rk.levelDb;
            }
        }
        else
        {
            const auto& lv = feeds.track(row + 1);
            muted = host_->state().tracks[static_cast<std::size_t>(row)].muted;
            dbL = lv.db[0];
            dbR = lv.db[1];
        }
        drawRowStereoMeter(dl, ctx, {lo.meterX, ry, lo.meterW, kOutRowH}, dbL, dbR, muted);

        for (int c = 0; c < lo.colCount; ++c)
        {
            const RectF cell{lo.colX0 + lo.colPitch * static_cast<float>(c), ry, lo.colW, kOutRowH};
            const bool active = outputPillMatches(rData.output, c, lo.values[static_cast<std::size_t>(c)]);
            dl.fill(cell, active ? p.accent : p.surface2, rad);
            dl.stroke(cell, active ? p.accent : p.border, 1.0f, rad);
            dl.text(cell.x + cell.w * 0.5f, cell.y + cell.h * 0.5f + 1.0f, Align::Centre, TextStyleId::Caption,
                    active ? p.onAccent : p.text3, lo.labels[static_cast<std::size_t>(c)]);
        }

        if (outputLayer_ == 1)
        {
            const RectF thruCell{kOutThruX, ry, kOutThruW, kOutRowH};
            if (rData.isThru)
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
    }

    if (maxSc > 0.5f)
    {
        Scrollbar::draw(dl, ctx, {kScrollbarX, vp.y, 4.0f, vp.h},
                        ScrollbarModel{.total = kOutScrollTotal, .visible = vp.h, .first = scroll, .hover = dragging_});
    }
}

bool DeviceMatrixBody::tapOutputsBusesSubTab(const DeviceMatrixView*, float x, float y)
{
    for (int sendIdx = 0; sendIdx < 2; ++sendIdx)
    {
        const RectF row = busRowRect(sendIdx);
        if (! contains(row, x, y))
            continue;
        for (int c = 0; c < kOutAnalogCols; ++c)
        {
            const RectF pill = busPillRect(row, c);
            if (! contains(pill, x, y))
                continue;
            const int val = kOutAnalogValues[static_cast<std::size_t>(c)];
            const std::string_view key =
                sendIdx == 0 ? std::string_view("project.sendAOutput") : std::string_view("project.sendBOutput");
            if (host_->values().spec(key) != nullptr)
                host_->values().set(key, 0, static_cast<float>(val));
            else
                host_->command({"device.matrix.setOutput", 2, sendIdx, val});
            return true;
        }
        return true;
    }

    // Row 3: AFS -> direct navigation to mixer.afs.
    if (contains(busRowRect(3), x, y))
    {
        host_->open("mixer.afs");
        return true;
    }
    return false;
}

bool DeviceMatrixBody::tapOutputsTab(const RectF& body, const DeviceMatrixView* mv, float x, float y)
{
    if (outputLayer_ == 2)
        return tapOutputsBusesSubTab(mv, x, y);

    const RectF vp = outputsViewport(body);
    if (! contains(vp, x, y))
        return false;
    const float scroll = std::clamp(outputScroll_, 0.0f, maxOutputsScroll(vp));
    const int row = static_cast<int>(std::floor((y - vp.y + scroll) / kOutRowPitch));
    if (row < 0 || row >= kTracks)
        return false;
    const float ry = vp.y + static_cast<float>(row) * kOutRowPitch - scroll;
    if (y > ry + kOutRowH)
        return false;

    if (outputLayer_ == 0)
        selectRack(row);
    else
        host_->selectTrack(row + 1);

    const bool hasUsb = mv != nullptr && mv->hasUsbOutputs;
    const auto lo = outputsLayout(outputLayer_, hasUsb);
    for (int c = 0; c < lo.colCount; ++c)
    {
        const RectF cell{lo.colX0 + lo.colPitch * static_cast<float>(c), ry, lo.colW, kOutRowH};
        if (! contains(cell, x, y))
            continue;
        host_->command({"device.matrix.setOutput", outputLayer_, row, lo.values[static_cast<std::size_t>(c)]});
        return true;
    }

    if (outputLayer_ == 1)
    {
        const RectF thruCell{kOutThruX, ry, kOutThruW, kOutRowH};
        if (mv != nullptr && mv->trackOutputs[static_cast<std::size_t>(row)].isThru && contains(thruCell, x, y))
        {
            const bool cur = mv->trackOutputs[static_cast<std::size_t>(row)].thruBypass;
            setTrackParam(*host_, "track.thruBypass", row + 1, cur ? 0.0f : 1.0f);
            return true;
        }
    }
    return true;
}
} // namespace device_matrix_detail
} // namespace gui::screens
