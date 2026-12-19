// UTILITY 2-Pane Modal layout & categories (PR-D2 D-16, D-19): shared between SettingsHub (`utility`) and
// SettingsList (`utility.*`). Left sidebar shows the 8 categories (PLAYBACK / SYNC / MIDI / PADS / AUDIO / DISPLAY /
// SYSTEM / INFO); right pane renders live settings inside L::modalPanel {88, 64, 1104, 640}.
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/ScreenHost.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"

#include <algorithm>
#include <memory>
#include <string_view>

namespace gui::screens::utility
{
struct Category
{
    std::string_view id;      // the category page's screen id
    std::string_view title;   // sidebar label, page title and knob strip tab
    std::string_view summary; // short descriptor
    glyph::Kind icon;
};

inline constexpr Category kCategories[] = {
    {"utility.playback", "PLAYBACK", "Follow, quantize, nudge, metronome", glyph::Kind::Play},
    {"utility.sync", "SYNC", "Clock source, Pro DJ Link", glyph::Kind::Sync},
    {"utility.midi", "MIDI", "In, out, ports, controllers", glyph::Kind::Midi},
    {"utility.pads", "PADS", "Velocity, touch strip", glyph::Kind::Pads},
    {"utility.audio", "AUDIO", "Buffer, interface, limiters, stretch", glyph::Kind::Speaker},
    {"utility.display", "DISPLAY", "Brightness, zoom, DSP, touch", glyph::Kind::Display},
    {"utility.system", "SYSTEM", "Standby, library, developer", glyph::Kind::Utility},
    {"utility.info", "INFO", "Version, disk space", glyph::Kind::Info},
};

inline constexpr int kCategoryCount = static_cast<int>(std::size(kCategories));

// Strict 4 lpx 2-pane modal geometry inside L::modalPanel {88, 64, 1104, 640} (titleBand y=64..120).
inline constexpr RectF kModalInner {104, 136, 1072, 552};
inline constexpr RectF kSidebarRect {104, 136, 240, 552};
inline constexpr RectF kPaneRect {360, 136, 816, 552};
inline constexpr float kSidebarDivX = 352.0f;
inline constexpr RectF sidebarItemRect(int i) noexcept
{
    return {104.0f, 136.0f + 68.0f * static_cast<float>(i), 240.0f, 64.0f};
}
static_assert(layout::onGrid(kModalInner) && layout::onGrid(kSidebarRect) && layout::onGrid(kPaneRect));
static_assert(layout::onGrid(sidebarItemRect(0)) && layout::onGrid(sidebarItemRect(kCategoryCount - 1)));
static_assert(layout::inside(layout::modalPanel, kModalInner));

inline bool isCategory(std::string_view id) noexcept
{
    for (const auto& c : kCategories)
        if (c.id == id)
            return true;
    return false;
}

inline int categoryIndexFor(std::string_view id) noexcept
{
    for (int i = 0; i < kCategoryCount; ++i)
        if (kCategories[static_cast<std::size_t>(i)].id == id)
            return i;
    if (id == "utility.channelMapIn" || id == "utility.channelMapOut" || id == "utility.midiPorts" ||
        id == "utility.controllers")
        return 2; // MIDI
    if (id == "utility.touchStrip.user1" || id == "utility.touchStrip.user2")
        return 3; // PADS
    if (id == "utility.audioDevice" || id == "utility.outputMap")
        return 4; // AUDIO
    if (id == "utility.library" || id == "utility.keyboardMap")
        return 6; // SYSTEM
    return 0;
}

inline int hitCategorySidebar(float x, float y) noexcept
{
    for (int i = 0; i < kCategoryCount; ++i)
    {
        const auto r = sidebarItemRect(i);
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h)
            return i;
    }
    return -1;
}

inline void drawCategorySidebar(DrawList& dl, const UiContext& ctx, int activeIndex)
{
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    for (int i = 0; i < kCategoryCount; ++i)
    {
        const auto& c = kCategories[static_cast<std::size_t>(i)];
        const auto r = sidebarItemRect(i);
        const bool active = i == activeIndex;
        dl.fill(r, active ? p.surface3 : p.surface2, rad);
        if (active)
        {
            dl.fill(r, p.accentWeak, rad);
            dl.fill({r.x, r.y, 4.0f, r.h}, p.accent, rad);
        }
        dl.stroke(r, active ? p.accent : p.border, active ? ctx.style.focusOutlineWidth : 1.0f, rad);
        glyph::draw(dl, c.icon, r.x + 14.0f, r.y + 18.0f, 24.0f, active ? p.accent : p.text2);
        dl.text(r.x + 48.0f, r.y + 32.0f, Align::Left, active ? TextStyleId::BodyStrong : TextStyleId::Label,
                active ? p.text1 : p.text2, c.title);
    }
    draw::vline(dl, kSidebarDivX, kModalInner.y, kModalInner.bottom(), p.borderStrong);
}

// The 2-pane modal bodies ("SettingsHub" for `utility`, "SettingsList" for `utility.*`).
std::unique_ptr<Widget> makeSettingsHub(const ScreenSpec&, const BodyArgs&);
std::unique_ptr<Widget> makeSettingsPane(const ScreenSpec&, const BodyArgs&, bool drawSidebar);
// Forgets the panel's remembered category (forgetUtilityFocus calls it).
void forgetHubFocus() noexcept;
} // namespace gui::screens::utility
