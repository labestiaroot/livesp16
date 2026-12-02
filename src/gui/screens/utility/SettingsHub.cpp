// The UTILITY panel (Categories.h): the categories as icon tiles. It replaces v1's single long list.
//
// Layout (template full): PanelTitle 16, 152, 1248, 48 ("UTILITY"; right: "8 categories"). Below it, 4 × 2 tiles of
// 300 × 184 with 16 lpx gaps, from x 16, y 216. Each tile is surface-2 with radius L. It holds the icon (56 lpx,
// centred, y + 28), the title (Title, y + 118) and the summary (Caption, text-2, y + 150). The focused tile has the
// focus ring and an accent icon.
//
// Input: turn = the next or previous tile; SHIFT + turn = the tile above or below; push = open the focused tile's
// page; tap a tile = open it. The focused tile is remembered per host, so BACK from a category lands on its tile.
#include "gui/screens/utility/Categories.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <string>

namespace gui::screens::utility
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr int kColumns = 4;
constexpr float kX = 16, kTitleW = 1248, kGridY = 216, kTileW = 300, kGap = 16, kIcon = 56;
constexpr float kTileH = (L::contentBottom - 8 - kGridY - kGap) / 2; // two rows down to 8 above the content bottom
constexpr int kCount = static_cast<int>(std::size(kCategories));

std::map<const void*, int>& memory()
{
    static std::map<const void*, int> m; // rt-ok: message thread
    return m;
}

RectF tile(int i) noexcept
{
    const auto col = static_cast<float>(i % kColumns), row = static_cast<float>(i / kColumns);
    return {kX + col * (kTileW + kGap), kGridY + row * (kTileH + kGap), kTileW, kTileH};
}

class HubBody final : public Widget
{
public:
    HubBody(const ScreenSpec& screen, const BodyArgs& a) : host_(a.host), title_(screen.title)
    {
        if (host_ == nullptr)
            return;
        if (auto it = memory().find(host_); it != memory().end())
            focus_ = std::clamp(it->second, 0, kCount - 1);
    }
    ~HubBody() override
    {
        if (host_ != nullptr)
            memory()[host_] = focus_;
    }

    RectF bounds() const noexcept override { return {kX, L::contentTop, kTitleW, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        // PanelTitle, as the list pages draw it.
        dl.fill({kX, 152, kTitleW, 48}, p.surface2, tk::radiusM);
        dl.fill({kX, 192, kTitleW, 8}, p.surface2);
        draw::hline(dl, kX, kX + kTitleW, 200, p.border);
        dl.text(kX + 24, 176, Align::Left, TextStyleId::Title, p.text1, title_);
        note_.format("%d categories", kCount);
        dl.text(kX + kTitleW - 24, 176, Align::Right, TextStyleId::Body, p.text2, note_.view());
        for (int i = 0; i < kCount; ++i)
        {
            const auto& c = kCategories[static_cast<std::size_t>(i)];
            const auto r = tile(i);
            const bool focused = i == focus_;
            dl.fill(r, focused ? p.surface3 : p.surface2, tk::radiusL);
            if (focused)
                draw::focusRing(dl, p, r, tk::radiusL);
            const float cy = r.y + r.h / 2; // icon, title and summary centred as a block
            glyph::draw(dl, c.icon, r.x + (r.w - kIcon) / 2, cy - 64, kIcon, focused ? p.accent : p.text1);
            dl.text(r.x + r.w / 2, cy + 26, Align::Centre, TextStyleId::Title, p.text1, c.title);
            dl.text(r.x + r.w / 2, cy + 58, Align::Centre, TextStyleId::Caption, p.text2, c.summary);
        }
    }

    bool handle(const hal::ControlEvent& e, UiContext&) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            const int step = host_->state().shift ? kColumns : 1;
            focus_ = std::clamp(focus_ + e.value * step, 0, kCount - 1);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            openFocused();
            return true;
        }
        if (touch::isTouch(e) && e.value == touch::kDown)
        {
            const float x = touch::x(e), y = touch::y(e);
            for (int i = 0; i < kCount; ++i)
                if (const auto r = tile(i); x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
                {
                    focus_ = i;
                    openFocused();
                    return true;
                }
            return false;
        }
        return false;
    }

private:
    void openFocused()
    {
        memory()[host_] = focus_;
        host_->open(kCategories[static_cast<std::size_t>(focus_)].id);
    }

    ScreenHost* host_;
    std::string_view title_;
    int focus_ = 0;
    mutable FixedText<32> note_;
};
} // namespace

std::unique_ptr<Widget> makeSettingsHub(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<HubBody>(s, a);
}

void forgetHubFocus() noexcept
{
    memory().clear();
}
} // namespace gui::screens::utility
