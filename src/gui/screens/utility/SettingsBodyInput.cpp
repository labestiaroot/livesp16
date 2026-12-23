#include "gui/screens/utility/SettingsBody.h"

#include "gui/core/Touch.h"
#include "gui/popups/SourcePicker.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>

namespace gui::screens::utility
{
namespace
{
using Kind = hal::ControlEvent::Kind;

bool deferDragWrite(const SettingsRow& row) noexcept
{
    return row.bind.store == Binding::Store::Interface || row.bind.store == Binding::Store::Pitch ||
           row.bind.store == Binding::Store::Sync || row.bind.store == Binding::Store::MidiRack ||
           row.bind.key == "midi.in.mapMode" || row.bind.key == "midi.out.mapMode" ||
           projectStored(row.bind.settingId, row.bind.key);
}
} // namespace

bool SettingsBody::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    const bool shift = host_->state().shift;
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
        resetTouchGesture();
        if (editing_)
            editTurn(e.value, shift);
        else if (shift)
            jumpSection(e.value);
        else
            moveFocus(e.value);
        return true;
    }
    if (e.control == hal::Control::SelectorPush && e.kind == Kind::Press)
    {
        resetTouchGesture();
        if (editing_)
            editCommit();
        else
            push();
        return true;
    }
    if (! touch::isTouch(e))
        return false;
    const float x = touch::x(e), y = touch::y(e);
    if (! std::isfinite(x) || ! std::isfinite(y))
        return false;
    if (e.value == touch::kDown)
    {
        resetTouchGesture();
        if (drawSidebar_)
        {
            if (const int cat = hitCategorySidebar(x, y); cat >= 0)
            {
                if (editing_)
                    editCancel();
                const auto targetId = kCategories[static_cast<std::size_t>(cat)].id;
                if (targetId != page_)
                    host_->open(targetId);
                return true;
            }
        }
        if (isChannelMapPage() && contains(hitArea(kPaneResetBtn), x, y))
        {
            if (editing_)
                editCancel();
            triggerScopedMidiReset();
            return true;
        }
        if (editing_)
        {
            editTouch(x, y);
            return true;
        }
        if (! contains(kPaneRect, x, y))
            return false;
        const int i = rowAt(y);
        const bool validRow = i >= 0 && focusable(i);
        if (! validRow && maxFirst() == 0)
            return false;
        touchInPane_ = true;
        touchRow_ = validRow ? i : -1;
        touchStartX_ = x;
        touchHorizDrag_ = false;
        touchScroll_.begin(y, kRowH);
        return true;
    }
    if (e.value == touch::kDrag)
    {
        if (! touchInPane_)
            return false;
        if (! touchHorizDrag_)
        {
            const auto sr = touchScroll_.move(y, shift);
            if (sr.dragging)
            {
                touchDrag_.cancel();
                if (sr.deltaRows != 0)
                    scrollByRows(sr.deltaRows);
                return true;
            }
            if (touchRow_ >= 0 && focusable(touchRow_) && std::fabs(x - touchStartX_) >= touch::kDragThresholdLpx)
            {
                const auto& row = rows_[static_cast<std::size_t>(touchRow_)];
                float lo = 0.0f, hi = 1.0f;
                if (isDragEditableRow(row) && rowBounds(row, lo, hi))
                {
                    touchHorizDrag_ = true;
                    touchScroll_.cancel();
                    focus_ = touchRow_;
                    scroll();
                    const float cur = std::clamp(currentValue(row), lo, hi);
                    touchDragValue_ = cur;
                    const float cur01 = (cur - lo) / (hi - lo);
                    touchDrag_.begin(touchStartX_, cur01, kCellX, kCellX + kCellW, false, host_->touchPickupMode(),
                                     shift);
                    const auto res = touchDrag_.move(x, shift);
                    if (res.valueChanged)
                    {
                        const float nextVal = snapRowValue(row, lo + res.value01 * (hi - lo), lo, hi);
                        touchDragValue_ = nextVal;
                        if (! deferDragWrite(row))
                            write(row, nextVal);
                    }
                    updateTouchOverlay(row, touchDragValue_, x, y, touchRow_);
                }
            }
            return true;
        }
        if (touchRow_ >= 0 && focusable(touchRow_))
        {
            const auto& row = rows_[static_cast<std::size_t>(touchRow_)];
            float lo = 0.0f, hi = 1.0f;
            if (rowBounds(row, lo, hi))
            {
                const auto res = touchDrag_.move(x, shift);
                if (res.valueChanged)
                {
                    const float nextVal = snapRowValue(row, lo + res.value01 * (hi - lo), lo, hi);
                    touchDragValue_ = nextVal;
                    if (! deferDragWrite(row))
                        write(row, nextVal);
                }
                updateTouchOverlay(row, touchDragValue_, x, y, touchRow_);
            }
        }
        return true;
    }
    if (e.value == touch::kUp)
    {
        if (! touchInPane_)
            return false;
        const int rowIdx = touchRow_;
        const bool wasHoriz = touchHorizDrag_;
        const float startX = touchStartX_;
        const auto sr = touchScroll_.end();
        touchDrag_.end();
        host_->clearTouchOverlay();
        touchInPane_ = false;
        touchHorizDrag_ = false;
        touchRow_ = -1;
        if (wasHoriz)
        {
            if (rowIdx >= 0 && focusable(rowIdx))
            {
                const auto& row = rows_[static_cast<std::size_t>(rowIdx)];
                if (deferDragWrite(row))
                    write(row, touchDragValue_);
            }
            return true;
        }
        if (sr.wasCleanTap && rowIdx >= 0 && focusable(rowIdx))
        {
            const auto& row = rows_[static_cast<std::size_t>(rowIdx)];
            if (isBoolRow(row) && startX >= kDividerX)
            {
                focus_ = rowIdx;
                scroll();
                const float nextVal = currentValue(row) >= 0.5f ? 0.0f : 1.0f;
                write(row, nextVal);
                return true;
            }
            if (rowIdx == focus_)
                push(); // a tap on the focused row = push (on its value: enter editing)
            else
            {
                focus_ = rowIdx;
                scroll();
            }
        }
        return true;
    }
    return false;
}

