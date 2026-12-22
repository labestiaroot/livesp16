// What the effect screens and TRACK MENU's FX cards know about the effect slots (v1 ui/screens/effects/FxSlots.h
// FxSlotAccess, read through fx::environment()): view "fx.slots" — the four slots of the selected track in the
// current scene (FX1 / FX2 inserts, the scene's SEND and MASTER), each with the effect it holds, its name and icon,
// its bypass and the six knob keys its strip binds. The app fills it from the model's effect slots and the effect
// descriptors; null = every slot NONE (v1's fresh slots). Edits go through UiCommands (Commands.md).
#pragma once

#include "base/Limits.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui
{
class PresetSource;
}

namespace gui::screens
{
enum class FxSlot : std::uint8_t
{
    Fx1,
    Fx2,
    Send,
    Master
};

// View "fx.presets": the preset sources of the four slots of the selected track in the current scene (gui/core/
// Presets.h; app/FxPresetSource: a built-in effect's presets, or the plug-in's in a PLUGIN slot), by FxSlot. The
// effect screens hand the shown slot's to the shell (PresetOwner): its PRESET card in the context bar. Null: none.
struct FxPresetsView
{
    std::array<PresetSource*, 4> slots{};
    PresetSource* sendB = nullptr;
    PresetSource* device = nullptr;
};

// Knob-strip tab and SELECT FX title note of a slot (screens/effects.md "Knob strip").
constexpr std::string_view fxTab(FxSlot s) noexcept
{
    constexpr std::string_view t[] = {"FX1", "FX2", "SEND FX", "MASTER FX"};
    return t[static_cast<int>(s)];
}
// v1's NONE id; an empty id means the same (FX-091: a fresh slot is Off).
constexpr bool fxIsNone(std::string_view id) noexcept
{
    return id.empty() || id == "none";
}

// FX mode of the scene (FX-008: SEND disables MASTER, MASTER disables SEND; BOTH is the default).
enum class FxMode : std::uint8_t
{
    Both,
    Send,
    Master
};
constexpr bool fxIsInsert(FxSlot s) noexcept
{
    return s == FxSlot::Fx1 || s == FxSlot::Fx2;
}
constexpr bool fxActive(FxSlot s, FxMode m) noexcept // the slot runs in FX mode m
{
    return fxIsInsert(s) || m == FxMode::Both || (s == FxSlot::Send) == (m == FxMode::Send);
}
constexpr std::string_view fxModeName(FxMode m) noexcept
{
    constexpr std::string_view n[] = {"BOTH", "SEND", "MASTER"};
    return n[static_cast<int>(m)];
}

// One option of the effect's option row (enum / bool parameter), as the effect's UI spec shows it (UID-215/827).
struct FxOptionView
{
    enum class Control : std::uint8_t
    {
        None, // no option here
        Toggle,
        Segmented,
        Selector
    };
    std::string_view key{}; // the parameter
    Control control = Control::None;
    int cell = -1; // 0–5, the option cell it sits in
};

struct FxSlotView
{
    std::string_view effect{}; // descriptor id; empty / "none" = NONE
    std::string_view name{};   // display name ("DELAY"); empty = the id
    std::string_view icon{};   // icon id (EffectIcon); empty = the effect id's own, else EXT
    bool bypass = false;
    // The strip's six knob keys (the synced forms while the effect's SYNC is on); empty = an empty column.
    std::array<std::string_view, base::kKnobs> columns{};
    std::array<FxOptionView, base::kKnobs> options{}; // descriptor option order (≤ 6)
    int bracketOption = -1;        // UID-828: the option bracketed to knobs (LO-FI PRE | POST), -1 = none
    std::uint8_t bracketKnobs = 0; // bit n = knob n + 1
    bool mixHint = false;          // UID-837: knob 6 (MIX) defaults to 0 and is 0 now
    bool sync = false;             // the effect's SYNC is on (the visual reads rates / times on the beat grid)
    std::string_view visual{};     // the visual kind (lfoCurve, eqCurve, meters …; effects/visuals/), "none" = none
};

struct FxSlotsView
{
    std::array<FxSlotView, 4> slots{}; // by FxSlot (Fx1, Fx2, SendA, Master)
    FxSlotView sendB{};                // Send B unit 0 (global slot 164)
    int busPage = 0;                   // 0 = Send A, 1 = Master, 2 = Send B
    FxMode mode = FxMode::Both;        // the current scene's FX mode (the bus page)
    std::uint32_t changes = 0;         // bumps on every change (strips rebind)
};

// Active DeviceChain slot view ("fx.deviceSlot") across all 5 scopes:
// Track (0..95), Rack Bus (96..159), Send A (160..163), Send B (164..167), Master (168..173).
struct DeviceSlotView
{
    int scope = 0; // DeviceScope (0=Master, 1=Scene/Rack, 2=Track, 3=SendA, 4=SendB)
    int rack = 0;  // 0..15
    int bus = 0;   // 0..15 (track, rack, or send bus 0..1)
    int unit = 0;  // 0..5 (or 0..3)
    int capacity = base::kTrackChainMax;
    int globalSlot = 0; // 0..173
    FxMode mode = FxMode::Both;
    bool activeInMode = true;
    int sidechainKind = 0;         // model::BusKind (0=None, 1=Track, 2=Rack, 3=Send, 4=Master)
    int sidechainIndex = 0;        // 0..15
    int sidechainRack = -1;        // -1=host rack, 0..15=cross-rack
    std::uint8_t sidechainTap = 0; // model::SidechainTap (0=PostFader, 1=PreFader, 2=PostInsert)
    bool afsActive = false;
    FxSlotView slot{};
    std::uint32_t changes = 0;
};

// View "fx.live": the live telemetry of the slot the panel metered with command `fx.meter` (UID-834; the engine
// measures one slot at a time). Null or !valid = none (no engine, or another slot is metered): the visual draws idle.
struct FxLiveView
{
    bool valid = false;
    std::array<float, 2> in{}, out{}; // IN / OUT peaks, linear (the engine measures the slot's sum: L = R)
    std::array<float, 2> telemetry{}; // the effect's telemetry(0), (1): Compressor GR, Ducker envelope, A/D LIMIT
    std::uint32_t triggerMask = 0;    // bit t = track t + 1 triggered in the last block (the Ducker's SOURCE flash)
    static constexpr int kSpectrumBins = 32;
    bool spectrumValid = false;
    std::array<float, kSpectrumBins> spectrum{};
    bool afsActive = false;
};

inline const FxSlotView& fxSlotOf(const FxSlotsView* v, FxSlot s) noexcept
{
    static constexpr FxSlotView kNone{};
    return v == nullptr ? kNone : v->slots[static_cast<std::size_t>(s)];
}
} // namespace gui::screens
