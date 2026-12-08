// What the effect panel knows of a PLUGIN slot (freesp16 PR #16's FX panel for a plug-in; plan §10.2): view
// "fx.plugin" — for the four slots of "fx.slots" (FxSlot order) the hosted plug-in's name, whether it is loaded,
// whether it has a screen (org.sixteen.screen/1 or /2) and the encoders' page; and the screen of the slot whose EDITOR
// is open. The plug-in host lives below the GUI (app/PluginHost), so the app keeps this view current; null = no plug-in
// host (plugins=0, tests): every PLUGIN slot shows PLUGIN UNAVAILABLE.
//
// The panel's encoders on a PLUGIN slot are parameter keys like any effect's (FxSlotView::columns): "<slot>.plugin.c1"
// … "c6" (slot fx1, fx2, send, master) = slots 1–6 of the plug-in's current remote-control page, "<slot>.plugin.mix" =
// MIX. SLOT MIX shows c1–c5 and MIX; EDITOR shows c1–c6 over the plug-in's screen.
//
// PRESETS (gui/screens/plugin/PluginPresets.h): each slot's source, which the panel's PRESETS lists.
//
// Commands (effects/Commands.md): fx.plugin.page (a = FxSlot, b = scope, c = ±pages), fx.plugin.editor (a = FxSlot,
// b = scope, c = 1 open / 0 close), fx.plugin.touch (a = phase 0 down / 1 drag / 2 up, b / c = the screen's pixel),
// fx.plugin.selector (a = 0 turn by b / 1 push, c = scope); fx.pluginSelect (popups/Commands.md).
#pragma once

#include "gui/render/DrawList.h"
#include "gui/screens/plugin/PluginPresets.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
struct FxPluginSlotView
{
    std::string_view name{}; // the plug-in's name; empty = none chosen (or the slot is not PLUGIN)
    bool loaded = false;     // the plug-in runs (else PLUGIN UNAVAILABLE: not installed, failed, not scanned yet)
    bool screen = false;     // it has a screen: the EDITOR | SLOT MIX toggle
    bool editor = false;     // its EDITOR is open
    std::string_view page{}; // the encoders' page name ("" = none)
    int pageIndex = 0, pageCount = 0;
    // PRESETS of the slot's plug-in: the tracks' library and popup (pluginPresetsList over it; null = no plug-in host).
    PluginPresetsView presets{};
};

struct FxPluginView
{
    std::array<FxPluginSlotView, 4> slots{}; // by FxSlot
    FxPluginSlotView device{};               // active DeviceView slot (when device.fx is active)
    std::uint32_t changes = 0;               // bumps when a name, page or the loaded state changes (the panel rebinds)
    // The open EDITOR's screen (null = none open, or not rendered yet): ARGB pixels, `stride` pixels per row.
    const std::uint32_t* pixels = nullptr;
    int width = 0, height = 0, stride = 0;
    std::uint64_t serial = 0; // bumps when the plug-in drew something
    // The same screen as the DrawList image the EDITOR draws: its own serial and the rectangles each render changed.
    Image image{};
};

inline const FxPluginSlotView& fxPluginOf(const FxPluginView* v, int slot) noexcept
{
    static constexpr FxPluginSlotView kNone{};
    return v == nullptr || slot < 0 || slot >= 4 ? kNone : v->slots[static_cast<std::size_t>(slot)];
}
} // namespace gui::screens
