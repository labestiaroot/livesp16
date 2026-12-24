// What SELECT FX lists (v1 ui/screens/effects/FxCatalogue.h listFor + FxSlots): the effects each slot kind may run, in
// SELECT FX order (UID-831: the reference ids in the reference order, then the extensions), and the effect each slot
// of the selected track holds in the current scene. The effect registry lives below the GUI (fx/), so the viewmodel
// keeps this view ("fx.select") current; null: a list with NONE only.
//
// A choice is the command "fx.select": a = slot (FxSlot), b = the scope (UiState::trackScope of the selected track),
// c = the index into the slot kind's list. A choice marked `picker` (PLUGIN) opens SELECT EFFECT PLUGIN instead
// ("fx.pluginSelect": view FxPluginSelectView, its choice the command "fx.pluginSelect", same a and b, c = the index
// into `plugins`, −1 = NONE: the slot goes Off).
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

enum class FxGroup : std::uint8_t
{
    Stock = 0,
    Studio = 1,
    Plugin = 2
};

struct FxChoice
{
    std::string_view label; // the grid label (PanelHints::gridLabel, else the effect's name)
    std::string_view icon;  // the EffectIcon id ("chorus", "ext" …)
    bool extension = false; // a P3 extension: the EXT badge
    bool picker = false;    // PLUGIN: choosing it opens SELECT EFFECT PLUGIN (the plug-in is the choice)
    FxGroup group = FxGroup::Stock;
};

struct FxSelectView
{
    std::span<const FxChoice> insert, send, master; // per slot kind; NONE first
    std::array<int, 4> current{};                   // per FxSlot: the index of its effect, −1 = none listed
    FxSlot busPage = FxSlot::Send;                  // the bus slot MASTER/SEND FX shows (the page last shown)
    std::array<int, 3> insertGroupCounts{};
    std::array<int, 3> sendGroupCounts{};
    std::array<int, 3> masterGroupCounts{};
};

// What SELECT EFFECT PLUGIN lists (freesp16 PR #16's effect picker): the effect-capable CLAP plug-ins the scan found,
// A→Z, and the plug-in each slot of the selected track hosts in the current scene. Null: no plug-in host.
struct FxPluginChoice
{
    std::string_view id, name, vendor;
};
struct FxPluginSelectView
{
    std::span<const FxPluginChoice> plugins;
    std::array<int, 4> current{-1, -1, -1, -1}; // per FxSlot: the index of its plug-in in `plugins`, −1 = none listed
    int deviceCurrent = -1;                     // active DeviceView slot's plug-in index
    int sendBCurrent = -1;                      // Send B unit 0's plug-in index
    bool scanning = false;                      // the scan is still running: the list may grow
    std::string_view folder;                    // where to put .clap files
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
