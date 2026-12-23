#include "gui/core/ShellInternal.h"

#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/Toast.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <memory>
#include <string>

namespace gui
{
namespace
{
namespace L = layout;
using namespace shell_detail;
} // namespace

std::string_view ParamSource::label(std::string_view key, std::uint16_t scope, char* buf, int size) const
{
    const auto* s = spec(key);
    if (s == nullptr || s->kind != ColumnSpec::Kind::Enum || size <= 0)
        return {};
    const int n = s->formatValue(get(key, scope), buf, size);
    return n > 0 ? std::string_view(buf, static_cast<std::size_t>(std::min(n, size - 1))) : std::string_view{};
}

Shell::Shell(ShellConfig cfg)
    : screens_(required(cfg.screens)), bodies_(required(cfg.bodies)), popups_(cfg.popups), values_(cfg.values),
      measure_(std::move(cfg.measure)), log_(std::move(cfg.log)), commands_(std::move(cfg.commands)),
      views_(std::move(cfg.views)), nav_(screens_)
{
    nav_.setPresenter(this);
    rail_.reserve(L::railDenseMax);
    slideList_.reserve(2048, 16384);
    stack_.reserve(4);
    closing_.reserve(4);
    state_.tracks[0].hasContent = false;
    enterScreen(0);
}

Shell::~Shell()
{
    // A body may call back into the shell from its destructor (it unbinds its strip override, which walks the popup
    // stack): destroy it first, while every member it reaches is still alive.
    body_.reset();
    meter_.reset();
}

void Shell::log(const char* fmt, ...) const
{
    if (! log_)
        return;
    char line[200];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof line, fmt, args); // NOLINT(clang-analyzer-valist.Uninitialized)
    va_end(args);
    log_(line);
}

UiContext Shell::context(const tokens::Palette& p, double nowMs)
{
    return UiContext{p, measure_, nowMs, focus_, themeStyle_};
}

bool Shell::hasBoundColumns() const noexcept
{
    for (const auto* spec : bound_)
        if (spec != nullptr)
            return true;
    return false;
}

bool Shell::stripCollapsed() const noexcept
{
    // PR-D2 D-02: STEP 1..16 p-lock hold immediately restores KnobStrip to 96 lpx.
    if (state_.effectiveStepHeldMask() != 0)
        return false;
    // Parameterless floating modal collapses KnobStrip (S4: MODAL_PASSTHROUGH, UID-913).
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
    {
        if ((*it)->closed)
            continue;
        if (! (*it)->bindings().empty())
            return false;
        if ((*it)->kind() == PopupSpec::Kind::Modal)
            return true;
        break;
    }
    return ! hasBoundColumns();
}

float Shell::effectiveStripY() const noexcept
{
    return stripCollapsed() ? L::canvasH : L::stripY;
}

RectF Shell::bodyBounds() const noexcept
{
    return stripCollapsed() ? L::bodyCollapsed : L::body;
}

RectF Shell::activeModalRect() const noexcept
{
    if (stripCollapsed())
        return L::modalPanel;
    // Clear KnobStrip (y=672) when a floating modal screen owns bound encoders (PR-D2 D-12/D-13).
    return {L::modalPanel.x, L::bodyY + L::gap, L::modalPanel.w, L::stripY - (L::bodyY + L::gap) - L::gap};
}

bool Shell::railFocusable(int i) const noexcept
{
    return i >= 0 && i < static_cast<int>(rail_.size()) && ! isRailHole(*rail_[static_cast<std::size_t>(i)].spec());
}

RectF Shell::railRect(int i) const noexcept
{
    const auto& item = rail_[static_cast<std::size_t>(i)];
    RectF r = item.bounds();
    if (railOwner_ != nullptr)
        railOwner_->railRect(i, *item.spec(), r);
    return r;
}

