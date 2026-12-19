// The UTILITY screens' own column table (plan §12.2): the device / user settings and the project MIDI switches the
// UTILITY list, its sub-pages and TOUCH STRIP SETTING edit, which v2 keeps out of the parameter catalogue
// (params/catalogue.def holds the model's parameters only). One entry per v1 setting id, with v1's label, kind, range,
// default and display text (v1 core/params/catalogue/settings.cpp, midi.cpp, track.cpp, transport.cpp, scene.cpp,
// project.cpp, arrangement.cpp, ribbon.cpp, fx.cpp, sampling.cpp; services/settings/ProjectSettings.cpp and Prefs.cpp).
//
// The screens read and write these values through the host's ParamSource by key, as every other value; the app's
// ParamSource routes the keys to the settings store (preferences) or the project (the MIDI switches and channel maps)
// and answers spec(key) from this table. Per-port values use scope = the port (0–7), the channel maps scope = the track
// (0–15), TOUCH STRIP SETTING's BOTTOM / TOP VALUE scope = set × 8 + place (v1's engine scopes).
//
// Static storage, built at compile time; lookups are a linear search (a few dozen keys, message thread).
#pragma once

#include "base/Limits.h"
#include "gui/core/ColumnSpec.h"
#include "params/Ids.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens::utility
{
struct Setting
{
    params::SettingId id = params::SettingId::Count_;
    std::string_view key;
    ColumnSpec column;
    float defaultValue = 0;
    bool trackDefault = false; // the default is the scope's track + 1 (the channel maps: track n ↔ channel n, SET-002)

    float defaultAt(std::uint16_t scope) const noexcept
    {
        return trackDefault ? static_cast<float>((scope & (base::kTracks - 1)) + 1) : defaultValue;
    }
};

// Typed lookup by SettingId (O(1) exhaustive switch); null for browse-only backend settings or Count_.
const Setting* findSetting(params::SettingId id) noexcept;
// String-boundary wrapper ("midi.portMode", not "midi.portMode#2"); null when the key is not a UTILITY setting.
const Setting* findSetting(std::string_view key) noexcept;
std::span<const Setting> allSettings() noexcept;
} // namespace gui::screens::utility
