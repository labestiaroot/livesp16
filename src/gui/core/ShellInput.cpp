#include "gui/core/ShellInternal.h"

#include "gui/core/Touch.h"
#include "gui/widgets/PresetBrowser.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>

namespace gui
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
using hal::Control;
using namespace shell_detail;
} // namespace

// --- input -----------------------------------------------------------------------------------------------------------
void Shell::moveRailFocus(int d)
{
    const int n = static_cast<int>(rail_.size());
    int first = -1, last = -1;
    for (int i = 0; i < n; ++i)
        if (railFocusable(i))
        {
            first = first < 0 ? i : first;
            last = i;
        }
    if (first < 0 || d == 0)
        return;
    if (focus_.focused < 0)
    {
        focus_.focused = d > 0 ? first : last;
        return;
    }
    // Holes are skipped; past the last item a RailOwner body may take the focus (its first element).
    const int step = d > 0 ? 1 : -1;
    int i = focus_.focused;
    for (int k = 0; k < std::abs(d); ++k)
    {
        int next = i + step;
        while (next >= 0 && next < n && ! railFocusable(next))
            next += step;
        if (next < 0 || next >= n)
        {
            if (step > 0 && railOwner_ != nullptr && railOwner_->railFocusEnter(std::abs(d) - k))
            {
                focus_.focused = -1;
                return;
            }
            break;
        }
        i = next;
    }
    focus_.focused = i;
}

void Shell::activateRail(int i, float x, float y)
{
    if (! railFocusable(i))
        return;
    const auto& spec = *rail_[static_cast<std::size_t>(i)].spec();
    focus_.focused = i;
    const auto key = spec.binds;
    const auto* p = key.empty() || values_ == nullptr ? nullptr : values_->spec(key);
    log("INPUT rail %.*s", static_cast<int>(spec.label.size()), spec.label.data());
    if (railOwner_ != nullptr && railOwner_->railActivate(i, spec, x, y))
        return; // the screen's own action (RailOwner)
    const auto scope = state_.trackScope();
    switch (spec.kind)
    {
    case RailItemSpec::Kind::Button:
        if (! spec.opens.empty())
            open(spec.opens);
        break;
    case RailItemSpec::Kind::Toggle:
        if (p != nullptr)
            values_->set(key, scope, values_->get(key, scope) >= 0.5f ? p->minValue : p->maxValue);
        else if (! spec.opens.empty())
            open(spec.opens);
        break;
    case RailItemSpec::Kind::Option:
        if (! spec.opens.empty())
            open(spec.opens);
        else if (p != nullptr && p->kind == ColumnSpec::Kind::Enum)
            presentEnum(key, scope);
        break;
    }
}

void Shell::contextAction(ContextBar::Item item)
{
    if (item == ContextBar::None || item == ContextBar::Position)
        return; // DD-P1-07: Position (BAR:BEAT:STEP) is pure display, never emits pressed feedback
    auto cb = contextBar_.model();
    cb.pressed = item;
    contextBar_.set(cb);
    pressedAtMs_ = nowMs_;
    const auto current = nav_.current().id;
    switch (item)
    {
    case ContextBar::SlotA:
        if (cb.back)
            back();
        else
            open(kProject);
        break;
    case ContextBar::Bpm:
    case ContextBar::Quantize:
        open(kBpmQuantize);
        break;
    case ContextBar::PatternScope:
        if (! command({cmd::kPatternCycleScope, 0}))
        {
            state_.patternScope = (state_.patternScope + 1) % 3;
            changedSinceFrame_ = true;
        }
        break;
    case ContextBar::Mixer:
        if (current != kMixer)
            open(kMixer);
        break;
    case ContextBar::Buses:
        if (screens_.find(kDeviceMatrix) != nullptr)
        {
            if (current != kDeviceMatrix)
                open(kDeviceMatrix);
        }
        else if (! command({cmd::kDevicesOpen, 0}))
            open(kDeviceFx);
        break;
    case ContextBar::Song:
        if (current != kArranger)
            open(kArranger);
        break;
    case ContextBar::XyFx:
        if (current != "xyfx")
            open("xyfx");
        break;
    case ContextBar::Utility:
        if (current != kUtility)
            open(kUtility);
        break;
    case ContextBar::TrackType:
        open(kTrackType);
        break;
    case ContextBar::PresetCard:
    case ContextBar::PresetPrev:
    case ContextBar::PresetNext:
        if (auto* src = presetOwner_ != nullptr ? presetOwner_->presetSource() : nullptr; src != nullptr)
        {
            if (item == ContextBar::PresetCard)
                openPresetBrowser(*this, src);
            else
                stepPreset(*this, *src, item == ContextBar::PresetNext ? 1 : -1);
        }
        break;
    case ContextBar::Bypass: // UI-221: a mode toggle, not a parameter
        state_.bypassMode = ! state_.bypassMode;
        log("INPUT bypass mode %s", state_.bypassMode ? "on" : "off");
        break;
    default:
        break;
    }
}

