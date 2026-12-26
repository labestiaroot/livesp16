#pragma once

#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/widgets/ListPopup.h"

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <utility>

namespace gui::screens::arranger
{
class RackMaskPopup final : public PopupWidget
{
public:
    RackMaskPopup(ListRequest req, std::uint16_t rawMask, std::uint16_t effMask)
        : PopupWidget(PopupSpec::Kind::List), inner_(std::move(req)), raw_(rawMask), eff_(effMask)
    {
    }
    RectF bounds() const noexcept override
    {
        sync();
        return inner_.bounds();
    }
    std::string_view stripTitle() const override { return inner_.stripTitle(); }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        sync();
        inner_.build(dl, ctx);
        const auto b = inner_.bounds();
        const int first = inner_.firstVisibleRow();
        const int n = std::min(inner_.rowCount() - first, layout::listVisibleRows);
        for (int i = 0; i < n; ++i)
        {
            const int r = first + i;
            const bool active = r == 0
                                    ? (raw_ == 0xFFFFu)
                                    : (r == 1 ? (raw_ == 0u) : (r < 2 + base::kRacks && ((eff_ >> (r - 2)) & 1u) != 0));
            const std::string_view status = r < 2 ? (active ? "ON" : "") : (active ? "ON" : "OFF");
            if (! status.empty())
                dl.text(b.x + b.w * 0.5f, b.y + layout::popupTitleH + layout::rowH * (static_cast<float>(i) + 0.5f),
                        Align::Left, TextStyleId::Body, active ? ctx.palette.accent : ctx.palette.text2, status);
        }
    }
    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        sync();
        const bool u = inner_.handle(e, ctx);
        closed = inner_.closed;
        return u;
    }
    bool textKey(TextKey k) override
    {
        sync();
        const bool u = inner_.textKey(k);
        closed = inner_.closed;
        return u;
    }
    bool text(std::string_view s) override
    {
        sync();
        const bool u = inner_.text(s);
        closed = inner_.closed;
        return u;
    }
    void cancel() override
    {
        sync();
        inner_.cancel();
        closed = inner_.closed;
    }

private:
    void sync() const noexcept
    {
        inner_.state = state;
        inner_.host = host;
        inner_.dx = dx;
        inner_.dy = dy;
    }
    mutable ListPopup inner_;
    std::uint16_t raw_ = 0, eff_ = 0;
};
} // namespace gui::screens::arranger