// --- navigation ------------------------------------------------------------------------------------------------------
void Shell::enterScreen(double nowMs)
{
    seenChanges_ = nav_.changes();
    if (! nav_.hasCurrent())
        return;
    const auto& s = nav_.current();
    screenSinceMs_ = nowMs;
    screenDirection_ = nav_.lastDirection();
    stripOverride_ = nullptr;
    focus_.screen = s.id;
    focus_.stripBound = false;
    const int remembered = nav_.focusOf(s.id);
    rail_.clear();
    const bool initialCollapsed = ! stripHasColumns(s.strip) && state_.effectiveStepHeldMask() == 0;
    const auto rects = L::bodyRects(s.body, initialCollapsed);
    const float railWidth = rects.rail.w > 0 ? rects.rail.w : L::railW;
    const std::size_t items = std::min(s.rail.size(), L::railDenseMax);
    for (std::size_t i = 0; i < items; ++i)
        rail_.emplace_back(&s.rail[i], static_cast<int>(i), items, railWidth);
    railOwner_ = nullptr;
    stripOwner_ = nullptr;
    leaveGuard_ = nullptr;
    presetOwner_ = nullptr;
    selectionKeeper_ = nullptr;
    body_.reset(); // lazy destroy on exit: 0 bytes body RAM when closed (PR-D2 D-08)
    const auto make = s.bodyComponent.empty() ? nullptr : bodies_.find(s.bodyComponent);
    const RectF modalRect = initialCollapsed ? L::modalPanel
                                             : RectF{L::modalPanel.x, L::bodyY + L::gap, L::modalPanel.w,
                                                     L::stripY - (L::bodyY + L::gap) - L::gap};
    const RectF bodyContentRect = s.modal ? RectF{modalRect.x + L::pad, modalRect.y + L::modalTitleH + L::pad,
                                                  modalRect.w - 2 * L::pad, modalRect.h - L::modalTitleH - 2 * L::pad}
                                          : rects.content;
    body_ = make != nullptr ? make(s, BodyArgs{bodyContentRect, {}, this}) : nullptr;
    railOwner_ = dynamic_cast<RailOwner*>(body_.get());
    stripOwner_ = dynamic_cast<StripOwner*>(body_.get());
    leaveGuard_ = dynamic_cast<LeaveGuard*>(body_.get());
    presetOwner_ = dynamic_cast<PresetOwner*>(body_.get());
    selectionKeeper_ = dynamic_cast<SelectionKeeper*>(body_.get());
    meter_.reset();
    if (s.meter != params::MeterBusId::Count_)
        meter_ = std::make_unique<Meter>(rects.meter, s.meter, &state_, &feeds_);
    touchOwner_ = TouchOwner::None;
    dragColumn_ = -1;
    clearTouchOverlay();
    statusRow_.setBreadcrumb(nav_.breadcrumb());
    closing_.clear();           // a fading popup may draw state of the screen it belonged to
    state_.bypassMode = false;  // the BYPASS mode ends with its screen (UI-221)
    state_.sceneLocked = false; // the next body says whether SCENE | PATTERN stays greyed
    state_.samplerRec = false;  // … and whether the status-row REC shows the sampler
    // Focus: the remembered one (UI-009), else the body when it has one, else the first rail item (holes skipped).
    int firstItem = -1;
    for (int i = 0; i < static_cast<int>(rail_.size()) && firstItem < 0; ++i)
        firstItem = railFocusable(i) ? i : -1;
    focus_.focused = railFocusable(remembered) ? remembered : (body_ != nullptr ? -1 : firstItem);
    boundSource_ = nullptr;
    resolveStrip();
    changedSinceFrame_ = true;
    char crumb[160];
    int n = 0;
    for (const auto t : nav_.breadcrumb())
        if (n < static_cast<int>(sizeof crumb))
            n += std::snprintf(crumb + n, sizeof crumb - static_cast<std::size_t>(n), "%s%.*s", n ? " > " : "",
                               static_cast<int>(t.size()), t.data());
    log("NAV %.*s (%s)", static_cast<int>(s.id.size()), s.id.data(), n > 0 ? crumb : "");
}

bool Shell::open(std::string_view id)
{
    // A guarded body is asked before a screen change; popups and the current screen pass.
    if (leaveGuard_ != nullptr && nav_.hasCurrent() && id != nav_.current().id && nav_.resolve(id) != nullptr &&
        ! leaveGuard_->mayLeave(id))
        return true;
    nav_.rememberFocus(focus_.focused);
    if (! nav_.open(id))
    {
        log("NAV %.*s not registered", static_cast<int>(id.size()), id.data());
        return false;
    }
    changedSinceFrame_ = true;
    return true;
}