void Shell::updateStripDragOverlay(float x, float y)
{
    if (dragColumn_ < 0 || dragColumn_ >= base::kKnobs)
        return;
    const auto colIdx = static_cast<std::size_t>(dragColumn_);
    const auto* spec = bound_[colIdx];
    if (spec == nullptr)
        return;
    const auto& col = strip_.model().columns[colIdx];
    if (col.disabled || col.readOnly)
        return;
    char buf[32]{};
    const int len = std::clamp(spec->formatValue(col.value, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1);
    touch::TouchOverlayState ov{};
    ov.active = true;
    ov.fingerX = x;
    ov.fingerY = y;
    ov.phase = touch::GesturePhase::Dragging;
    ov.targetRect = L::column(dragColumn_);
    ov.setText(spec->label, std::string_view(buf, static_cast<std::size_t>(len)));
    setTouchOverlay(ov);
}

void Shell::handleTouch(const hal::ControlEvent& e, UiContext& ctx)
{
    float x = touch::x(e), y = touch::y(e);
    if (! std::isfinite(x) || ! std::isfinite(y))
        return;                       // NaN/Inf touch coordinates are rejected (no layout or strip arithmetic on them)
    x = std::clamp(x, 0.0f, 1280.0f); // lint-ok: the canvas size
    y = std::clamp(y, 0.0f, 768.0f);  // lint-ok: the canvas size
    if (e.value == touch::kDrag)
    {
        ++touchDrags_;
        if (dragColumn_ >= 0) // vertical drag on a column = turning, 8 lpx per detent (UI-123), SHIFT = 10x fine
        {
            const float pixels = (dragY_ - y) / touch::kToCanvas; // logical px; ±1e-3 absorbs the ×1.6 rounding
            const int detents = static_cast<int>(pixels / 8 + (pixels > 0 ? 1e-3f : -1e-3f));
            if (detents != 0 || std::fabs(y - dragStartY_) >= touch::kDragThresholdLpx ||
                std::fabs(x - dragStartX_) >= touch::kDragThresholdLpx)
                stripDragged_ = true;
            if (detents != 0)
            {
                updateStripModel(nowMs_);
                turnEncoder(dragColumn_, detents, nowMs_);
                updateStripModel(nowMs_);
                dragY_ -= static_cast<float>(detents) * 8 * touch::kToCanvas;
                updateStripDragOverlay(x, y);
            }
            else if (touchOverlay_.active || std::fabs(y - dragStartY_) >= touch::kDragThresholdLpx)
            {
                updateStripModel(nowMs_);
                updateStripDragOverlay(x, y);
            }
            return;
        }
        if (touchOwner_ == TouchOwner::Strip)
            return;                                   // sticky pointer capture keeps strip drags off the body
        if (touchOwner_ == TouchOwner::Body && body_) // sticky pointer capture: body follows finger even outside bounds
            body_->handle(e, ctx);
        return;
    }
    if (e.value == touch::kUp)
    {
        static constexpr const char* owners[] = {"none", "frame", "strip", "body"};
        if (touchDrags_ > 0)
            log("INPUT touch up %.0f,%.0f (%s, %d drags%s)", static_cast<double>(x), static_cast<double>(y),
                owners[static_cast<int>(touchOwner_)], touchDrags_, dragColumn_ >= 0 ? ", column" : "");
        const TouchOwner prevOwner = touchOwner_;
        const int tapColumn = dragColumn_;
        const bool wasCleanStripTap = (touchOwner_ == TouchOwner::Strip && tapColumn >= 0 && ! stripDragged_);
        touchDrags_ = 0;
        dragColumn_ = -1;
        stripDragged_ = false;
        touchOwner_ = TouchOwner::None;
        clearTouchOverlay();
        if (wasCleanStripTap && state_.effectiveStepHeldMask() != 0)
        {
            updateStripModel(nowMs_);
            cycleColumnLockMode(tapColumn, nowMs_);
            return;
        }
        if ((prevOwner == TouchOwner::Body || prevOwner == TouchOwner::None) && body_)
            body_->handle(e, ctx);
        return;
    }
    if (e.value != touch::kDown)
        return;
    touchOwner_ = TouchOwner::Frame;
    touchY_ = y;
    dragStartX_ = x;
    dragStartY_ = y;
    touchDrags_ = 0;
    dragColumn_ = -1;
    stripDragged_ = false;
    if (y < L::statusH)
    {
        if (cautionCount_ > 0 && x >= L::notifyX0 && x < L::notifyX1)
        {
            showCautions();
            return;
        }
        if (statusRow_.hitDsp(x, y, measure_))
        {
            if (nav_.current().id != "utility.info")
                open("utility.info");
            return;
        }
        const int crumb = statusRow_.hitBreadcrumb(x, y, measure_);
        const auto path = nav_.path();
        if (crumb >= 0 && static_cast<std::size_t>(crumb + 1) < path.size())
        {
            if (crumb == 0 && path[0] == Navigator::kRoot)
                home();
            else
                open(path[static_cast<std::size_t>(crumb)]);
            return;
        }
        if (! nav_.current().modal)
            return;
    }
    if (! stripCollapsed() && y >= L::stripY)
    {
        touchOwner_ = TouchOwner::Strip;
        dragColumn_ = strip_.columnAt(x, y);
        dragY_ = y;
        dragStartX_ = x;
        dragStartY_ = y;
        stripDragged_ = false;
        if (dragColumn_ >= 0 && dragColumn_ < base::kKnobs)
        {
            touchedMs_[static_cast<std::size_t>(dragColumn_)] = nowMs_;
            strip_.lastTouchMs = nowMs_;
        }
        return;
    }
    if (nav_.current().modal)
    {
        const RectF mr = activeModalRect();
        if (! contains(mr, x, y))
        {
            back();
            return; // tap outside floating modal closes safely via back() (no click-through to dimmed chrome)
        }
        if (y < mr.y + L::modalTitleH)
        {
            if (x >= mr.x + mr.w - 28 - L::rowH / 2 && x < mr.x + mr.w)
                back();
            return; // absorb title-bar taps inside modal so ContextBar behind L::modalPanel is never hit
        }
    }
    else if (y >= L::contextY && y < L::bodyY)
    {
        contextAction(contextBar_.hit(x, y));
        return;
    }
    for (int i = 0; i < static_cast<int>(rail_.size()); ++i)
        if (railFocusable(i) && contains(railRect(i), x, y))
        {
            activateRail(i, x, y); // buttons, toggles and selectors act on the first tap (UID-155)
            return;
        }
    if (body_ && (y >= L::bodyY || nav_.current().modal))
    {
        if (focus_.focused >= 0 && ! rail_.empty())
            focus_.focused = -1;
        touchOwner_ = TouchOwner::Body;
        body_->handle(e, ctx);
    }
}

bool Shell::jumpKey(Control c)
{
    std::string_view target = jumpTarget(c, state_.shift);
    if (c == Control::ExtBrowse)
    {
        // BROWSE of the selected track (UI-403); a track that has no BROWSE (THRU, MIDI) opens its TRACK MENU.
        const bool sample = values_ == nullptr || values_->spec("track.type") == nullptr ||
                            std::lround(values_->get("track.type", state_.trackScope())) == 0;
        target = sample ? std::string_view("track.browse") : std::string_view("track.menu");
    }
    if (target.empty())
        return false;
    const auto name = hal::nameOf(c);
    log("INPUT key %s%.*s -> %.*s", state_.shift ? "shift+" : "", static_cast<int>(name.size()), name.data(),
        static_cast<int>(target.size()), target.data());
    if (nav_.current().id != target)
        open(target);
    else
        dismissAll(); // the screen is already shown: the key still closes its popups (as HOME does)
    return true;
}

bool Shell::toggleRailFocus()
{
    // SHIFT + sel.push moves the one focus (UID-150) between a screen's body and its rail.
    if (! body_)
        return false;
    int first = -1;
    for (int i = 0; i < static_cast<int>(rail_.size()) && first < 0; ++i)
        first = railFocusable(i) ? i : -1;
    if (first < 0)
        return false;
    focus_.focused = focus_.focused >= 0 ? -1 : first;
    log("INPUT rail focus %s", focus_.focused >= 0 ? "on" : "off");
    return true;
}

void Shell::dispatch(const hal::ControlEvent& e, double nowMs)
{
    nowMs_ = std::max(nowMs_, nowMs);
    if (nav_.changes() != seenChanges_)
        enterScreen(nowMs_);
    if (! nav_.hasCurrent())
        return;
    changedSinceFrame_ = true;
    interruptAnimations();
    eraseClosedPopups();
    auto ctx = context(theme::palette(), nowMs_);

    if (e.control == Control::Shift && (e.kind == Kind::Press || e.kind == Kind::Release))
    {
        state_.shift = e.kind == Kind::Press;
        return;
    }
    // Control::Power never reaches a body: the app owns the standby (Bootstrap) when the platform offers it;
    // elsewhere nothing binds the key, so Press and Release are consumed here in all cases.
    if (e.control == Control::Power && (e.kind == Kind::Press || e.kind == Kind::Release))
        return;
    if (hal::isStep(e.control) && (e.kind == Kind::Press || e.kind == Kind::Release))
    {
        const int n = hal::indexOf(e.control);
        const auto bit = static_cast<std::uint16_t>(std::uint16_t{1} << (n - 1));
        if (e.kind == Kind::Press)
        {
            state_.stepHeldMask = static_cast<std::uint16_t>(state_.stepHeldMask | bit);
            state_.stepHeld = n;
        }
        else if ((state_.stepHeldMask & bit) != 0 || state_.stepHeld == n)
        {
            state_.stepHeldMask = static_cast<std::uint16_t>(state_.stepHeldMask & ~bit);
            if (state_.stepHeldMask == 0)
                state_.stepHeld = 0; // releasing the last step returns to normal at once (UID-166)
            else if (state_.stepHeld == n)
                state_.stepHeld = std::countr_zero(state_.stepHeldMask) + 1;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    }
    if (e.control == Control::Home && e.kind == Kind::Press)
    {
        log("INPUT home");
        home();
        return;
    }
    if (e.kind == Kind::Press && jumpKey(e.control))
        return;
    if (e.kind == Kind::Press && e.control == Control::ExtTap && state_.shift)
    {
        if (! popupOpen())
        {
            log("INPUT key shift+ext.tap -> %.*s", static_cast<int>(kBpmQuantize.size()), kBpmQuantize.data());
            open(kBpmQuantize);
        }
        return; // SHIFT + TAP never taps
    }
    if (popupHandle(e, ctx))
        return;

    switch (e.kind)
    {
    case Kind::Press:
        if (hal::isPad(e.control))
        {
            const int n = hal::indexOf(e.control);
            state_.tracks[static_cast<std::size_t>((n - 1) & (base::kTracks - 1))].lastHitMs = nowMs_;
            log("INPUT pad%d down velocity=%d", n, e.value);
            if (! (body_ && body_->handle(e, ctx)))
                selectTrack(n); // default pad mode: pads play and select (home.md)
            return;
        }
        if (e.control == Control::Back)
        {
            log("INPUT back");
            back();
            return;
        }
        if (hal::isKnob(e.control) && state_.shift)
        {
            updateStripModel(nowMs_);
            if (resetEncoder(hal::indexOf(e.control) - 1, nowMs_))
                return;
        }
        if (e.control == Control::SelectorPush)
        {
            const bool bodyShiftPush = focus_.focused < 0 && railOwner_ != nullptr && railOwner_->ownsShiftPush();
            if (state_.shift && ! bodyShiftPush && toggleRailFocus())
                return;
            if (focus_.focused >= 0 && focus_.focused < static_cast<int>(rail_.size()))
                activateRail(focus_.focused);
            else if (body_)
                body_->handle(e, ctx);
            return;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    case Kind::Turn:
        if (hal::isKnob(e.control))
        {
            updateStripModel(nowMs_);
            turnEncoder(hal::indexOf(e.control) - 1, e.value, nowMs_);
            return;
        }
        if (e.control == Control::Selector)
        {
            // The rotary moves the screen's one focus (UID-150): within the rail while it holds the focus, else the
            // body; a body that does not use the rotary hands it to the rail.
            if (focus_.focused >= 0 || ! (body_ && body_->handle(e, ctx)))
                moveRailFocus(e.value);
            return;
        }
        if (body_)
            body_->handle(e, ctx);
        return;
    case Kind::Touch:
        if (touch::isTouch(e))
            handleTouch(e, ctx);
        return;
    default:
        if (body_)
            body_->handle(e, ctx);
        return;
    }
}
} // namespace gui
