#include "gui/core/ShellInternal.h"

#include "gui/core/Touch.h"
#include "gui/widgets/Button.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/Modal.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/SettingPopup.h"
#include "gui/widgets/Toast.h"
#include "viewmodel/UiStateView.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

namespace gui
{
namespace
{
namespace L = layout;
using Kind = hal::ControlEvent::Kind;
using hal::Control;
using namespace shell_detail;
} // namespace

bool Shell::popupHandle(const hal::ControlEvent& e, UiContext& ctx)
{
    // The top popup first (UID-913: what it does not consume still reaches the screen).
    if (toast_ && touch::isTouch(e))
    {
        if (e.value == touch::kDown && toast_->rect().w == 0.0f)
            toast_->tick(nowMs_, measure_, statusRow_.breadcrumbEndX(measure_),
                         statusRow_.rightIndicatorsLeftX(measure_));
        if (toast_->handle(e, ctx))
        {
            if (toast_ && toast_->closed)
                toast_.reset();
            changedSinceFrame_ = true;
            return true;
        }
    }
    auto* top = topPopup();
    if (top == nullptr)
        return false;
    const bool encoder = hal::isKnob(e.control) && e.kind == Kind::Turn;
    if (encoder && ! top->bindings().empty())
    {
        if (top->swallowsEncoders() && top->handle(e, ctx))
            return true;
        resolveStrip();
        updateStripModel(nowMs_);
        const int colIdx = hal::indexOf(e.control) - 1;
        // PR-D2 D-13 & Threat Model §1.2: when a Modal owns KnobStrip, only bound columns respond; unbound encoders are
        // swallowed rather than silently mutating hidden background screen parameters.
        if (colIdx >= 0 && colIdx < base::kKnobs && bound_[static_cast<std::size_t>(colIdx)] != nullptr)
            turnEncoder(colIdx, e.value, nowMs_);
        return true;
    }
    // Allow direct touch drag on the KnobStrip while a bound Modal owns it (without leaking touch to background body).
    if (touch::isTouch(e) && popupStrip_ && ! top->coversStrip() && ! stripCollapsed())
    {
        if (e.value == touch::kDown && touch::y(e) >= L::stripY)
        {
            touchOwner_ = TouchOwner::Strip;
            dragColumn_ = strip_.columnAt(touch::x(e), touch::y(e));
            dragY_ = touch::y(e);
            dragStartY_ = touch::y(e);
            touchDrags_ = 0;
            if (dragColumn_ >= 0 && dragColumn_ < base::kKnobs)
            {
                touchedMs_[static_cast<std::size_t>(dragColumn_)] = nowMs_;
                strip_.lastTouchMs = nowMs_;
            }
            return true;
        }
        if (touchOwner_ == TouchOwner::Strip && (e.value == touch::kDrag || e.value == touch::kUp))
        {
            handleTouch(e, ctx);
            return true;
        }
    }
    if (encoder || hal::isPad(e.control) || e.control == Control::Play || e.control == Control::Stop ||
        e.control == Control::Rec)
        return false; // UID-913: performance controls and parameterless-modal encoders reach live performance engine
    if (e.control == Control::Back && e.kind == Kind::Press)
        log("INPUT back (popup)");
    else if (e.control == Control::SelectorPush && e.kind == Kind::Press)
        log("INPUT sel.push%s (popup)", state_.shift ? " shift" : "");
    else if (e.control == Control::Selector && e.kind == Kind::Turn)
        log("INPUT sel %+d (popup)", e.value);
    top->handle(e, ctx);
    eraseClosedPopups();
    return true; // a modal popup takes every non-performance event
}

bool Shell::typeText(std::string_view utf8)
{
    if (auto* top = topPopup())
        return top->text(utf8);
    return false;
}

bool Shell::textKey(TextKey k)
{
    if (auto* top = topPopup())
    {
        const bool used = top->textKey(k);
        eraseClosedPopups();
        return used;
    }
    return false;
}

// --- popups ----------------------------------------------------------------------------------------------------------
int Shell::popupDepth() const noexcept
{
    int n = 0;
    for (const auto& p : stack_)
        n += p->closed ? 0 : 1;
    return n;
}

PopupWidget* Shell::topPopup() noexcept
{
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (! (*it)->closed)
            return it->get();
    return nullptr;
}

bool Shell::popupOpen() const
{
    return popupDepth() > 0;
}

void Shell::dismissTop()
{
    if (auto* top = topPopup())
        top->cancel();
    eraseClosedPopups();
}

void Shell::dismissAll()
{
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it)
        if (! (*it)->closed && ! (*it)->blocksHome())
            (*it)->cancel();
    for (auto& p : stack_)
        if (! p->blocksHome())
            p->closed = true; // HOME closes without applying (UI-005)
    eraseClosedPopups();
}

