#include "gui/screens/utility/SettingsBody.h"

#include "gui/core/Touch.h"
#include "gui/popups/SourcePicker.h"
#include "gui/widgets/Button.h"

#include <algorithm>
#include <cstdlib>

namespace gui::screens::utility
{
namespace
{
using Kind = hal::ControlEvent::Kind;
} // namespace

bool SettingsBody::handle(const hal::ControlEvent& e, UiContext&)
{
    if (host_ == nullptr)
        return false;
    const bool shift = host_->state().shift;
    if (e.control == hal::Control::Selector && e.kind == Kind::Turn)
    {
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
        if (editing_)
            editCommit();
        else
            push();
        return true;
    }
    if (touch::isTouch(e) && e.value == touch::kDown)
    {
        const float x = touch::x(e), y = touch::y(e);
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
        if (i < 0 || ! focusable(i))
            return false;
        if (i == focus_)
            push(); // a tap on the focused row = push (on its value: enter editing)
        else
        {
            focus_ = i;
            scroll();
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
    if (row.action == "reset.midiIn" || row.action == "reset.midiOut") // SET-002: asks first
    {
        host_->open(row.action == "reset.midiIn" ? "utility.channelMapReset.in" : "utility.channelMapReset.out");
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
        int index = 0;
        if (v != nullptr)
            for (std::size_t i = 0; i < v->savedLocations.size(); ++i)
                if (row.action.substr(15) == v->savedLocations[i])
                    index = static_cast<int>(i);
        host_->command({"library.selectLocation", index});
        host_->open("utility.library.remove");
    }
}
} // namespace gui::screens::utility
