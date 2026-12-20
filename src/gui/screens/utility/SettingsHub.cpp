// UTILITY 2-Pane Modal Hub (`utility`, PR-D2 D-16 / D-19): Left sidebar with the 8 categories (PLAYBACK / SYNC / MIDI /
// PADS / AUDIO / DISPLAY / SYSTEM / INFO), right pane displaying live interactive settings immediately via an embedded
// SettingsList pane. Zero extra click required; BACK cancels inline edit before closing the modal.
#include "gui/screens/utility/Categories.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <map>

namespace gui::screens::utility
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

// session memory lives in UiSessionMemory (per UiState).

ScreenSpec categorySpec(int idx) noexcept
{
    const auto& c = kCategories[static_cast<std::size_t>(std::clamp(idx, 0, kCategoryCount - 1))];
    return ScreenSpec {.id = c.id,
                       .title = c.title,
                       .parent = "utility",
                       .body = BodyTemplate::Full,
                       .contextBar = ContextBarKind::Menu,
                       .rail = {},
                       .bodyComponent = "SettingsList",
                       .strip = {c.title, {}},
                       .modal = true};
}

class HubBody final : public Widget, public LeaveGuard
{
public:
    HubBody(const ScreenSpec&, const BodyArgs& a) : args_(a), host_(a.host)
    {
        if (host_ != nullptr)
        {
            auto& mem = host_->state().sessionMemory.settingsHub;
            if (auto it = mem.find(host_); it != mem.end())
                active_ = std::clamp(it->second, 0, kCategoryCount - 1);
        }
        rebuildPane();
    }
    ~HubBody() override
    {
        if (host_ != nullptr)
            host_->state().sessionMemory.settingsHub[host_] = active_;
    }

    RectF bounds() const noexcept override { return kModalInner; }

    bool dirty(double nowMs) const override { return pane_ != nullptr && pane_->dirty(nowMs); }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        drawCategorySidebar(dl, ctx, active_);
        if (pane_ != nullptr)
            pane_->build(dl, ctx);
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn && host_->state().shift)
        {
            selectCategory(std::clamp(active_ + (e.value > 0 ? 1 : -1), 0, kCategoryCount - 1));
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            if (const int cat = hitCategorySidebar(x, y); cat >= 0)
            {
                selectCategory(cat);
                return true;
            }
        }
        return pane_ != nullptr && pane_->handle(e, ctx);
    }

    bool mayLeave(std::string_view target) override
    {
        if (auto* guard = dynamic_cast<LeaveGuard*>(pane_.get()); guard != nullptr)
            return guard->mayLeave(target);
        return true;
    }

private:
    void selectCategory(int idx)
    {
        idx = std::clamp(idx, 0, kCategoryCount - 1);
        if (idx == active_ && pane_ != nullptr)
            return;
        active_ = idx;
        if (host_ != nullptr)
            host_->state().sessionMemory.settingsHub[host_] = active_;
        rebuildPane();
    }

    void rebuildPane()
    {
        pane_ = makeSettingsPane(categorySpec(active_), args_, false);
    }

    BodyArgs args_;
    ScreenHost* host_;
    int active_ = 0;
    std::unique_ptr<Widget> pane_;
};
} // namespace

std::unique_ptr<Widget> makeSettingsHub(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<HubBody>(s, a);
}

void forgetHubFocus() noexcept
{
    // Nothing process-wide to forget: the remembered category lives in the session's UiSessionMemory.
}
} // namespace gui::screens::utility
