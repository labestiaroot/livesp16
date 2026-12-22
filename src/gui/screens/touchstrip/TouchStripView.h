// What TOUCH STRIP SETTING (USER1 / USER2) shows of the project's ribbon settings and the strip (v1 read the project's
// RibbonSettings and ui::m4::stripLive() directly): the view "utility.touchStrip", kept current by the app. The eight
// places of each set name their target parameter by its catalogue key; their BOTTOM / TOP VALUE (0–1 of the target's
// range) are the ParamSource values ribbon.userBottom / ribbon.userTop at scope set × 8 + place. Null = every place
// empty, the strip not touched.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gui::screens::touchstrip
{
inline constexpr std::string_view kTouchStripView = "utility.touchStrip";
inline constexpr int kPlaces = 8; // the places of a USER set (RIB-004)

struct TouchStripView
{
    struct Place
    {
        std::string target; // the target's catalogue key or canonical CLAP/CC key ("" = empty place)
        std::string
            path; // what the list shows: "MODULE › NAME" ("PLAYBACK › PITCH", "PLUGIN › CUTOFF", "MIDI › CC 74")
        std::uint8_t kind = 0;    // 0 = Catalogue, 1 = ClapTrack, 2 = ClapFx, 3 = MidiCc
        std::uint8_t ccNo = 0;    // MIDI CC 0..119 (kind == 3)
        std::uint8_t channel = 0; // 0 = track default, 1..16 explicit (kind == 3)
        std::uint8_t flags = 0;   // bit 0: modulatable, bit 1: stepped
        std::uint16_t scope = 0;  // FX logical slot 0..173 (kind == 2)
        std::uint32_t clapId = 0; // CLAP parameter id (kind == 1 || 2)
        double minValue = 0.0;    // CLAP / CC range min
        double maxValue = 1.0;    // CLAP / CC range max
        bool stepped = false;     // true for stepped CLAP or MIDI CC
        std::string unit;         // optional unit suffix

        Place() = default;
        Place(std::string t, std::string p) : target(std::move(t)), path(std::move(p)) {}
    };
    std::array<std::array<Place, kPlaces>, 2> user{}; // USER1, USER2
    bool contact = false;                             // a finger on the strip (any mode)
    int position = 0;                                 // 0 (bottom) … 127 (top) while touched
    // SELECT PARAMETER's choices (static storage: the popup keeps the views), grouped by module; ribbon.assignItem's
    // c is the index into it. selectedSet / selectedPlace = the last ribbon.selectPlace.
    struct Target
    {
        std::string_view key, label, group;
        std::uint8_t layer = 0; // 0 = Track, 1 = Rack, 2 = Send
    };
    std::vector<Target> targets;
    std::vector<Target> extraTargets; // CLAP Track, CLAP FX, and MIDI CC targets (kept separate from catalogue targets)
    int selectedSet = 0, selectedPlace = 0;
    bool scratchMode = false;
    bool scrubDirect = false;
};
} // namespace gui::screens::touchstrip
