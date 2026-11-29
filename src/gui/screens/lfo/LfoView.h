// The LFO DESTINATION list of the selected track (v1 ui/screens/lfo/Targets.h built it from the parameter registry's
// LFO targets and the FX slots): view "lfo.targets" — the rows in popup order without the group headers (NONE first,
// then PLAYBACK, AMP ENVELOPE, FX1 : <effect>, FX2 : <effect>, MIXER), the current one, and its on-screen name. The
// model keeps the destination as a ParamId (model::Lfo::destination, no catalogue row). Null = NONE.
#pragma once

#include <span>
#include <string_view>

namespace gui::screens
{
struct LfoTarget
{
    std::string_view name; // "PITCH", "FX1 CUT OFF"
    int id = -1;           // the target's ParamId, −1 = NONE
};

struct LfoTargetsView
{
    std::span<const LfoTarget> targets {};
    int current = 0;               // index of the current destination in targets (0 = NONE)
    std::string_view name = "NONE"; // the shown name (a stale target keeps its stored name)
    bool none = true;              // no destination
    bool stale = false;            // an FX target whose effect left its slot (LFO-013): text-3 + ⚠
};
} // namespace gui::screens
