#include "DeviceMatrixInternal.h"

namespace gui::screens
{
namespace device_matrix_detail
{

void DeviceMatrixBody::setTracksScroll(float v, const RectF& vp) noexcept
{
    if (host_ != nullptr)
        host_->state().deviceMatrixScroll = static_cast<int>(std::lround(std::clamp(v, 0.0f, maxTracksScroll(vp))));
}

void DeviceMatrixBody::selectRack(int rack0)
{
    const int clamped = std::clamp(rack0, 0, kRacks - 1);
    if (! host_->command({"device.matrix.setRack", clamped, 0, 0}))
        host_->state().deviceMatrixRack = clamped;
}

void DeviceMatrixBody::openAssignModePopup(const DeviceMatrixView* mv)
{
    ListRequest req;
    req.title = "ASSIGN MODE";
    req.items.push_back({"MASTER + 6CH", {}, {}, 0});
    req.items.push_back({"8CH", {}, {}, 1});
    req.current = assignMode(mv);
    req.onChoose = [this](int, const ListItem& it)
    {
        if (host_ != nullptr && host_->values().spec("routing.assign") != nullptr)
            host_->values().set("routing.assign", host_->state().trackScope(), static_cast<float>(it.value));
    };
    host_->showList(std::move(req));
}

void DeviceMatrixBody::openCuePopup(const DeviceMatrixView* mv)
{
    const int mode = assignMode(mv);
    const auto list = mode == 0 ? std::span<const int>(kCueM6) : std::span<const int>(kCue8);
    const int curCue = headphoneCue(mv);
    ListRequest req;
    req.title = "HP CUE";
    req.current = 0;
    for (int i = 0; i < static_cast<int>(list.size()); ++i)
    {
        const int v = list[static_cast<std::size_t>(i)];
        req.items.push_back({kOutputEnumNames[static_cast<std::size_t>(v)], {}, {}, v});
        if (v == curCue)
            req.current = i;
    }
    req.onChoose = [this](int, const ListItem& it)
    {
        if (host_ != nullptr && host_->values().spec("routing.headphone") != nullptr)
            host_->values().set("routing.headphone", host_->state().trackScope(), static_cast<float>(it.value));
    };
    host_->showList(std::move(req));
}

bool DeviceMatrixBody::handleTouch(const hal::ControlEvent& e)
{
    const float x = touch::x(e), y = touch::y(e);
    if (! std::isfinite(x) || ! std::isfinite(y))
        return false;
    const RectF outer = activeContainer();
    const FolderTabsModel tabs = tabsModel(outer);
    const RectF body = FolderTabs::bodyRect(tabs);
    const int tab = activeTab();
    const auto* mv = matrixView();

    if (e.value == touch::kDown)
    {
        // 1. FolderTabs hit-test.
        const int hitTab = FolderTabs::hitTest(tabs, x, y);
        if (hitTab >= 0)
        {
            pressedTab_ = hitTab;
            host_->state().deviceMatrixTab = hitTab;
            dragging_ = false;
            touchScroll_.cancel();
            return true;
        }

        // 2. Right-slot Rack navigator (Tabs 0 and 3-Tracks).
        if (tab == 0 || (tab == 3 && outputLayer_ == 1))
        {
            const int r0 = effectiveRack(mv);
            if (contains(hitArea(kRackPrevBtn), x, y))
            {
                if (r0 > 0)
                    selectRack(r0 - 1);
                return true;
            }
            if (contains(hitArea(kRackNextBtn), x, y))
            {
                if (r0 + 1 < kRacks)
                    selectRack(r0 + 1);
                return true;
            }
        }

        // 3. Per-tab down handling.
        if (tab == 0)
        {
            const RectF vp = tracksViewport(body);
            if (contains(vp, x, y))
            {
                dragging_ = false;
                touchScroll_.begin(y, kTrackRowPitch);
                return true;
            }
            return false;
        }
        if (tab == 1)
            return tapRacksTab(body, mv, x, y);
        if (tab == 2)
            return tapGlobalBusesTab(mv, x, y);
        if (tab == 3)
        {
            if (contains(hitArea(kOutAssignBtn), x, y))
            {
                openAssignModePopup(mv);
                return true;
            }
            if (contains(hitArea(kOutCueBtn), x, y))
            {
                openCuePopup(mv);
                return true;
            }
            if (contains(hitArea(kOutLayerRackBtn), x, y))
            {
                outputLayer_ = 0;
                outputScroll_ = 0.0f;
                return true;
            }
            if (contains(hitArea(kOutLayerTrackBtn), x, y))
            {
                outputLayer_ = 1;
                outputScroll_ = 0.0f;
                return true;
            }
            if (contains(hitArea(kOutLayerBusBtn), x, y))
            {
                outputLayer_ = 2;
                outputScroll_ = 0.0f;
                return true;
            }
            if (outputLayer_ == 2)
                return tapOutputsBusesSubTab(mv, x, y);
            const RectF vp = outputsViewport(body);
            if (contains(vp, x, y))
            {
                dragging_ = false;
                touchScroll_.begin(y, kOutRowPitch);
                return true;
            }
            return false;
        }
        return false;
    }

    if (e.value == touch::kDrag)
    {
        if (! touchScroll_.active())
            return false;
        const auto sr = touchScroll_.move(y, host_->state().shift);
        dragging_ = sr.dragging;
        if (sr.dragging && sr.deltaRows != 0)
        {
            if (tab == 0)
            {
                const RectF vp = tracksViewport(body);
                setTracksScroll(clampedTracksScroll(vp) + static_cast<float>(sr.deltaRows) * kTrackRowPitch, vp);
            }
            else if (tab == 3)
            {
                const RectF vp = outputsViewport(body);
                outputScroll_ = std::clamp(outputScroll_ + static_cast<float>(sr.deltaRows) * kOutRowPitch, 0.0f,
                                           maxOutputsScroll(vp));
            }
        }
        return true;
    }

    if (e.value == touch::kUp)
    {
        pressedTab_ = -1;
        dragging_ = false;
        if (! touchScroll_.active())
            return false;
        const auto sr = touchScroll_.end();
        if (sr.wasCleanTap)
        {
            if (tab == 0)
                return tapTracksTab(body, mv, x, y);
            if (tab == 3)
                return tapOutputsTab(body, mv, x, y);
        }
        return true;
    }
    return false;
}

bool DeviceMatrixBody::tapTracksTab(const RectF& body, const DeviceMatrixView* mv, float x, float y)
{
    const RectF vp = tracksViewport(body);
    if (! contains(vp, x, y))
        return false;
    const float scroll = clampedTracksScroll(vp);
    const int row0 = static_cast<int>(std::floor((y - vp.y + scroll) / kTrackRowPitch));
    if (row0 < 0 || row0 >= kTracks)
        return false;
    const float ry = vp.y + static_cast<float>(row0) * kTrackRowPitch - scroll;
    if (y > ry + kTrackRowH)
        return false;
    if (host_->state().padMuteView != UiState::PadMuteView::None)
    {
        const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
        host_->command({solo ? "track.toggleSoloInRack" : "track.toggleMuteInRack", effectiveRack(mv), row0});
        return true;
    }

    host_->selectTrack(row0 + 1);
    for (int u = 0; u < kTrackSlots; ++u)
    {
        const RectF cell{kTrackSlotX0 + kTrackSlotPitch * static_cast<float>(u), ry, kTrackSlotW, kTrackRowH};
        if (! contains(cell, x, y))
            continue;
        const bool occupied =
            mv != nullptr && mv->tracks[static_cast<std::size_t>(row0)][static_cast<std::size_t>(u)].occupied;
        const bool available =
            mv == nullptr || mv->tracks[static_cast<std::size_t>(row0)][static_cast<std::size_t>(u)].available;
        if (! available)
            return true;
        if (occupied && contains(slotBypassRect(cell, 36.0f), x, y))
            host_->command({"device.matrix.toggleBypass", static_cast<int>(DeviceScope::Track), row0, u});
        else
            host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Track), row0, u});
        return true;
    }
    return true;
}

