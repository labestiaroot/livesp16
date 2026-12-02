// What the PLUGIN page (track.plugin, freesp16 PR #16's OPEN UI) and a PLUGIN track's TRACK MENU show of the selected
// track's CLAP instrument in the current scene (plan §10.2): the plug-in, the encoders' page of its parameters (the
// CLAP remote-controls extension's pages of 8, or the host's own pages of six) and its org.sixteen.screen/2 canvas.
// The plug-in host lives below the GUI (app/PluginHost): the app keeps this view ("plugin.page") current and applies
// the commands of Commands.md. Null: no plug-in host (plugins=0, tests). BYPASS is the parameter plugin.bypass.
#pragma once

#include "gui/render/DrawList.h"

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui::screens
{
// One slot of the page: what an encoder (or a card of the page) shows.
struct PluginParamView
{
    std::string_view name;  // "" = an empty slot
    std::string_view value; // the value as the plug-in writes it
    float norm = 0;         // 0–1 in the parameter's range
    bool stepped = false, bipolar = false;
};

struct PluginPageView
{
    static constexpr int kSlots = 8; // a remote-controls page: encoders 1–6, then SHIFT + encoders 1–2
    enum class Status : std::uint8_t
    {
        None,    // the track holds no plug-in in this scene (or is not a PLUGIN track)
        Loading, // chosen, not running yet (the scan runs, or its scene is not live)
        Missing, // chosen but not installed, or it failed to start (`error` says why)
        Live
    };
    Status status = Status::None;
    std::string_view name, vendor, error;
    int page = 0, pages = 0; // the encoders' page and how many there are
    std::string_view pageName;
    std::array<PluginParamView, kSlots> slots {};
    bool shiftSlots = false; // slots 7–8 hold parameters on this page (SHIFT + encoders 1–2 turn them)
    // org.sixteen.screen/2: the plug-in draws its own page. While the page is shown the canvas is open and `screen`
    // holds its pixels (canvas pixels, at most 780 × 285: 1:1 on the unit's 800 × 480 panel).
    bool hasScreen = false, screenOpen = false;
    Image screen {};
    std::uint64_t changes = 0; // bumps whenever anything above changed (the screens' dirty())
};

// The slot encoder `knob` (0-based) shows and turns: 6 + knob with SHIFT when that slot holds a parameter.
inline int pluginSlot(const PluginPageView& v, int knob, bool shift) noexcept
{
    const int s = base::kKnobs + knob;
    return shift && v.shiftSlots && s < PluginPageView::kSlots && ! v.slots[static_cast<std::size_t>(s)].name.empty()
               ? s
               : knob;
}
} // namespace gui::screens
