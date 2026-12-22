// The LFO DESTINATION list and 4-target modulation matrix of the selected track: view "lfo.targets" — auto-discovered
// rows in popup order (NONE first, then PLAYBACK, AMP ENV, active FX1..FX3 built-in or CLAP, active CLAP INST, MIXER,
// and remaining groups), plus the 4 bipolar target slots (T1..T4) and Touch-to-Learn state.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui::screens
{
inline constexpr int kLfoTargetSlots = 4;

struct LfoTarget
{
    std::string_view name{};  // Display label ("PITCH", "FX1: COMP THRESH", "SEND B", "INST: CUTOFF")
    int id = -1;              // Catalogue ParamId, -1 = NONE or CLAP
    std::string_view group{}; // ListPopup group header ("PLAYBACK", "AMP ENV", "FX1", "FX2", "FX3", "INST", "MIXER")
    std::string_view key{};   // Destination string ("", catalogue key, "clap.fx:<unit>:<id>", "clap.inst:<id>")
    int fxUnit = 0;           // Track FX unit index 0..2
    std::uint32_t clapParamId = 0; // CLAP parameter id (0 for non-CLAP)
};

struct LfoTargetRow
{
    std::string_view destination{}; // Raw destination string ("" = inactive)
    std::string_view label{};       // Display label ("NONE" / resolved target label / stale fallback)
    int depth = 0;                  // Bipolar percentage [-100, +100]
    int targetIndex = 0;            // Index into LfoTargetsView::targets (0 = NONE)
    bool active = false;            // True when slot has a non-empty destination
    bool stale = false;             // True when destination is no longer present in active auto-discover list
    bool learnArmed = false;        // True when Touch-to-Learn is armed on this slot
};

struct LfoTargetsView
{
    std::span<const LfoTarget> targets{};
    int current = 0;                // Slot 0 index in targets (0 = NONE)
    std::string_view name = "NONE"; // Slot 0 shown name (a stale target keeps its stored name)
    bool none = true;               // Slot 0 has no destination
    bool stale = false;             // Slot 0 destination is stale (LFO-013)
    std::array<LfoTargetRow, kLfoTargetSlots> slots{};
    bool learnActive = false;
    int learnSlot = -1;
};
} // namespace gui::screens