bool DeviceMatrixBody::tapRacksTab(const RectF& body, const DeviceMatrixView* mv, float x, float y)
{
    float y0 = 0.0f, rowH = 0.0f, pitch = 0.0f;
    racksRowMetrics(body, y0, rowH, pitch);
    if (y < y0)
        return false;
    const int r0 = static_cast<int>(std::floor((y - y0) / pitch));
    if (r0 < 0 || r0 >= kRacks)
        return false;
    const float ry = y0 + static_cast<float>(r0) * pitch;
    if (y > ry + rowH)
        return false;
    if (host_->state().padMuteView != UiState::PadMuteView::None)
    {
        const bool solo = host_->state().padMuteView == UiState::PadMuteView::Solo;
        host_->command({solo ? "rack.toggleSolo" : "rack.toggleMute", r0});
        return true;
    }

    selectRack(r0);
    for (int u = 0; u < kRackSlots; ++u)
    {
        const RectF cell{kRackSlotX0 + kRackSlotPitch * static_cast<float>(u), ry, kRackSlotW, rowH};
        if (! contains(cell, x, y))
            continue;
        const bool occupied =
            mv != nullptr && mv->racks[static_cast<std::size_t>(r0)][static_cast<std::size_t>(u)].occupied;
        if (occupied && contains(slotBypassRect(cell, 36.0f), x, y))
            host_->command({"device.matrix.toggleBypass", static_cast<int>(DeviceScope::Scene), r0, u});
        else
            host_->command({"device.matrix.open", static_cast<int>(DeviceScope::Scene), r0, u});
        return true;
    }
    return true;
}

