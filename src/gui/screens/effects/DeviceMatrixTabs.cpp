#include "DeviceMatrixInternal.h"

namespace gui::screens
{
namespace device_matrix_detail
{

FolderTabsModel DeviceMatrixBody::tabsModel(const RectF& outer) const noexcept {
        return FolderTabsModel {
            .container = outer,
            .tabHeight = kTabH,
            .tabWidth = kTabW,
            .tabStripW = kTabStripW,
            .tabGap = kTabGap,
            .tabs = kMatrixTabs,
            .active = activeTab(),
            .pressed = pressedTab_,
        };
    }

RectF DeviceMatrixBody::tracksViewport(const RectF& body) const noexcept {
        const float h = std::max(kTrackRowH, body.bottom() - kTracksVpY - 8.0f);
        return {kTracksVpX, kTracksVpY, kTracksVpW, h};
    }

float DeviceMatrixBody::maxTracksScroll(const RectF& vp) const noexcept {
        return std::max(0.0f, kTrackScrollTotal - vp.h);
    }

float DeviceMatrixBody::clampedTracksScroll(const RectF& vp) const noexcept {
        const int raw = host_ != nullptr ? host_->state().deviceMatrixScroll : 0;
        return std::clamp(static_cast<float>(raw), 0.0f, maxTracksScroll(vp));
    }

void DeviceMatrixBody::ensureTrackRowVisible(int row0) noexcept {
        const RectF body = FolderTabs::bodyRect(tabsModel(activeContainer()));
        const RectF vp = tracksViewport(body);
        const float scroll = clampedTracksScroll(vp);
        const float rowTop = static_cast<float>(row0) * kTrackRowPitch;
        const float rowBot = rowTop + kTrackRowH;
        if (rowTop < scroll)
            setTracksScroll(rowTop, vp);
        else if (rowBot > scroll + vp.h)
            setTracksScroll(rowBot - vp.h, vp);
    }

RectF DeviceMatrixBody::outputsViewport(const RectF& body) const noexcept {
        const float h = std::max(kOutRowH, body.bottom() - kOutVpY - 8.0f);
        return {kOutLabelX, kOutVpY, 1232.0f, h};
    }

float DeviceMatrixBody::maxOutputsScroll(const RectF& vp) const noexcept {
        return std::max(0.0f, kOutScrollTotal - vp.h);
    }

void DeviceMatrixBody::ensureOutputRowVisible(int row0) noexcept {
        const RectF body = FolderTabs::bodyRect(tabsModel(activeContainer()));
        const RectF vp = outputsViewport(body);
        const float maxSc = maxOutputsScroll(vp);
        outputScroll_ = std::clamp(outputScroll_, 0.0f, maxSc);
        const float rowTop = static_cast<float>(row0) * kOutRowPitch;
        const float rowBot = rowTop + kOutRowH;
        if (rowTop < outputScroll_)
            outputScroll_ = std::clamp(rowTop, 0.0f, maxSc);
        else if (rowBot > outputScroll_ + vp.h)
            outputScroll_ = std::clamp(rowBot - vp.h, 0.0f, maxSc);
    }

int DeviceMatrixBody::assignMode(const DeviceMatrixView* mv) const noexcept {
        if (mv != nullptr)
            return mv->assignMode & 1;
        if (host_ != nullptr && host_->values().spec("routing.assign") != nullptr)
            return static_cast<int>(std::lround(host_->values().get("routing.assign", host_->state().trackScope()))) & 1;
        return 0;
    }

int DeviceMatrixBody::headphoneCue(const DeviceMatrixView* mv) const noexcept {
        if (mv != nullptr)
            return std::clamp<int>(mv->headphoneSource, 0, static_cast<int>(kOutputEnumNames.size()) - 1);
        if (host_ != nullptr && host_->values().spec("routing.headphone") != nullptr)
            return std::clamp(static_cast<int>(std::lround(host_->values().get("routing.headphone", host_->state().trackScope()))),
                              0, static_cast<int>(kOutputEnumNames.size()) - 1);
        return 0;
    }
} // namespace device_matrix_detail
} // namespace gui::screens
