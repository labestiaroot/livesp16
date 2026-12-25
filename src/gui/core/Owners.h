// Optional interfaces a screen body implements to refine the frame (v1 ui/shell/RailOwner.h, StripOwner.h,
// LeaveGuard.h): its own rail item actions, states and drawing; its own knob-strip columns and turns; a guard asked
// before the screen is left.
#pragma once

#include "gui/core/ColumnSpec.h"
#include "gui/core/Presets.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Widget.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/RailItem.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace gui
{
// A rail slot with no label is a hole: not drawn, not focusable (a screen keeps an item's position free).
inline bool isRailHole(const RailItemSpec& s) noexcept
{
    return s.label.empty();
}

class RailOwner
{
public:
    virtual ~RailOwner() = default;
    // The item was activated (push or tap at canvas x, y; −1 for push): true = handled by the screen.
    virtual bool railActivate(int index, const RailItemSpec& item, float x, float y)
    {
        (void)index, (void)item, (void)x, (void)y;
        return false;
    }
    virtual void railState(int index, const RailItemSpec& item, RailItemState& state) const
    {
        (void)index, (void)item, (void)state;
    }
    // Draws the item itself: true = drawn (the shell draws nothing for it).
    virtual bool railDraw(int index, const RailItemSpec& item, const RailItemState& state, DrawList& dl,
                          const UiContext& ctx) const
    {
        (void)index, (void)item, (void)state, (void)dl, (void)ctx;
        return false;
    }
    virtual bool railRect(int index, const RailItemSpec& item, RectF& rect) const
    {
        (void)index, (void)item, (void)rect;
        return false;
    }
    // The rotary went past the last rail item: true = the body takes the focus.
    virtual bool railFocusEnter(int detents)
    {
        (void)detents;
        return false;
    }
    virtual bool ownsShiftPush() const { return false; }
};

class StripOwner
{
public:
    virtual ~StripOwner() = default;
    // A column key the screen defines itself (a screen setting with no parameter row, v1's UI-only ParamSpecs): its
    // ColumnSpec (static storage), or null = the ParamSource's. The screen fills such a column's value in stripColumn
    // and applies its turns in stripTurn.
    virtual const ColumnSpec* stripSpec(std::string_view key) const
    {
        (void)key;
        return nullptr;
    }
    // Refines a column the shell filled from its ColumnSpec and value.
    virtual void stripColumn(int column0, ParamColumnModel& column) const { (void)column0, (void)column; }
    // Applies a turn itself: true = handled.
    virtual bool stripTurn(int column0, const ColumnSpec& spec, int detents, bool fine)
    {
        (void)column0, (void)spec, (void)detents, (void)fine;
        return false;
    }
    // The steps the column's turn spans (encoder acceleration cap), −1 = the spec's.
    virtual long long stripSteps(int column0, const ColumnSpec& spec, bool fine) const
    {
        (void)column0, (void)spec, (void)fine;
        return -1;
    }
    // Optional parameter scope override for the knob strip (std::nullopt = use the shell's focused trackScope).
    virtual std::optional<std::uint16_t> stripScope() const noexcept { return std::nullopt; }
};

// A body that shows a slot with presets (gui/core/Presets.h): the shell draws the slot's PRESET card in the context
// bar's slot E in place of the track box or the menu buttons (BACK in slot A then), opens the PRESETS browser from it
// and steps the presets with its ‹ ›.
class PresetOwner
{
public:
    virtual ~PresetOwner() = default;
    // The slot's source now (null: no card).
    virtual PresetSource* presetSource() const = 0;
};

class LeaveGuard
{
public:
    virtual ~LeaveGuard() = default;
    // Asked before the screen is left for `target` (empty = BACK): false = stay (the guard shows its own question).
    virtual bool mayLeave(std::string_view target) = 0;
};

// A body that holds on to the selected track: a pad of a track it does not take still plays, but the selection (and so
// the screen) stays where it is.
class SelectionKeeper
{
public:
    virtual ~SelectionKeeper() = default;
    // Asked before track `track` (1-based) is selected: true = keep the current selection.
    virtual bool keepsSelection(int track) const = 0;
};
} // namespace gui