bool DeviceMatrixBody::tapGlobalBusesTab(const DeviceMatrixView* mv, float x, float y)
{
    const auto checkBusRow = [&](const RectF& row, DeviceScope scope, int count, float slotW, float slotPitch,
                                 std::span<const DeviceMatrixSlot> slots) -> bool
    {
        if (! contains(row, x, y))
            return false;
        for (int u = 0; u < count; ++u)
        {
            const RectF cell{kBusSlotX0 + slotPitch * static_cast<float>(u), row.y + 12.0f, slotW, row.h - 24.0f};
            if (! contains(cell, x, y))
                continue;
            const bool occupied = u < static_cast<int>(slots.size()) && slots[static_cast<std::size_t>(u)].occupied;
            if (occupied && contains(slotBypassRect(cell, 40.0f), x, y))
                host_->command({"device.matrix.toggleBypass", static_cast<int>(scope), 0, u});
            else
                host_->command({"device.matrix.open", static_cast<int>(scope), 0, u});
            return true;
        }
        return true;
    };

    const std::array<DeviceMatrixSlot, kSendSlots> emptySend{};
    const std::array<DeviceMatrixSlot, kMasterSlots> emptyMaster{};
    if (checkBusRow(kSendARow, DeviceScope::SendA, kSendSlots, kSendSlotW, kSendSlotPitch,
                    mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendA)
                                  : std::span<const DeviceMatrixSlot>(emptySend)))
        return true;
    if (checkBusRow(kSendBRow, DeviceScope::SendB, kSendSlots, kSendSlotW, kSendSlotPitch,
                    mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->sendB)
                                  : std::span<const DeviceMatrixSlot>(emptySend)))
        return true;
    if (checkBusRow(kMasterRow, DeviceScope::Master, kMasterSlots, kMasterSlotW, kMasterSlotPitch,
                    mv != nullptr ? std::span<const DeviceMatrixSlot>(mv->master)
                                  : std::span<const DeviceMatrixSlot>(emptyMaster)))
        return true;

    if (contains(hitArea(kAfsToggleBtn), x, y))
    {
        const bool cur = mv != nullptr ? mv->afs.active : (afsValue(host_, "afs.active") >= 0.5f);
        host_->values().set("afs.active", 0, cur ? 0.0f : 1.0f);
        return true;
    }
    if (contains(hitArea(kAfsInspectBtn), x, y) || contains(kAfsCard, x, y))
    {
        host_->open("mixer.afs");
        return true;
    }
    return false;
}
} // namespace device_matrix_detail
} // namespace gui::screens
