// What TOUCH STRIP SETTING (USER1 / USER2) shows of the project's ribbon settings and the strip (v1 read the project's
// RibbonSettings and ui::m4::stripLive() directly): the view "utility.touchStrip", kept current by the app. The eight
// places of each set name their target parameter by its catalogue key; their BOTTOM / TOP VALUE (0–1 of the target's
// range) are the ParamSource values ribbon.userBottom / ribbon.userTop at scope set × 8 + place. Null = every place
// empty, the strip not touched.
#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace gui::screens::touchstrip
{
inline constexpr std::string_view kTouchStripView = "utility.touchStrip";
inline constexpr int kPlaces = 8; // the places of a USER set (RIB-004)

struct TouchStripView
{
    struct Place
    {
        std::string target; // the target's catalogue key ("" = empty place)
        std::string path;   // what the list shows: "MODULE › NAME" ("PLAYBACK › PITCH", "FX1 › CUT OFF")
    };
    std::array<std::array<Place, kPlaces>, 2> user {}; // USER1, USER2
    bool contact = false; // a finger on the strip (any mode)
    int position = 0;     // 0 (bottom) … 127 (top) while touched
    // SELECT PARAMETER's choices (static storage: the popup keeps the views), grouped by module; ribbon.assignItem's
    // c is the index into it. selectedSet / selectedPlace = the last ribbon.selectPlace.
    struct Target
    {
        std::string_view key, label, group;
    };
    std::vector<Target> targets;
    int selectedSet = 0, selectedPlace = 0;
    bool scratchMode = false;
    bool scrubDirect = false;
};
} // namespace gui::screens::touchstrip
