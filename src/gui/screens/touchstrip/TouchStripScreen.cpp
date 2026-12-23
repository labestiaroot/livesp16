// TOUCH STRIP SETTING (USER1 / USER2) (07-ui-design/screens/utility.md "Layout — TOUCH STRIP SETTING"; UI-331…333,
// UID-881…885 as constraints; RIB-004/006/011; v1 ui/screens/touchstrip/TouchStripScreen.cpp). Template rail+content,
// context bar menu (UTILITY lit), breadcrumb HOME › UTILITY › TOUCH STRIP SETTING (USER1). Rail DELETE; body:
// PanelTitle `USER1` + `n of 8 assigned`, the column header (# · PARAMETER · BOTTOM VALUE · TOP VALUE), the eight
// places
// (`MODULE › NAME`, BOTTOM, TOP, ›; an empty place says "— empty · push to assign"), and the StripPreview of the
// focused place. Strip tab `USER1 · n`, columns 1–2 BOTTOM VALUE / TOP VALUE of the focused place in the target
// parameter's range and format (disabled on an empty place).
//   - The rotary moves over the eight places (UI-331); past place 1 it reaches DELETE, past DELETE the places again.
//   - Push (or a tap on the focused place) opens SELECT PARAMETER (the popup layer's list of strip targets; choosing
//     assigns the target, NONE removes it). DELETE (disabled on an empty place) asks first (UI-332, UI-296) and removes
//     the item (the later items move up). Both name the place with "ribbon.selectPlace" first (Commands.md).
//   - Encoders 1–2: BOTTOM / TOP in the target's steps (coarse / SHIFT fine) over its range, written as the
//     ParamSource values ribbon.userBottom / ribbon.userTop (0–1) at scope set × 8 + place; BOTTOM may exceed TOP (an
//     inverted strip).
#include "gui/screens/touchstrip/TouchStripView.h"