// ---- editing ----
void SettingsBody::editTurn(int detents, bool fine)
{
    const auto& row = rows_[static_cast<std::size_t>(focus_)];
    editValue_ = stepValue(row, editValue_, detents, fine);
    if (! commitOnly(row))
        write(row, editValue_); // live preview (BACK restores)
}

void SettingsBody::editCommit()
{
    editing_ = false;
    const auto& row = rows_[static_cast<std::size_t>(focus_)];
    if (editValue_ != savedValue_ || ! commitOnly(row))
        write(row, editValue_);
}

void SettingsBody::editCancel()
{
    editing_ = false;
    const auto& row = rows_[static_cast<std::size_t>(focus_)];
    if (! commitOnly(row))
        write(row, savedValue_);
}

// A touch while editing: ‹ / › step, anywhere else commits.
void SettingsBody::editTouch(float x, float y)
{
    const int i = rowAt(y);
    if (i == focus_ && x >= kCellX && x < kCellX + 40)
        editTurn(-1, false);
    else if (i == focus_ && x >= kCellX + kCellW - 40 && x < kCellX + kCellW)
        editTurn(1, false);
    else
        editCommit();
}

bool SettingsBody::isBoolRow(const SettingsRow& row) const
{
    if (row.kind != SettingsRow::Kind::Value || ! available(row))
        return false;
    if (row.bind.store != Binding::Store::Param || row.bind.spec == nullptr)
        return false;
    if (row.bind.spec->kind == ColumnSpec::Kind::Bool)
        return true;
    if (row.bind.spec->kind == ColumnSpec::Kind::Enum && optionCount(row) == 2)
    {
        char b0[24]{};
        char b1[24]{};
        const int l0 = valueText(row, row.bind.spec->minValue, b0, static_cast<int>(sizeof b0));
        const int l1 = valueText(row, row.bind.spec->maxValue, b1, static_cast<int>(sizeof b1));
        const std::string_view s0(b0, static_cast<std::size_t>(std::clamp(l0, 0, static_cast<int>(sizeof b0) - 1)));
        const std::string_view s1(b1, static_cast<std::size_t>(std::clamp(l1, 0, static_cast<int>(sizeof b1) - 1)));
        return (s0 == "OFF" && s1 == "ON") || (s0 == "DISABLE" && s1 == "ENABLE");
    }
    return false;
}

bool SettingsBody::rowBounds(const SettingsRow& row, float& lo, float& hi) const
{
    if (row.kind != SettingsRow::Kind::Value || ! available(row))
        return false;
    const auto& b = row.bind;
    if (b.store == Binding::Store::Param)
    {
        if (b.spec == nullptr || ! (b.spec->maxValue > b.spec->minValue))
            return false;
        lo = b.spec->minValue;
        hi = b.spec->maxValue;
        return true;
    }
    const int cnt = optionCount(row);
    if (cnt <= 1)
        return false;
    lo = 0.0f;
    hi = static_cast<float>(cnt - 1);
    return true;
}

