#include "DeviceMatrixInternal.h"

namespace gui::screens
{
namespace device_matrix_detail
{

DeviceMatrixBody::DeviceMatrixBody(const BodyArgs& a) noexcept : host_(a.host), baseBounds_(a.bounds.w > 0 ? a.bounds : RectF {16.0f, L::contentTop, 1248.0f, L::contentHCollapsed}) {
    }

RectF DeviceMatrixBody::bounds() const noexcept { return activeContainer(); }

void DeviceMatrixBody::build(DrawList& dl, const UiContext& ctx) const {
        if (host_ == nullptr)
            return;
        const auto* mv = matrixView();
        const RectF outer = activeContainer();
        const FolderTabsModel tabs = tabsModel(outer);
        FolderTabs::draw(dl, ctx, tabs);
        drawRightSlot(dl, ctx, mv);

        const RectF body = FolderTabs::bodyRect(tabs);
        switch (activeTab())
        {
        case 0:
            drawTracksTab(dl, ctx, body, mv);
            break;
        case 1:
            drawRacksTab(dl, ctx, body, mv);
            break;
        case 2:
            drawGlobalBusesTab(dl, ctx, body, mv);
            break;
        case 3:
            drawOutputsTab(dl, ctx, body, mv);
            break;
        default:
            break;
        }
    }

bool DeviceMatrixBody::dirty(double) const {
        if (host_ == nullptr)
            return false;
        const auto* mv = matrixView();
        const std::uint32_t ch = mv != nullptr ? mv->changes : 0;
        if (ch != paintedChanges_)
            return true;
        if (activeTab() == 2)
        {
            const auto& f = host_->feeds();
            if (f.send().db[0] > -120.0f || f.send().db[1] > -120.0f || f.sendB().db[0] > -120.0f ||
                f.sendB().db[1] > -120.0f || f.master().db[0] > -120.0f || f.master().db[1] > -120.0f)
                return true;
        }
        return false;
    }

bool DeviceMatrixBody::handle(const hal::ControlEvent& e, UiContext&) {
        if (host_ == nullptr)
            return false;

        // Hardware Pad 1..16 jumps directly to track/rack row on Tabs 0, 1, 3.
        if (e.kind == Kind::Press && e.control >= hal::Control::Pad1 && e.control <= hal::Control::Pad16)
        {
            const int idx0 = static_cast<int>(e.control) - static_cast<int>(hal::Control::Pad1);
            const int tab = activeTab();
            if (tab == 0)
            {
                host_->selectTrack(idx0 + 1);
                ensureTrackRowVisible(idx0);
                return true;
            }
            if (tab == 1)
            {
                selectRack(idx0);
                return true;
            }
            if (tab == 3)
            {
                if (outputLayer_ == 0)
                    selectRack(idx0);
                else
                    host_->selectTrack(idx0 + 1);
                ensureOutputRowVisible(idx0);
                return true;
            }
            return false;
        }

        // Physical Selector steps row focus (and scrolls smoothly into view).
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int tab = activeTab();
            if (tab == 0)
            {
                const int next = std::clamp(host_->state().selectedTrack + e.value, 1, kTracks);
                host_->selectTrack(next);
                ensureTrackRowVisible(next - 1);
                return true;
            }
            if (tab == 1)
            {
                const int cur = effectiveRack(matrixView());
                selectRack(std::clamp(cur + e.value, 0, kRacks - 1));
                return true;
            }
            if (tab == 3)
            {
                if (outputLayer_ == 0)
                {
                    const int next = std::clamp(effectiveRack(matrixView()) + e.value, 0, kRacks - 1);
                    selectRack(next);
                    ensureOutputRowVisible(next);
                }
                else
                {
                    const int next = std::clamp(host_->state().selectedTrack + e.value, 1, kTracks);
                    host_->selectTrack(next);
                    ensureOutputRowVisible(next - 1);
                }
                return true;
            }
            return false;
        }

        if (touch::isTouch(e))
            return handleTouch(e);
        return false;
    }

const DeviceMatrixView* DeviceMatrixBody::matrixView() const noexcept {
        return host_ != nullptr ? host_->viewAs<DeviceMatrixView>("device.matrix") : nullptr;
    }

int DeviceMatrixBody::activeTab() const noexcept {
        return host_ != nullptr ? std::clamp(host_->state().deviceMatrixTab, 0, 3) : 0;
    }

int DeviceMatrixBody::effectiveRack(const DeviceMatrixView* mv) const noexcept {
        if (mv != nullptr)
            return std::clamp(mv->selectedRack, 0, kRacks - 1);
        if (host_ != nullptr)
        {
            if (host_->state().deviceMatrixRack >= 0 && host_->state().deviceMatrixRack < kRacks)
                return host_->state().deviceMatrixRack;
            return host_->state().activeScene();
        }
        return 0;
    }

RectF DeviceMatrixBody::activeContainer() const noexcept {
        if (host_ != nullptr && host_->state().effectiveStepHeldMask() != 0)
            return {16.0f, L::contentTop, 1248.0f, L::contentH};
        return {16.0f, L::contentTop, 1248.0f, baseBounds_.h >= L::contentHCollapsed ? L::contentHCollapsed : L::contentH};
    }
} // namespace device_matrix_detail

std::unique_ptr<Widget> makeDeviceMatrix(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<device_matrix_detail::DeviceMatrixBody>(a);
}

void registerDeviceMatrix(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("DeviceMatrix", &makeDeviceMatrix);
    screens.add(ScreenSpec {.id = "device.matrix",
                            .title = "BUSES",
                            .parent = "home",
                            .body = BodyTemplate::Full,
                            .contextBar = ContextBarKind::Menu,
                            .rail = {},
                            .bodyComponent = "DeviceMatrix",
                            .strip = {"BUSES", {}}});
}
} // namespace gui::screens