#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/StripPreview.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace gui::screens
{
namespace touchstrip
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;

constexpr float kListX = 224, kListW = 808, kRowsY = 236, kRowH = 44;
constexpr int kLayerCount = 3;
constexpr std::array<std::string_view, kLayerCount> kLayerLabels{"TRACK", "RACK", "SEND"};
constexpr std::array<std::string_view, kLayerCount> kLayerTitles{
    "SELECT PARAMETER \xC2\xB7 TRACK", "SELECT PARAMETER \xC2\xB7 RACK", "SELECT PARAMETER \xC2\xB7 SEND"};
constexpr RectF layerPillRect(int i) noexcept
{
    return {596.0f + 88.0f * static_cast<float>(i), 152.0f, 80.0f, 44.0f};
}
static_assert(L::onGrid(layerPillRect(0)) && L::onGrid(layerPillRect(2)));

#define APP_PLACE(SET, N)                                                                                              \
    StripSpec                                                                                                          \
    {                                                                                                                  \
        "USER" #SET " \xC2\xB7 " #N,                                                                                   \
        {                                                                                                              \
            "ribbon.userBottom", "ribbon.userTop", "", "", "", ""                                                      \
        }                                                                                                              \
    }
constexpr StripSpec kPlaceStrips[2][kPlaces] = {{APP_PLACE(1, 1), APP_PLACE(1, 2), APP_PLACE(1, 3), APP_PLACE(1, 4),
                                                 APP_PLACE(1, 5), APP_PLACE(1, 6), APP_PLACE(1, 7), APP_PLACE(1, 8)},
                                                {APP_PLACE(2, 1), APP_PLACE(2, 2), APP_PLACE(2, 3), APP_PLACE(2, 4),
                                                 APP_PLACE(2, 5), APP_PLACE(2, 6), APP_PLACE(2, 7), APP_PLACE(2, 8)}};
#undef APP_PLACE

class TouchStripBody final : public Widget, public RailOwner, public StripOwner
{
public:
    TouchStripBody(const BodyArgs& a, int set) noexcept : host_(a.host), set_(set) { bind(); }
    RectF bounds() const noexcept override { return {kListX, L::contentTop, 1040, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        const auto& p = ctx.palette;
        int count = 0;
        for (int i = 0; i < kPlaces; ++i)
            count += hasTarget(i) ? 1 : 0;
        // PanelTitle (project.md): USER1, right "n of 8 assigned".
        dl.fill({kListX, 152, kListW, 48}, p.surface1, tk::radiusM);
        dl.fill({kListX, 192, kListW, 8}, p.surface1);
        draw::hline(dl, kListX, kListX + kListW, 200, p.border);
        dl.text(kListX + 24, 176, Align::Left, TextStyleId::Title, p.text1, set_ == 0 ? "USER1" : "USER2");
        if (const auto* v = view(); v != nullptr && v->scratchMode)
        {
            const std::string_view badge = v->scrubDirect ? "SCRATCH \xC2\xB7 DIRECT" : "SCRATCH \xC2\xB7 VELOCITY";
            const float textW =
                ctx.measure ? ctx.measure(TextStyleId::Caption, badge) : 8.0f * static_cast<float>(badge.size());
            const RectF pill{kListX + 128.0f, 164.0f, textW + 20.0f, 24.0f};
            dl.fill(pill, p.accentWeak, tk::radiusXs);
            dl.stroke(pill, p.accent, 1.0f, tk::radiusXs);
            dl.text(pill.x + pill.w * 0.5f, 176.0f, Align::Centre, TextStyleId::Caption, p.text1, badge);
        }
        for (int i = 0; i < kLayerCount; ++i)
        {
            const auto pill = layerPillRect(i);
            const bool active = i == layer_;
            dl.fill(pill, active ? p.accentWeak : p.surface2, tk::radiusXs);
            dl.stroke(pill, active ? p.accent : p.border, active ? 2.0f : 1.0f, tk::radiusXs);
            dl.text(pill.x + pill.w * 0.5f, pill.y + pill.h * 0.5f, Align::Centre, TextStyleId::Caption,
                    active ? p.text1 : p.text2, kLayerLabels[static_cast<std::size_t>(i)]);
        }
        char buf[32];
        std::snprintf(buf, sizeof buf, "%d of %d assigned", count, kPlaces);
        dl.text(kListX + kListW - 24, 176, Align::Right, TextStyleId::Body, p.text2, buf);
        dl.fill({kListX, 200, kListW, 36}, p.surface3);
        dl.text(kListX + 24, 218, Align::Left, TextStyleId::Caption, p.text2, "#");
        dl.text(kListX + 72, 218, Align::Left, TextStyleId::Caption, p.text2, "PARAMETER");
        dl.text(kListX + 520, 218, Align::Left, TextStyleId::Caption, p.text2, "BOTTOM VALUE");
        dl.text(kListX + 672, 218, Align::Left, TextStyleId::Caption, p.text2, "TOP VALUE");
        const bool bodyFocus = ctx.focus.focused < 0;
        for (int i = 0; i < kPlaces; ++i)
        {
            const RectF row{kListX, kRowsY + kRowH * static_cast<float>(i), kListW, kRowH};
            const float cy = row.y + kRowH / 2;
            dl.fill(row, i % 2 == 0 ? p.surface2 : p.surface1);
            const bool focused = bodyFocus && i == place_;
            if (focused)
            {
                dl.fill(row, p.accentWeak);
                dl.fill({row.x, row.y, 3, kRowH}, p.accent);
            }
            char n[4];
            std::snprintf(n, sizeof n, "%d", i + 1);
            dl.text(row.x + 28, cy, Align::Centre, TextStyleId::Body, p.text2, n);
            if (hasTarget(i))
            {
                const auto& pl = place(i);
                const std::string_view label =
                    pl.path.empty() ? std::string_view(pl.target) : std::string_view(pl.path);
                dl.text(row.x + 72, cy, Align::Left, focused ? TextStyleId::BodyStrong : TextStyleId::Body, p.text1,
                        label);
                formatPlaceValue(i, bottomOf(i), buf, sizeof buf);
                dl.text(row.x + 520, cy, Align::Left, TextStyleId::Body, focused ? p.text1 : p.text2, buf);
                formatPlaceValue(i, topOf(i), buf, sizeof buf);
                dl.text(row.x + 672, cy, Align::Left, TextStyleId::Body, focused ? p.text1 : p.text2, buf);
            }
            else
                dl.text(row.x + 72, cy, Align::Left, TextStyleId::Body, p.text3,
                        "\xE2\x80\x94 empty \xC2\xB7 push to assign");
            dl.text(row.x + kListW - 24, cy, Align::Centre, TextStyleId::Title, p.text3, "\xE2\x80\xBA");
        }
        // StripPreview of the focused place.
        StripPreviewModel pm;
        char top[24] = "\xE2\x80\x94", bottom[24] = "\xE2\x80\x94";
        if (hasTarget(place_))
        {
            formatPlaceValue(place_, topOf(place_), top, sizeof top);
            formatPlaceValue(place_, bottomOf(place_), bottom, sizeof bottom);
            pm.top01 = topOf(place_);
            pm.bottom01 = bottomOf(place_);
            pm.empty = false;
        }
        // The finger on the strip, whatever the strip's mode and whether the place has a target (hardware feedback:
        // the preview stayed dark while the strip was in PITCH mode or the place was empty).
        if (const auto* v = view(); v != nullptr && v->contact)
            pm.livePosition = v->position;
        shownContact_ = pm.livePosition >= 0;
        pm.topText = top;
        pm.bottomText = bottom;
        StripPreview::draw(dl, ctx, pm);
    }

    bool dirty(double) const override // the finger, and the frame after release
    {
        const auto* v = view();
        return (v != nullptr && v->contact) || shownContact_;
    }

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        if (host_ == nullptr)
            return false;
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (ctx.focus.focused >= 0)
                return false; // the rail holds the focus (DELETE): the shell moves it
            if (place_ == 0 && e.value < 0)
                return false; // past place 1: the rail (DELETE)
            place_ = std::clamp(place_ + e.value, 0, kPlaces - 1);
            bind();
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            openSelect();
            return true;
        }
        if (touch::isTouch(e))
        {
            const float x = touch::x(e), y = touch::y(e);
            if (! std::isfinite(x) || ! std::isfinite(y))
                return false;
            if (e.value == touch::kDown)
            {
                for (int i = 0; i < kLayerCount; ++i)
                    if (contains(layerPillRect(i), x, y))
                    {
                        touchScroll_.cancel();
                        touchPlace_ = -1;
                        layer_ = i;
                        return true;
                    }
                if (x < kListX || x >= kListX + kListW || y < kRowsY || y >= kRowsY + kPlaces * kRowH)
                    return false;
                touchScroll_.begin(y, kRowH);
                touchPlace_ = static_cast<int>((y - kRowsY) / kRowH);
                return true;
            }
            if (e.value == touch::kDrag)
            {
                if (! touchScroll_.active())
                    return false;
                const auto sr = touchScroll_.move(y, host_->state().shift);
                if (sr.dragging && sr.deltaRows != 0)
                {
                    ctx.focus.focused = -1;
                    place_ = std::clamp(place_ + sr.deltaRows, 0, kPlaces - 1);
                    bind();
                }
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (! touchScroll_.active())
                    return false;
                const auto sr = touchScroll_.end();
                const int i = touchPlace_;
                touchPlace_ = -1;
                if (sr.wasCleanTap && i >= 0 && i < kPlaces)
                {
                    ctx.focus.focused = -1;
                    if (i == place_)
                        openSelect(); // a tap on the focused place = push
                    place_ = i;
                    bind();
                }
                return true;
            }
        }
        return false;
    }

    // --- rail: DELETE ---
    bool railFocusEnter(int) override
    {
        return true; // past DELETE: the places
    }
    void railState(int, const RailItemSpec&, RailItemState& st) const override { st.disabled = ! hasTarget(place_); }
    bool railActivate(int, const RailItemSpec&, float, float) override
    {
        if (host_ == nullptr || ! hasTarget(place_))
            return true; // disabled on an empty place
        if (! host_->command({"ribbon.selectPlace", set_, place_}))
            return true;
        const auto* v = view();
        if (v == nullptr)
            return true;
        const int selSet = v->selectedSet & 1;
        const int selPlace = v->selectedPlace & (kPlaces - 1);
        if (v->user[static_cast<std::size_t>(selSet)][static_cast<std::size_t>(selPlace)].target.empty())
            return true;
        host_->open("utility.touchStrip.delete"); // "Remove FX1 › CUT OFF from USER1?" → ribbon.deleteItem
        return true;
    }

    // --- strip: BOTTOM / TOP VALUE in the target's format ---
    void stripColumn(int column, ParamColumnModel& c) const override
    {
        if (column > 1)
            return;
        if (! hasTarget(place_))
        {
            c.disabled = true;
            c.valueText = "\xE2\x80\x94";
            return;
        }
        const float v = column == 0 ? bottomOf(place_) : topOf(place_);
        c.value = v;
        formatPlaceValue(place_, v, colText_[column], sizeof colText_[column]);
        c.valueText = colText_[column];
        c.locked = false;
        c.disabled = false;
    }
    long long stripSteps(int column, const ColumnSpec&, bool fine) const override
    {
        if (column > 1)
            return -1;
        if (! hasTarget(place_))
            return 0;
        const auto& p = place(place_);
        if (p.kind == 0)
        {
            const auto* spec = targetOf(place_);
            if (spec == nullptr)
                return 0;
            const float step = fine ? spec->fineStep : spec->coarseStep; // BOTTOM / TOP step in the target's steps
            return step > 0 ? std::llround((spec->maxValue - spec->minValue) / step) : 0;
        }
        if (p.kind == 3)
            return 127;
        if (std::isfinite(p.minValue) && std::isfinite(p.maxValue) && p.maxValue > p.minValue &&
            (p.stepped || (p.flags & 2u) != 0))
            return std::llround(std::max(1.0, p.maxValue - p.minValue));
        return fine ? 1000 : 100;
    }
    bool stripTurn(int column, const ColumnSpec&, int detents, bool fine) override
    {
        if (column > 1)
            return false;
        if (! hasTarget(place_))
            return true; // disabled
        const auto& p = place(place_);
        double step = 0.0;
        if (p.kind == 0)
        {
            const auto* spec = targetOf(place_);
            if (spec == nullptr)
                return true;
            const double span = std::max(1e-6, static_cast<double>(spec->maxValue - spec->minValue));
            step = static_cast<double>(fine ? spec->fineStep : spec->coarseStep) / span * detents;
        }
        else if (p.kind == 3)
        {
            step = (1.0 / 127.0) * detents;
        }
        else if (std::isfinite(p.minValue) && std::isfinite(p.maxValue) && p.maxValue > p.minValue &&
                 (p.stepped || (p.flags & 2u) != 0))
        {
            const double span = std::max(1.0, p.maxValue - p.minValue);
            step = (1.0 / span) * detents;
        }
        else
        {
            step = (fine ? 0.001 : 0.01) * detents;
        }
        const auto key = column == 0 ? std::string_view("ribbon.userBottom") : std::string_view("ribbon.userTop");
        const double now = static_cast<double>(column == 0 ? bottomOf(place_) : topOf(place_));
        host_->values().set(key, scope(place_), static_cast<float>(std::clamp(now + step, 0.0, 1.0)));
        return true;
    }

private:
    const TouchStripView* view() const
    {
        return host_ != nullptr ? host_->viewAs<TouchStripView>(kTouchStripView) : nullptr;
    }
    const TouchStripView::Place& place(int i) const
    {
        static const TouchStripView::Place empty{}; // rt-ok: message thread
        const auto* v = view();
        if (v == nullptr)
            return empty;
        return v->user[static_cast<std::size_t>(set_ & 1)][static_cast<std::size_t>(std::clamp(i, 0, kPlaces - 1))];
    }
    std::uint16_t scope(int i) const noexcept { return static_cast<std::uint16_t>(set_ * kPlaces + i); }
    float bottomOf(int i) const { return host_->values().get("ribbon.userBottom", scope(i)); }
    float topOf(int i) const { return host_->values().get("ribbon.userTop", scope(i)); }
    bool hasTarget(int i) const
    {
        if (host_ == nullptr || i < 0 || i >= kPlaces)
            return false;
        const auto& p = place(i);
        if (p.target.empty())
            return false;
        if (p.kind == 0)
            return host_->values().spec(p.target) != nullptr;
        return p.kind <= 3;
    }
    const ColumnSpec* targetOf(int i) const
    {
        if (host_ == nullptr || i < 0 || i >= kPlaces)
            return nullptr;
        const auto& p = place(i);
        return p.kind == 0 && ! p.target.empty() ? host_->values().spec(p.target) : nullptr;
    }
    void formatPlaceValue(int i, float v01, char* buf, int n) const
    {
        if (n <= 0)
            return;
        buf[0] = 0;
        const auto& p = place(i);
        if (p.kind == 0)
        {
            if (const auto* spec = targetOf(i))
                format(*spec, p.target, v01, buf, n);
            return;
        }
        const double clamped = std::clamp(static_cast<double>(v01), 0.0, 1.0);
        if (p.kind == 3)
        {
            std::snprintf(buf, static_cast<std::size_t>(n), "%d", static_cast<int>(std::lround(clamped * 127.0)));
            return;
        }
        if (std::isfinite(p.minValue) && std::isfinite(p.maxValue) && p.maxValue > p.minValue)
        {
            const double span = p.maxValue - p.minValue;
            const double val = p.minValue + clamped * span;
            const bool isStepped = p.stepped || (p.flags & 2u) != 0;
            int len = isStepped ? std::snprintf(buf, static_cast<std::size_t>(n), "%lld",
                                                static_cast<long long>(std::llround(val)))
                                : std::snprintf(buf, static_cast<std::size_t>(n), span >= 100.0 ? "%.1f" : "%.2f", val);
            if (len < 0)
                buf[0] = 0, len = 0;
            if (! p.unit.empty() && len > 0 && len + 1 + static_cast<int>(p.unit.size()) < n)
                std::snprintf(buf + len, static_cast<std::size_t>(n - len), " %.*s", static_cast<int>(p.unit.size()),
                              p.unit.data());
            return;
        }
        std::snprintf(buf, static_cast<std::size_t>(n), "%.0f %%", clamped * 100.0);
    }
    // A normalised item value in the target's units and format ("0.0 st": the catalogue's unit after the value).
    static void format(const ColumnSpec& spec, std::string_view key, float v01, char* buf, int n)
    {
        const float v = spec.minValue + v01 * (spec.maxValue - spec.minValue);
        int len = spec.formatValue(spec.kind == ColumnSpec::Kind::Continuous ? v : std::round(v), buf, n);
        if (len <= 0)
            buf[0] = 0, len = 0;
        const auto* p = params::find(key);
        const std::string_view unit = p != nullptr ? p->unit : std::string_view();
        if (! unit.empty() && len > 0 && len + 1 + static_cast<int>(unit.size()) < n)
            std::snprintf(buf + len, static_cast<std::size_t>(n - len), " %.*s", static_cast<int>(unit.size()),
                          unit.data());
    }
    void bind()
    {
        if (host_ != nullptr)
            host_->bindStrip(&kPlaceStrips[set_ & 1][place_ & (kPlaces - 1)]);
    }
    void openSelect()
    {
        if (host_ == nullptr)
            return;
        host_->command({"ribbon.selectPlace", set_, place_});
        const auto* v = view();
        if (v != nullptr)
        {
            const int set = set_ & 1, place = place_ & (kPlaces - 1);
            const auto& current = v->user[static_cast<std::size_t>(set)][static_cast<std::size_t>(place)].target;
            const std::uint8_t wantedLayer = static_cast<std::uint8_t>(std::clamp(layer_, 0, kLayerCount - 1));
            ListRequest r;
            r.title = kLayerTitles[wantedLayer];
            r.grouped = true;
            r.items.push_back({"NONE", {}, {}, -1});
            r.current = -1;
            int playback = -1;
            for (std::size_t i = 0; i < v->targets.size(); ++i)
            {
                const auto& t = v->targets[i];
                if (t.layer != wantedLayer)
                    continue;
                r.items.push_back({t.label, t.group, {}, static_cast<int>(i)});
                if (! current.empty() && t.key == current)
                    r.current = static_cast<int>(r.items.size()) - 1;
                if (playback < 0 && t.group == "PLAYBACK")
                    playback = static_cast<int>(r.items.size()) - 1;
            }
            const int base = static_cast<int>(v->targets.size());
            for (std::size_t i = 0; i < v->extraTargets.size(); ++i)
            {
                const auto& t = v->extraTargets[i];
                if (t.layer != wantedLayer)
                    continue;
                r.items.push_back({t.label, t.group, {}, base + static_cast<int>(i)});
                if (! current.empty() && t.key == current)
                    r.current = static_cast<int>(r.items.size()) - 1;
            }
            if (r.current < 0)
                r.current =
                    current.empty() && playback >= 0 ? playback : (current.empty() && r.items.size() > 1 ? 1 : 0);
            ScreenHost* host = host_;
            r.onChoose = [host, set, place, base](int, const ListItem& it)
            {
                if (it.value < 0)
                    host->command({"ribbon.deleteItem", set, place});
                else if (it.value < base)
                    host->command({"ribbon.assignItem", set, place, it.value});
                else
                    host->command({"ribbon.assignExtra", set, place, it.value - base});
            };
            if (host_->showPopup(std::make_unique<ListPopup>(std::move(r))) != nullptr)
                return;
        }
        host_->open("utility.touchStrip.select"); // SELECT PARAMETER → ribbon.assignItem / ribbon.deleteItem
    }

    ScreenHost* host_;
    int set_ = 0, place_ = 0, layer_ = 0;
    mutable char colText_[2][24]{};
    mutable bool shownContact_ = false; // the last frame drew a finger (one more frame after release clears it)
    touch::TouchScroll touchScroll_{};
    int touchPlace_ = -1;
};

