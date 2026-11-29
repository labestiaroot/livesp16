// UTILITY's categories (SettingsHub.cpp, SettingsList.cpp). UTILITY opens on a panel of icon tiles, one per category,
// instead of v1's single long list. Each tile opens its category page, which the "SettingsList" body draws with that
// category's sections. The sub-pages a category opens (CHANNEL MAPPING, MIDI PORTS, LIBRARY LOCATIONS, …) take the
// category as their parent, so BACK and the breadcrumb go through it.
#pragma once

#include "gui/core/ScreenHost.h"
#include "gui/theme/Glyphs.h"

#include <memory>
#include <string_view>

namespace gui::screens::utility
{
struct Category
{
    std::string_view id;      // the category page's screen id
    std::string_view title;   // tile title, page title and knob strip tab
    std::string_view summary; // the tile's caption: what the page holds
    glyph::Kind icon;
};

inline constexpr Category kCategories[] = {
    {"utility.playback", "PLAYBACK", "Quantize, song, metronome", glyph::Kind::Play},
    {"utility.sync", "SYNC", "Clock source, Pro DJ Link", glyph::Kind::Sync},
    {"utility.midi", "MIDI", "In, out, ports, controllers", glyph::Kind::Midi},
    {"utility.pads", "PADS & STRIP", "Velocity, touch strip", glyph::Kind::Pads},
    {"utility.audio", "AUDIO", "Interface, output channels", glyph::Kind::Speaker},
    {"utility.display", "DISPLAY", "Brightness, theme, scale", glyph::Kind::Display},
    {"utility.system", "SYSTEM", "Standby, autosave, library", glyph::Kind::Utility},
    {"utility.info", "INFORMATION", "Version, disk space", glyph::Kind::Info},
};

inline bool isCategory(std::string_view id) noexcept
{
    for (const auto& c : kCategories)
        if (c.id == id)
            return true;
    return false;
}

// The panel's body ("SettingsHub").
std::unique_ptr<Widget> makeSettingsHub(const ScreenSpec&, const BodyArgs&);
// Forgets the panel's remembered tile (forgetUtilityFocus calls it).
void forgetHubFocus() noexcept;
} // namespace gui::screens::utility