void Shell::back()
{
    if (! popupOpen() && leaveGuard_ != nullptr && ! leaveGuard_->mayLeave({}))
        return;
    if (! popupOpen() && nav_.hasCurrent() && nav_.current().id == Navigator::kRoot && state_.focusedScene >= 0)
    {
        // BACK at root leaves the focused scene through the sole-owner domain command (PR-B single focus path).
        // Optimistic preview keeps TRACKS on the last rack for an immediate refresh; if no domain handles
        // the command (tests / no engine), the fallback owns the whole focus state, so the optimistic preview is
        // cleared with it — previewRack never stays stale after exiting focus (PR-SSOT-RACK W8).
        const int last = std::clamp(state_.focusedScene, 0, base::kScenes - 1);
        state_.previewRack = last;
        if (! command({cmd::kSceneFocus, -1, last}))
        {
            state_.focusedScene = -1;
            state_.previewRack = -1;
        }
        changedSinceFrame_ = true;
        return;
    }
    if (! popupOpen() && nav_.hasCurrent() && nav_.current().id == kMixer && state_.mixerLayer != 0)
    {
        state_.mixerLayer = 0;
        command({cmd::kMixerToggleLayer, 0});
        changedSinceFrame_ = true;
        return;
    }
    if (! popupOpen())
        nav_.rememberFocus(focus_.focused);
    nav_.back();
}

void Shell::home()
{
    if (const auto* top = topPopup(); top != nullptr && top->blocksHome())
        return; // a blocking progress ignores HOME until done
    if (! popupOpen() && leaveGuard_ != nullptr && nav_.hasCurrent() && nav_.current().id != Navigator::kRoot &&
        ! leaveGuard_->mayLeave(Navigator::kRoot))
        return;
    nav_.rememberFocus(focus_.focused);
    nav_.home();
}

void Shell::selectTrack(int t)
{
    if (t < 1 || t > base::kTracks || t == state_.selectedTrack)
        return;
    if (selectionKeeper_ != nullptr && selectionKeeper_->keepsSelection(t))
        return;               // the pad still plays; the screen keeps its track (the PLUGIN page keeps its instrument)
    state_.selectedTrack = t; // screens follow the selection (UI-205, UI-405)
    changedSinceFrame_ = true;
}

void Shell::bindStrip(const StripSpec* strip)
{
    stripOverride_ = strip;
    focus_.stripBound = strip != nullptr;
    resolveStrip();
}

void Shell::showToast(std::string_view text)
{
    ToastRequest r;
    r.text.assign(text);
    showToast(std::move(r));
}

Toast* Shell::showToast(ToastRequest r)
{
    log("TOAST %s", r.text.c_str());                // one trace line per toast (the live set's evidence of a result)
    toast_ = std::make_unique<Toast>(std::move(r)); // a new toast replaces the current one
    toast_->openedMs = nowMs_;
    toast_->state = &state_;
    changedSinceFrame_ = true;
    return toast_.get();
}

void Shell::setCaution(std::string_view id, std::string_view text)
{
    clearCaution(id);
    if (cautionCount_ == cautions_.size())
    {
        std::move(cautions_.begin() + 1, cautions_.end(), cautions_.begin());
        --cautionCount_;
    }
    cautions_[cautionCount_++] = {id, text};
    changedSinceFrame_ = true;
}

void Shell::clearCaution(std::string_view id)
{
    for (std::size_t i = 0; i < cautionCount_; ++i)
        if (cautions_[i].id == id)
        {
            std::move(cautions_.begin() + static_cast<std::ptrdiff_t>(i) + 1,
                      cautions_.begin() + static_cast<std::ptrdiff_t>(cautionCount_),
                      cautions_.begin() + static_cast<std::ptrdiff_t>(i));
            --cautionCount_;
            changedSinceFrame_ = true;
            return;
        }
}

touch::PickupMode Shell::touchPickupMode() const
{
    if (values_ == nullptr)
        return touch::PickupMode::Relative;
    return values_->get(params::toString(params::SettingId::TouchPickupMode), 0) >= 0.5f ? touch::PickupMode::Catch
                                                                                         : touch::PickupMode::Relative;
}

void Shell::setTouchOverlay(const touch::TouchOverlayState& state)
{
    touchOverlay_ = state;
    changedSinceFrame_ = true;
}

void Shell::clearTouchOverlay()
{
    touchOverlay_ = {};
    changedSinceFrame_ = true;
}

void Shell::showCautions()
{
    // CAUTIONS list: one row per cause, newest focused (UID-909); the actions per cause belong to the owners.
    ListRequest r;
    r.title = "CAUTIONS";
    for (std::size_t i = 0; i < cautionCount_; ++i)
        r.items.push_back({cautions_[i].text, {}, {}, static_cast<int>(i)});
    r.current = static_cast<int>(cautionCount_) - 1;
    showList(std::move(r));
}
} // namespace gui