std::unique_ptr<Widget> makeTouchStrip(const ScreenSpec& s, const BodyArgs& a)
{
    return std::make_unique<TouchStripBody>(a, s.id == "utility.touchStrip.user2" ? 1 : 0);
}

constexpr RailItemSpec kStripRail[] = {{RailItemSpec::Kind::Button, "DELETE"}};
} // namespace
} // namespace touchstrip

void registerTouchStrip(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("TouchStripSetting", &touchstrip::makeTouchStrip);
    screens.add(ScreenSpec{.id = "utility.touchStrip.user1",
                           .title = "TOUCH STRIP SETTING (USER1)",
                           .parent = "utility.pads",
                           .body = BodyTemplate::RailContent,
                           .contextBar = ContextBarKind::Menu,
                           .rail = touchstrip::kStripRail,
                           .bodyComponent = "TouchStripSetting",
                           .strip = {"USER1", {"ribbon.userBottom", "ribbon.userTop", "", "", "", ""}}});
    screens.add(ScreenSpec{.id = "utility.touchStrip.user2",
                           .title = "TOUCH STRIP SETTING (USER2)",
                           .parent = "utility.pads",
                           .body = BodyTemplate::RailContent,
                           .contextBar = ContextBarKind::Menu,
                           .rail = touchstrip::kStripRail,
                           .bodyComponent = "TouchStripSetting",
                           .strip = {"USER2", {"ribbon.userBottom", "ribbon.userTop", "", "", "", ""}}});
}
} // namespace gui::screens
