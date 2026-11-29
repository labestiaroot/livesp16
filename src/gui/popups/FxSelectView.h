// What SELECT FX lists (v1 ui/screens/effects/FxCatalogue.h listFor + FxSlots): the effects each slot kind may run, in
// SELECT FX order (UID-831: the reference ids in the reference order, then the extensions), and the effect each slot
// of the selected track holds in the current scene. The effect registry lives below the GUI (fx/), so the viewmodel
// keeps this view ("fx.select") current; null: a list with NONE only.
//
// A choice is the command "fx.select": a = slot (FxSlot), b = the scope (UiState::trackScope of the selected track),
// c = the index into the slot kind's list.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui::popups
{
enum class FxSlot : std::uint8_t
{
    Fx1,
    Fx2,
    Send,
    Master
};

struct FxChoice
{
    std::string_view label; // the grid label (PanelHints::gridLabel, else the effect's name)
    std::string_view icon;  // the EffectIcon id ("chorus", "ext" …)
    bool extension = false; // a P3 extension: the EXT badge
};

struct FxSelectView
{
    std::span<const FxChoice> insert, send, master; // per slot kind; NONE first
    std::array<int, 4> current {};                  // per FxSlot: the index of its effect, −1 = none listed
    FxSlot busPage = FxSlot::Send;                  // the bus slot MASTER/SEND FX shows (the page last shown)
};

// The knob-strip tab and SELECT FX title note of a slot (screens/effects.md "Knob strip").
constexpr std::string_view slotTab(FxSlot s) noexcept
{
    constexpr std::string_view t[] = {"FX1", "FX2", "SEND FX", "MASTER FX"};
    return t[static_cast<int>(s)];
}
constexpr bool isInsert(FxSlot s) noexcept
{
    return s == FxSlot::Fx1 || s == FxSlot::Fx2;
}
} // namespace gui::popups