void Shell::eraseClosedPopups()
{
    const auto before = stack_.size();
    // Closed popups fade out (motion.base, popups-and-feedback.md "open/close in base"); input ends the fade.
    for (auto& p : stack_)
        if (p->closed && p->modal() && p->visibleAt(nowMs_) && ! state_.reduceMotion && closing_.size() < 4)
        {
            p->closedMs = nowMs_;
            closing_.push_back(std::move(p));
        }
    stack_.erase(std::remove_if(stack_.begin(), stack_.end(), [](const auto& p) { return p == nullptr || p->closed; }),
                 stack_.end());
    if (stack_.size() != before)
    {
        resolveStrip();
        changedSinceFrame_ = true;
    }
    if (toast_ && toast_->closed)
        toast_.reset();
    if (! sceneBpmPopupOpen())
        sceneBpmPopup_ = nullptr;
}

bool Shell::sceneBpmPopupOpen() const noexcept
{
    if (sceneBpmPopup_ == nullptr)
        return false;
    for (const auto& p : stack_)
        if (p.get() == sceneBpmPopup_ && ! p->closed)
            return true;
    return false;
}

void Shell::syncSceneBpmPrompt()
{
    const auto current = state_.sceneBpmPrompt;
    const bool openNow = sceneBpmPopupOpen();
    if (! openNow)
        sceneBpmPopup_ = nullptr;
    if (! current.pending)
    {
        if (openNow)
        {
            for (auto& p : stack_)
                if (p.get() == sceneBpmPopup_)
                    p->closed = true;
            sceneBpmPopup_ = nullptr;
            eraseClosedPopups();
        }
        drawnSceneBpmPrompt_ = current;
        return;
    }
    const bool changed = ! viewmodel::sameSceneBpmPrompt(current, drawnSceneBpmPrompt_);
    drawnSceneBpmPrompt_ = current;
    if (openNow || ! changed)
        return;
    if (present("scene.bpmPrompt"))
        return;
    // Fallback when Shell runs without a populated PopupRegistry (e.g. minimal unit harness).
    MessageRequest r;
    r.icon = glyph::Kind::Info;
    r.title = "SCENE BPM";
    if (current.scene >= 0 && current.scene < base::kScenes && current.bpm > 0.0f)
    {
        char line[96];
        std::snprintf(line, sizeof line, "Apply SCENE %02d BPM (%.1f)?", static_cast<int>(current.scene) + 1,
                      static_cast<double>(current.bpm));
        r.lines = {line, "IGNORE switches scene and keeps the current BPM."};
    }
    else
    {
        r.lines = {"Apply the target scene's BPM?", "IGNORE switches scene and keeps the current BPM."};
    }
    r.buttons = {{"CANCEL", ButtonStyle::Plain}, {"IGNORE", ButtonStyle::Plain}, {"APPLY", ButtonStyle::Primary}};
    r.defaultButton = 2;
    r.cancelButton = 0;
    r.onResult = [this](int button)
    {
        const char* cmd = button == 2 ? "scene.bpmPrompt.apply"
                                      : (button == 1 ? "scene.bpmPrompt.ignore" : "scene.bpmPrompt.cancel");
        (void)command({cmd});
    };
    showMessage(std::move(r));
    sceneBpmPopup_ = topPopup();
}

PopupWidget* Shell::pushPopup(std::unique_ptr<PopupWidget> p)
{
    if (p == nullptr)
        return nullptr;
    if (popupDepth() >= kMaxPopupDepth && p->kind() != PopupSpec::Kind::Message)
    {
        log("POPUP refused: nesting depth %d", kMaxPopupDepth);
        return nullptr;
    }
    p->openedMs = nowMs_;
    p->state = &state_;
    p->host = this;
    auto* raw = p.get();
    stack_.push_back(std::move(p));
    resolveStrip();
    changedSinceFrame_ = true;
    return raw;
}

PopupWidget* Shell::showPopup(std::unique_ptr<PopupWidget> p)
{
    return pushPopup(std::move(p));
}

void Shell::showList(ListRequest r)
{
    pushPopup(std::make_unique<ListPopup>(std::move(r)));
}
void Shell::showSetting(SettingRequest r)
{
    pushPopup(std::make_unique<SettingPopup>(std::move(r)));
}
void Shell::showGrid(GridRequest r)
{
    pushPopup(std::make_unique<GridPopup>(std::move(r)));
}
void Shell::showMessage(MessageRequest r)
{
    pushPopup(std::make_unique<Message>(std::move(r), measure_));
}
void Shell::showDialog(DialogRequest r)
{
    pushPopup(std::make_unique<Dialog>(std::move(r)));
}

Progress* Shell::showProgress(ProgressRequest r)
{
    return static_cast<Progress*>(pushPopup(std::make_unique<Progress>(std::move(r))));
}

void Shell::showOptionList(std::string_view key)
{
    if (! present(key))
        presentEnum(key, state_.trackScope());
}

