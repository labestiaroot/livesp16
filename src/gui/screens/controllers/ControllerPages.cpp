// UTILITY › CONTROLLERS and UTILITY › KEYBOARD MAP (03-ui/screens.md UI-330, control-surface.md UI-120, UI-130;
// 07-ui-design/screens/utility.md "Sub-pages": the UTILITY list layout, UID-880; v1 ui/screens/controllers/
// ControllerPages.cpp). Screen ids `utility.controllers` / `utility.keyboardMap` (fixed); the UTILITY rows open them.
//
// CONTROLLERS: one header per MIDI input port the controller layer knows (connected, or remembered), then ROLE (AUTO /
// CONTROLLER / INSTRUMENT, UI-136), PROFILE (list popup), PAD CURVE, PAD THRESHOLD, PAD SENSITIVITY, FIXED VELOCITY,
// VELOCITY TEST (the last hit, live), PAD TRIM › (PAD 1…16, −20…+20 velocity) and MIDI LEARN › (move a control → its
// message is shown → pick the logical control → saved as the port's user profile).
// KEYBOARD MAP: one row per logical control with a key (UI-120 order), value = its key; push waits for a key
// ("Press a key…", Esc cancels; reserved keys refuse), SHIFT + push or CLEAR (ext.clear) = back to the default.
// Rotary = focus (value rows: push enters editing, the rotary steps the value, push leaves), touch = focus / activate.
//
// v2: the ports, the learn state and the key bindings are views (ControllersView.h); every change is a UiCommand of
// the controller layer and the two lists (PROFILE, LOGICAL CONTROL) are the popup layer's (Commands.md).
#include "gui/screens/controllers/ControllersView.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/theme/Draw.h"
#include "gui/widgets/ListRow.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace gui::screens
{
namespace controllers
{
namespace
{
namespace tk = ::gui::tokens;
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
constexpr float kX = 16, kW = 1248, kListY = 200, kRowH = 44;
constexpr int kVisible = static_cast<int>((L::contentBottom - kListY) / kRowH); // 9 rows
constexpr float kBarY = 204, kBarH = L::contentBottom - 4 - kBarY;              // the scrollbar's track

struct Row
{
    std::string label, value;
    bool header = false, opens = false, info = false, disabled = false;
    int id = 0;    // what the row does (page-specific)
    int port = -1; // CONTROLLERS: the port index
    int arg = 0;
};

// The UTILITY list layout shared by both pages: title band, rows, scrollbar, focus, editing, touch.
class ListPage : public Widget
{
public:
    ListPage(const BodyArgs& a, std::string title) : host_(a.host), title_(std::move(title)) {}
    RectF bounds() const noexcept override { return {kX, L::contentTop, kW, L::contentH}; }

    void build(DrawList& dl, const UiContext& ctx) const override
    {
        refresh(ctx.nowMs);
        const auto& p = ctx.palette;
        dl.fill({kX, 152, kW, 48}, p.surface1, tk::radiusM);
        dl.fill({kX, 192, kW, 8}, p.surface1);
        draw::hline(dl, kX, kX + kW, 200, p.border);
        dl.text(kX + 24, 176, Align::Left, TextStyleId::Title, p.text1, title_);
        dl.text(kX + kW - 24, 176, Align::Right, TextStyleId::Body, p.text2, subtitle_);
        const int n = std::min(static_cast<int>(rows_.size()) - first_, kVisible);
        for (int i = 0; i < n; ++i)
        {
            const auto& row = rows_[static_cast<std::size_t>(first_ + i)];
            ListRowModel m;
            m.label = row.label;
            m.value = row.value;
            m.zebra = first_ + i;
            m.header = row.header;
            m.disabled = row.disabled;
            m.focused = first_ + i == focus_ && ! row.disabled;
            m.editing = m.focused && editing_;
            m.opens = row.opens;
            m.valueX = 640;
            m.labelX = 40;
            ListRow::draw(dl, ctx, {kX, kListY + kRowH * static_cast<float>(i), kW - 8, kRowH}, m);
        }
        if (static_cast<int>(rows_.size()) > kVisible)
        {
            const float h = kBarH * kVisible / static_cast<float>(rows_.size());
            const float y = kBarY + (kBarH - h) * static_cast<float>(first_) /
                                        static_cast<float>(std::max(1, static_cast<int>(rows_.size()) - kVisible));
            dl.fill({1256, kBarY, 4, kBarH}, p.surface2, 2);
            dl.fill({1256, y, 4, h}, p.surface3, 2);
        }
    }
    bool dirty(double) const override { return true; } // live values (VELOCITY TEST, learn, capture)

    bool handle(const hal::ControlEvent& e, UiContext& ctx) override
    {
        refresh(ctx.nowMs);
        if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
        {
            if (editing_ && focus_ >= 0)
                step(rows_[static_cast<std::size_t>(focus_)], e.value);
            else
                move(e.value);
            return true;
        }
        if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
        {
            push(host_ != nullptr && host_->state().shift); // SHIFT is the shell's (UiState)
            return true;
        }
        if (e.control == hal::Control::ExtClear && e.kind == Kind::Press && focus_ >= 0)
        {
            push(true);
            return true;
        }
        if (touch::isTouch(e))
        {
            const float y = touch::y(e);
            if (! std::isfinite(y))
                return false;
            if (e.value == touch::kDown)
            {
                if (y < kListY)
                    return false;
                const double offset =
                    (static_cast<double>(y) - static_cast<double>(kListY)) / static_cast<double>(kRowH);
                if (! std::isfinite(offset) || offset < 0.0 || offset >= static_cast<double>(kVisible))
                    return false;
                const int i = first_ + static_cast<int>(offset);
                if (i < 0 || i >= static_cast<int>(rows_.size()) || rows_[static_cast<std::size_t>(i)].header ||
                    rows_[static_cast<std::size_t>(i)].disabled)
                    return false;
                touchScroll_.begin(y, kRowH);
                touchRow_ = i;
                return true;
            }
            if (e.value == touch::kDrag)
            {
                if (! touchScroll_.active())
                    return false;
                const bool shift = host_ != nullptr && host_->state().shift;
                const auto sr = touchScroll_.move(y, shift);
                if (sr.dragging && sr.deltaRows != 0)
                {
                    const int maxFirst = std::max(0, static_cast<int>(rows_.size()) - kVisible);
                    first_ = std::clamp(first_ + sr.deltaRows, 0, maxFirst);
                    manualScroll_ = true;
                }
                return true;
            }
            if (e.value == touch::kUp)
            {
                if (! touchScroll_.active())
                    return false;
                const auto sr = touchScroll_.end();
                const int i = touchRow_;
                touchRow_ = -1;
                if (sr.wasCleanTap && i >= 0 && i < static_cast<int>(rows_.size()) &&
                    ! rows_[static_cast<std::size_t>(i)].header && ! rows_[static_cast<std::size_t>(i)].disabled)
                {
                    manualScroll_ = false;
                    if (i == focus_)
                        push(false);
                    else
                    {
                        editing_ = false;
                        focus_ = i;
                    }
                }
                return true;
            }
        }
        return false;
    }

protected:
    // Rebuilds rows_ (keeps the focus on the same row index when possible). Called every frame and before input.
    virtual void refresh(double nowMs) const = 0;
    virtual void activate(Row& row, bool shift) = 0; // push on a non-value row (or a value row when no editing)
    virtual bool editable(const Row&) const { return false; }
    virtual void step(Row&, int) {}
    void fixFocus() const
    {
        if (rows_.empty())
        {
            focus_ = -1;
            first_ = 0;
            return;
        }
        focus_ = std::clamp(focus_, 0, static_cast<int>(rows_.size()) - 1);
        if (rows_[static_cast<std::size_t>(focus_)].header || rows_[static_cast<std::size_t>(focus_)].disabled)
        {
            int found = -1;
            for (std::size_t i = 0; i < rows_.size(); ++i)
                if (! rows_[i].header && ! rows_[i].disabled)
                {
                    found = static_cast<int>(i);
                    break;
                }
            focus_ = found;
        }
        if (! manualScroll_ && focus_ >= 0)
        {
            if (focus_ < first_ + 1)
                first_ = std::max(0, focus_ - 1);
            if (focus_ > first_ + kVisible - 2)
                first_ = std::max(0, std::min(focus_ - kVisible + 2, static_cast<int>(rows_.size()) - kVisible));
        }
        first_ = std::clamp(first_, 0, std::max(0, static_cast<int>(rows_.size()) - kVisible));
    }
    void move(int detents)
    {
        manualScroll_ = false;
        int f = focus_;
        for (int k = 0; k < std::abs(detents); ++k)
        {
            int next = f + (detents > 0 ? 1 : -1);
            while (next >= 0 && next < static_cast<int>(rows_.size()) &&
                   (rows_[static_cast<std::size_t>(next)].header || rows_[static_cast<std::size_t>(next)].disabled))
                next += detents > 0 ? 1 : -1;
            if (next < 0 || next >= static_cast<int>(rows_.size()))
                break;
            f = next;
        }
        focus_ = f;
        fixFocus();
    }
    void push(bool shift)
    {
        if (focus_ < 0 || focus_ >= static_cast<int>(rows_.size()))
            return;
        auto& row = rows_[static_cast<std::size_t>(focus_)];
        if (row.header || row.disabled)
            return;
        if (! shift && editable(row))
        {
            editing_ = ! editing_;
            return;
        }
        editing_ = false;
        activate(row, shift);
    }
    bool command(std::string_view id, int a = 0, int b = 0, int c = 0) const
    {
        return host_ != nullptr && host_->command({id, a, b, c});
    }

    ScreenHost* host_;
    std::string title_;
    mutable std::string subtitle_;
    mutable std::vector<Row> rows_;
    mutable int focus_ = 0, first_ = 0;
    mutable bool manualScroll_ = false;
    bool editing_ = false;
    touch::TouchScroll touchScroll_{};
    int touchRow_ = -1;
};

// ---- CONTROLLERS ----

constexpr std::string_view kCurves[] = {"HARD 3", "HARD 2", "HARD 1", "LINEAR", "SOFT 1", "SOFT 2", "SOFT 3", "FIXED"};
constexpr int kCurveCount = static_cast<int>(std::size(kCurves));

enum RowId
{
    kReturn = 100,
    kRole = 1,
    kProfile,
    kCurve,
    kThreshold,
    kSensitivity,
    kFixed,
    kVelocity,
    kTrim,
    kLearn,
    kTrimPad,
    kLearnInfo,
    kLearnPick,
    kNone
};

class ControllersBody final : public ListPage
{
public:
    explicit ControllersBody(const BodyArgs& a) : ListPage(a, "CONTROLLERS") {}
    ~ControllersBody() override
    {
        if (mode_ == Mode::Learn) // leaving the page (BACK, HOME) ends MIDI learn
            command("controllers.cancelLearn");
    }

protected:
    const ControllersView* view() const
    {
        return host_ != nullptr ? host_->viewAs<ControllersView>(kControllersView) : nullptr;
    }
    const std::vector<ControllerPort>& ports() const
    {
        static const std::vector<ControllerPort> none; // rt-ok: message thread
        const auto* v = view();
        return v != nullptr ? v->ports : none;
    }

    void refresh(double) const override
    {
        const auto* v = view();
        const auto& ps = ports();
        rows_.clear();
        char buf[64];
        if (mode_ == Mode::Trim && trimPort_ < static_cast<int>(ps.size()))
        {
            const auto& pt = ps[static_cast<std::size_t>(trimPort_)];
            subtitle_ = "PAD TRIM \xE2\x80\xBA " + pt.name;
            rows_.push_back({"\xE2\x80\xB9 CONTROLLERS", "", false, false, false, false, kReturn});
            for (int i = 0; i < base::kPads; ++i)
            {
                std::snprintf(buf, sizeof buf, "%+d", pt.trim[static_cast<std::size_t>(i)]);
                rows_.push_back(
                    {"PAD " + std::to_string(i + 1), buf, false, false, false, false, kTrimPad, trimPort_, i});
            }
            fixFocus();
            return;
        }
        if (mode_ == Mode::Learn)
        {
            const auto st = v != nullptr ? v->learn : ControllersView::Learn::Idle;
            subtitle_ = "MIDI LEARN \xE2\x80\xBA " + (v != nullptr ? v->learnPort : std::string());
            rows_.push_back({"\xE2\x80\xB9 CONTROLLERS", "", false, false, false, false, kReturn});
            const std::string what = st == ControllersView::Learn::Captured && v != nullptr && ! v->learnedText.empty()
                                         ? v->learnedText
                                         : std::string("\xE2\x80\x94");
            rows_.push_back({"MESSAGE", st == ControllersView::Learn::Waiting ? "Move a control\xE2\x80\xA6" : what,
                             false, false, true, false, kLearnInfo});
            const bool learnReady =
                st == ControllersView::Learn::Captured && v != nullptr && ! v->logicalControls.empty();
            rows_.push_back({"LOGICAL CONTROL", learnReady ? "push to choose" : "\xE2\x80\x94", false, learnReady,
                             false, ! learnReady, kLearnPick});
            if (st == ControllersView::Learn::Captured && lastLearn_ != st)
                focus_ = 2; // a message arrived: on to LOGICAL CONTROL
            lastLearn_ = st;
            fixFocus();
            return;
        }
        subtitle_ = std::to_string(v != nullptr ? v->connected : 0) + " connected";
        if (ps.empty())
            rows_.push_back({"No MIDI input ports", "", false, false, true, true, kNone});
        for (std::size_t i = 0; i < ps.size(); ++i)
        {
            const auto& pt = ps[i];
            const int pi = static_cast<int>(i);
            using Role = ControllerPort::Role;
            rows_.push_back(
                {pt.name + (pt.connected ? "" : "  (not connected)"), "", true, false, false, false, kNone, pi});
            rows_.push_back({"ROLE",
                             std::string(pt.role == Role::Auto         ? "AUTO"
                                         : pt.role == Role::Controller ? "CONTROLLER"
                                                                       : "INSTRUMENT") +
                                 (pt.role == Role::Auto ? (pt.controller ? " (CONTROLLER)" : " (INSTRUMENT)") : ""),
                             false, false, false, false, kRole, pi});
            const bool hasProfileSubject = v != nullptr && pi >= 0 && pi < static_cast<int>(ps.size());
            rows_.push_back({"PROFILE", pt.profileName + (pt.profileAuto ? " (AUTO)" : ""), false, hasProfileSubject,
                             false, ! hasProfileSubject, kProfile, pi});
            const auto curve = static_cast<std::size_t>(std::clamp(pt.curve, 0, kCurveCount - 1));
            rows_.push_back({"PAD CURVE", std::string(kCurves[curve]), false, false, false, false, kCurve, pi});
            rows_.push_back(
                {"PAD THRESHOLD", std::to_string(pt.threshold), false, false, false, false, kThreshold, pi});
            rows_.push_back(
                {"PAD SENSITIVITY", std::to_string(pt.sensitivity), false, false, false, false, kSensitivity, pi});
            rows_.push_back(
                {"FIXED VELOCITY", std::to_string(pt.fixedVelocity), false, false, false, false, kFixed, pi});
            rows_.push_back(
                {"VELOCITY TEST",
                 pt.controller && pt.lastVelocity > 0 ? std::to_string(pt.lastVelocity) : std::string("\xE2\x80\x94"),
                 false, false, true, false, kVelocity, pi});
            rows_.push_back({"PAD TRIM", "", false, true, false, false, kTrim, pi});
            rows_.push_back({"MIDI LEARN", pt.connected && pt.controller ? "" : "connect as a controller", false, true,
                             false, false, kLearn, pi});
        }
        fixFocus();
    }

    bool editable(const Row& r) const override
    {
        return r.id == kCurve || r.id == kThreshold || r.id == kSensitivity || r.id == kFixed || r.id == kTrimPad;
    }

    void step(Row& row, int d) override
    {
        const auto& ps = ports();
        if (row.port < 0 || row.port >= static_cast<int>(ps.size()))
            return;
        const auto& pt = ps[static_cast<std::size_t>(row.port)];
        switch (row.id)
        {
        case kCurve:
            command("controllers.setCurve", row.port, std::clamp(pt.curve + d, 0, kCurveCount - 1));
            break;
        case kThreshold:
            command("controllers.setThreshold", row.port, std::clamp(pt.threshold + d, 1, base::kPads));
            break;
        case kSensitivity:
            command("controllers.setSensitivity", row.port, std::clamp(pt.sensitivity + d, 1, base::kPads));
            break;
        case kFixed:
            command("controllers.setFixedVelocity", row.port, std::clamp(pt.fixedVelocity + d, 1, 127));
            break;
        case kTrimPad:
            command("controllers.setTrim", row.port, row.arg,
                    std::clamp(pt.trim[static_cast<std::size_t>(row.arg & (base::kPads - 1))] + d, -20, 20));
            break;
        default:
            break;
        }
    }

    void activate(Row& row, bool) override
    {
        const auto* v = view();
        if (row.id == kReturn)
        {
            back();
            return;
        }
        if (row.id == kLearnPick && v != nullptr && v->learn == ControllersView::Learn::Captured)
        {
            if (host_ != nullptr)
                host_->open("utility.controllers.learnControl"); // LOGICAL CONTROL (the popup layer's list)
            return;
        }
        const auto& ps = ports();
        if (row.port < 0 || row.port >= static_cast<int>(ps.size()))
            return;
        const auto& pt = ps[static_cast<std::size_t>(row.port)];
        using Role = ControllerPort::Role;
        switch (row.id)
        {
        case kRole:
            command("controllers.setRole", row.port,
                    static_cast<int>(pt.role == Role::Auto         ? Role::Controller
                                     : pt.role == Role::Controller ? Role::Instrument
                                                                   : Role::Auto));
            break;
        case kProfile:
            if (host_ == nullptr || ! command("controllers.selectPort", row.port))
                break;
            if (const auto* cv = view();
                cv == nullptr || cv->selectedPort < 0 || cv->selectedPort >= static_cast<int>(cv->ports.size()))
                break;
            host_->open("utility.controllers.profile"); // PROFILE (the popup layer's list)
            break;
        case kTrim:
            mode_ = Mode::Trim;
            trimPort_ = row.port;
            focus_ = 1;
            first_ = 0;
            break;
        case kLearn:
            if (command("controllers.startLearn", row.port))
            {
                mode_ = Mode::Learn;
                focus_ = 1;
                first_ = 0;
            }
            break;
        default:
            break;
        }
    }

    bool back()
    {
        if (mode_ == Mode::List)
            return false;
        if (mode_ == Mode::Learn)
            command("controllers.cancelLearn");
        mode_ = Mode::List;
        focus_ = 0;
        first_ = 0;
        return true;
    }

private:
    enum class Mode
    {
        List,
        Trim,
        Learn
    };
    mutable ControllersView::Learn lastLearn_ = ControllersView::Learn::Idle;
    Mode mode_ = Mode::List;
    int trimPort_ = 0;
};

// ---- KEYBOARD MAP ----

class KeyboardMapBody final : public ListPage
{
public:
    explicit KeyboardMapBody(const BodyArgs& a) : ListPage(a, "KEYBOARD MAP") {}
    ~KeyboardMapBody() override
    {
        if (const auto* v = view(); v != nullptr && v->capturing >= 0)
            command("keyboard.cancel"); // leaving the page ends the capture
    }

protected:
    const KeyboardMapView* view() const
    {
        return host_ != nullptr ? host_->viewAs<KeyboardMapView>(kKeyboardMapView) : nullptr;
    }
    void refresh(double) const override
    {
        const auto* v = view();
        rows_.clear();
        subtitle_ = std::to_string(v != nullptr ? v->changed : 0) + " changed";
        if (v != nullptr)
            for (std::size_t i = 0; i < v->rows.size(); ++i)
                rows_.push_back(
                    {std::string(v->rows[i].control),
                     v->capturing == static_cast<int>(i) ? std::string("Press a key\xE2\x80\xA6") : v->rows[i].key,
                     false, false, false, false, 1, -1, static_cast<int>(i)});
        fixFocus();
    }
    void activate(Row& row, bool shift) override { command(shift ? "keyboard.reset" : "keyboard.capture", row.arg); }
};

std::unique_ptr<Widget> makeControllers(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<ControllersBody>(a);
}
std::unique_ptr<Widget> makeKeyboardMap(const ScreenSpec&, const BodyArgs& a)
{
    return std::make_unique<KeyboardMapBody>(a);
}
} // namespace
} // namespace controllers

void registerControllers(ScreenRegistry& screens, BodyRegistry& bodies)
{
    bodies.add("ControllersPage", &controllers::makeControllers);
    bodies.add("KeyboardMapPage", &controllers::makeKeyboardMap);
    screens.add(ScreenSpec{.id = "utility.controllers",
                           .title = "CONTROLLERS",
                           .parent = "utility.midi",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "ControllersPage",
                           .strip = {"CONTROLLERS", {}}});
    screens.add(ScreenSpec{.id = "utility.keyboardMap",
                           .title = "KEYBOARD MAP",
                           .parent = "utility.system",
                           .body = BodyTemplate::Full,
                           .contextBar = ContextBarKind::Menu,
                           .rail = {},
                           .bodyComponent = "KeyboardMapPage",
                           .strip = {"KEYBOARD MAP", {}}});
}
} // namespace gui::screens