bool SettingsBody::isDragEditableRow(const SettingsRow& row) const
{
    float lo = 0.0f, hi = 0.0f;
    return ! isBoolRow(row) && rowBounds(row, lo, hi);
}

float SettingsBody::snapRowValue(const SettingsRow& row, float raw, float lo, float hi) const
{
    if (row.bind.store == Binding::Store::Param && row.bind.spec != nullptr)
    {
        if (row.bind.spec->kind == ColumnSpec::Kind::Continuous)
            return row.bind.spec->clamp(raw);
        const float step = row.bind.spec->coarseStep > 0.0f ? row.bind.spec->coarseStep : 1.0f;
        return row.bind.spec->clamp(lo + std::round((raw - lo) / step) * step);
    }
    return std::clamp(std::round(raw), lo, hi);
}

int SettingsBody::maxFirst() const
{
    const int n = static_cast<int>(rows_.size());
    if (n == 0)
        return 0;
    float used = 0.0f;
    int first = n;
    const float avail = kListBottom - kListY + 0.5f;
    for (int i = n - 1; i >= 0; --i)
    {
        const float h = heightOf(i);
        if (used + h > avail && first < n)
            break;
        used += h;
        first = i;
    }
    return std::clamp(first, 0, n - 1);
}

void SettingsBody::scrollByRows(int deltaRows)
{
    first_ = std::clamp(first_ + deltaRows, 0, maxFirst());
}

void SettingsBody::updateTouchOverlay(const SettingsRow& row, float val, float x, float y, int rowIdx)
{
    char buf[kTextN]{};
    const int len = valueText(row, val, buf, kTextN);
    const std::string_view valView(buf, static_cast<std::size_t>(std::clamp(len, 0, kTextN - 1)));
    touch::TouchOverlayState ov{};
    ov.active = true;
    ov.fingerX = x;
    ov.fingerY = y;
    ov.phase = touchDrag_.phase();
    ov.ghostValue01 = touchDrag_.startValue01();
    ov.catchDir = touchDrag_.catchDirection();
    float top = kListY;
    for (int i = first_; i < rowIdx && i < static_cast<int>(rows_.size()); ++i)
        top += heightOf(i);
    ov.targetRect = {kCellX, top, kCellW, heightOf(rowIdx)};
    ov.setText(row.label, valView);
    host_->setTouchOverlay(ov);
}

void SettingsBody::resetTouchGesture()
{
    if (touchHorizDrag_ && host_ != nullptr)
        host_->clearTouchOverlay();
    touchScroll_.cancel();
    touchDrag_.cancel();
    touchInPane_ = false;
    touchHorizDrag_ = false;
    touchRow_ = -1;
}

// ---- navigation ----
int SettingsBody::next(int from, int dir) const
{
    for (int i = from + dir; i >= 0 && i < static_cast<int>(rows_.size()); i += dir)
        if (focusable(i))
            return i;
    return -1;
}

void SettingsBody::moveFocus(int detents)
{
    const int dir = detents > 0 ? 1 : -1;
    for (int k = 0; k < std::abs(detents); ++k)
    {
        const int n = next(focus_, dir);
        if (n < 0)
            break;
        focus_ = n;
    }
    scroll();
}

bool SettingsBody::isHeader(int i) const
{
    return i >= 0 && i < static_cast<int>(rows_.size()) &&
           rows_[static_cast<std::size_t>(i)].kind == SettingsRow::Kind::Header;
}

void SettingsBody::jumpSection(int detents)
{
    // The first focusable row of the next (previous) section.
    const int dir = detents > 0 ? 1 : -1;
    for (int k = 0; k < std::abs(detents); ++k)
    {
        int h = focus_;
        if (dir < 0)
        {
            // the header of the focused row's section, then the one before it
            while (h >= 0 && ! isHeader(h))
                --h;
            if (next(h, 1) != focus_ && h >= 0)
            {
                focus_ = next(h, 1);
                continue;
            }
            --h;
            while (h >= 0 && ! isHeader(h))
                --h;
            const int n = next(std::max(-1, h), 1);
            if (n >= 0)
                focus_ = n;
        }
        else
        {
            ++h;
            while (h < static_cast<int>(rows_.size()) && ! isHeader(h))
                ++h;
            const int n = next(h, 1);
            if (n >= 0)
                focus_ = n;
        }
    }
    scroll();
}