void Shell::presentEnum(std::string_view key, std::uint16_t scope)
{
    const auto* p = values_ != nullptr ? values_->spec(key) : nullptr;
    if (p == nullptr || p->kind != ColumnSpec::Kind::Enum)
        return;
    // The labels are the column's display text; the strings live in the choose callback (the popup's lifetime).
    auto labels = std::make_shared<std::vector<std::string>>();
    char buf[48];
    const int count = static_cast<int>(std::lround(p->maxValue - p->minValue)) + 1;
    for (int k = 0; k < count; ++k)
    {
        const int n = std::clamp(p->formatValue(p->minValue + static_cast<float>(k), buf, sizeof buf), 0,
                                 static_cast<int>(sizeof buf) - 1);
        labels->emplace_back(buf, static_cast<std::size_t>(n));
    }
    ListRequest req;
    req.title = p->label;
    for (int k = 0; k < count; ++k)
        req.items.push_back({(*labels)[static_cast<std::size_t>(k)], {}, {}, k});
    req.current = static_cast<int>(std::lround(values_->get(key, scope) - p->minValue));
    req.onChoose = [this, p, key, scope, labels](int, const ListItem& it)
    { values_->set(key, scope, p->minValue + static_cast<float>(it.value)); };
    showList(std::move(req));
}

bool Shell::present(std::string_view id)
{
    const auto* spec = popups_ != nullptr ? popups_->find(id) : nullptr;
    if (spec == nullptr)
        return false;
    log("POPUP %.*s", static_cast<int>(id.size()), id.data());
    const bool ok = presentSpec(*spec);
    if (ok && id == "scene.bpmPrompt")
        sceneBpmPopup_ = topPopup();
    return ok;
}

bool Shell::presentSpec(const PopupSpec& spec)
{
    // A feature's own popup widget for this id (SELECT FX's populated grid, the AS-1 lists).
    if (spec.create != nullptr)
        if (auto popup = spec.create(spec, *this))
            return pushPopup(std::move(popup)) != nullptr;
    const auto bindsKey = spec.list != nullptr ? spec.list->binds : std::string_view{};
    const auto* bound = ! bindsKey.empty() && values_ != nullptr ? values_->spec(bindsKey) : nullptr;
    const auto scope = state_.trackScope();
    std::vector<ListItem> items;
    if (spec.list != nullptr && spec.list->source != nullptr)
        spec.list->source(spec.list->argument, items);
    switch (spec.kind)
    {
    case PopupSpec::Kind::List:
    {
        ListRequest r;
        r.title = spec.title;
        r.items = std::move(items);
        r.grouped = spec.list != nullptr && spec.list->grouped;
        if (bound != nullptr)
        {
            const int v = static_cast<int>(std::lround(values_->get(bindsKey, scope)));
            for (std::size_t i = 0; i < r.items.size(); ++i)
                if (r.items[i].value == v)
                    r.current = static_cast<int>(i);
            r.onChoose = [this, bindsKey, scope](int, const ListItem& it)
            { values_->set(bindsKey, scope, static_cast<float>(it.value)); };
        }
        showList(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Grid:
    {
        GridRequest r;
        r.title = spec.title;
        for (const auto& it : items)
            r.items.push_back({it.label, it.icon, it.enabled});
        if (bound != nullptr)
        {
            const int v = static_cast<int>(std::lround(values_->get(bindsKey, scope)));
            for (std::size_t i = 0; i < items.size(); ++i)
                if (items[i].value == v)
                    r.current = static_cast<int>(i);
            r.onChoose = [this, bindsKey, scope, items](int i)
            {
                if (i >= 0 && i < static_cast<int>(items.size()))
                    values_->set(bindsKey, scope, static_cast<float>(items[static_cast<std::size_t>(i)].value));
            };
        }
        showGrid(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Setting:
    {
        SettingRequest r; // a setting popup without its own factory has no rows (the features build theirs)
        r.title = spec.title;
        showSetting(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Modal:
    {
        std::unique_ptr<Widget> body;
        if (const auto make = spec.bodyComponent.empty() ? nullptr : bodies_.find(spec.bodyComponent))
            body = make(nav_.current(), BodyArgs{L::modalPanel, spec.id, this});
        pushPopup(std::make_unique<Modal>(spec.title, std::move(body), spec.bindings));
        return true;
    }
    case PopupSpec::Kind::Dialog:
    {
        DialogRequest r;
        r.title.assign(spec.title);
        showDialog(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Message:
    {
        MessageRequest r;
        r.title.assign(spec.title);
        showMessage(std::move(r));
        return true;
    }
    case PopupSpec::Kind::Toast:
    {
        ToastRequest r;
        r.text.assign(spec.title);
        showToast(std::move(r));
        return true;
    }
    }
    return false;
}
} // namespace gui
