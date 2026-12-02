// SELECT PLUGIN and SELECT EFFECT PLUGIN opened while the plug-in scan still runs (their view's `scanning`; else they
// open as a plain ListPopup): the list shows the scan's row, and once the view says the scan has finished it is built
// again from the view, so what the scan found appears without opening the list again. Otherwise the ListPopup it
// holds, unchanged (input, drawing, choice).
#pragma once

#include "gui/core/Popup.h"
#include "gui/widgets/ListPopup.h"

#include <functional>
#include <memory>
#include <string_view>
#include <utility>

namespace gui::popups
{
class ScanList final : public PopupWidget
{
public:
    using Make = std::function<ListRequest()>; // the list as the view gives it now
    using Scanning = std::function<bool()>;    // the view's scan still runs

    ScanList(Make make, Scanning scanning)
        : PopupWidget(PopupSpec::Kind::List), make_(std::move(make)), scanning_(std::move(scanning)),
          list_(std::make_unique<ListPopup>(make_())), waiting_(scanning_())
    {
    }
    RectF bounds() const noexcept override
    {
        sync();
        return list_->bounds();
    }
    void build(DrawList& dl, const UiContext& ctx) const override
    {
        refresh();
        sync();
        list_->build(dl, ctx);
    }
    bool dirty(double nowMs) const override { return refresh() || list_->dirty(nowMs); }
    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        refresh();
        sync();
        const bool used = list_->handle(e, ctx);
        closed = closed || list_->closed;
        return used;
    }
    bool textKey(TextKey k) override
    {
        const bool used = list_->textKey(k);
        closed = closed || list_->closed;
        return used;
    }
    bool text(std::string_view utf8) override
    {
        const bool used = list_->text(utf8);
        closed = closed || list_->closed;
        return used;
    }
    void cancel() override
    {
        list_->cancel();
        closed = true;
    }

private:
    // The scan has finished since the list was built: built again (it allocates once, as a list that opens). True when
    // it was.
    bool refresh() const
    {
        if (! waiting_ || scanning_())
            return false;
        waiting_ = false;
        list_ = std::make_unique<ListPopup>(make_());
        return true;
    }
    void sync() const // what the shell set on this popup, for the list it draws
    {
        list_->dx = dx;
        list_->dy = dy;
        list_->state = state;
        list_->host = host;
        list_->openedMs = openedMs;
        list_->closedMs = closedMs;
    }

    Make make_;
    Scanning scanning_;
    mutable std::unique_ptr<ListPopup> list_;
    mutable bool waiting_;
};
} // namespace gui::popups