void SettingsBody::numberRows()
{
    zebra_.assign(rows_.size(), 0);
    int z = 0;
    for (std::size_t i = 0; i < rows_.size(); ++i)
        z = rows_[i].kind == SettingsRow::Kind::Header ? 0 : (zebra_[i] = z, z + 1);
}

// Keeps the focused row (and its section header, when it fits) in view.
void SettingsBody::scroll()
{
    if (rows_.empty())
    {
        first_ = 0;
        return;
    }
    const int last = static_cast<int>(rows_.size()) - 1;
    focus_ = std::clamp(focus_, 0, last);
    first_ = std::clamp(first_, 0, last);
    if (focus_ < first_)
        first_ = focus_;
    if (first_ > 0 && first_ == focus_ && isHeader(first_ - 1))
        --first_;
    for (;;)
    {
        float y = kListY;
        for (int i = first_; i <= focus_; ++i)
            y += heightOf(i);
        if (y <= kListBottom + 0.5f || first_ >= focus_)
            break;
        ++first_;
    }
}

int SettingsBody::rowAt(float y) const
{
    float top = kListY;
    for (int i = first_; i < static_cast<int>(rows_.size()); ++i)
    {
        const float h = heightOf(i);
        if (top + h > kListBottom + 0.5f)
            break;
        if (y >= top && y < top + h)
            return i;
        top += h;
    }
    return -1;
}

void SettingsBody::push()
{
    if (! focusable(focus_))
        return;
    const auto& row = rows_[static_cast<std::size_t>(focus_)];
    switch (row.kind)
    {
    case SettingsRow::Kind::Header:
    case SettingsRow::Kind::Info:
        return; // info rows: push does nothing (utility.md)
    case SettingsRow::Kind::Action:
        if (! row.opens.empty())
        {
            host_->state().sessionMemory.settingsBody[{host_, page_}] = focus_;
            host_->open(row.opens);
        }
        else
            runAction(row);
        return;
    case SettingsRow::Kind::Value:
        break;
    }
    // UID-878: a list of more than kInlineMax values is a ListPopup. PITCH RANGE's is the popup layer's
    // (utility.touchStrip.pitchRange); the others edit inline until the popup layer takes list requests.
    if (optionCount(row) > kInlineMax && row.bind.store == Binding::Store::Pitch && host_->open(kPitchRangePopup))
        return;
    // Inline editing: the value cell becomes the inset box (UID-877).
    savedValue_ = editValue_ = currentValue(row);
    editing_ = true;
}

// Actions ask the popup layer (their questions are its popups) and the domain (Commands.md).
void SettingsBody::runAction(const SettingsRow& row)
{
    if (row.action == "midi.resetScopedIn" || row.action == "midi.resetScopedOut")
    {
        triggerScopedMidiReset();
        return;
    }
    if (row.action == "sync.audioSource")
    {
        popups::openSourcePicker(*host_, {popups::SourceUse::Monitor, audioInSource(), "AUDIO IN SOURCE",
                                          [host = host_](int code)
                                          { host->values().set("sync.audioSource", 0, static_cast<float>(code)); }});
        return;
    }
    if (row.action == "system.exitBootmenu")
    {
        host_->command({"system.exitBootmenu"});
        return;
    }
    if (row.action == "system.massStorage") // asks first before switching USB gadget mode
    {
        host_->open("utility.confirm.massStorage");
        return;
    }
    if (row.action == "library.add")
    {
        host_->open("utility.library.add");
        return;
    }
    if (startsWith(row.action, "library.remove:"))
    {
        const auto* v = view();
        if (v == nullptr)
            return;
        const std::string_view target = std::string_view(row.action).substr(15);
        int index = -1;
        for (std::size_t i = 0; i < v->savedLocations.size(); ++i)
            if (target == v->savedLocations[i])
            {
                index = static_cast<int>(i);
                break;
            }
        if (index < 0)
            return;
        if (! host_->command({"library.selectLocation", index}))
            return;
        const auto* vAfter = view();
        if (vAfter == nullptr || vAfter->selectedLocation < 0 ||
            vAfter->selectedLocation >= static_cast<int>(vAfter->savedLocations.size()))
            return;
        host_->open("utility.library.remove");
    }
}
} // namespace gui::screens::utility
