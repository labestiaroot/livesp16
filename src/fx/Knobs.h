// The FX parameter model (spec 02-features/effects/parameters.md FX-060…096; research docs/effects/parameters.md
// "SYNC conversion", "UI step law and SHIFT", CC BY 4.0; arithmetic operation for operation as the MIT model
// tools/fx/sync_convert.py). Message thread: the UI, the commands (core/commands/fx), the CC table
// builder and the catalogue files of the effects use it; the engine never does.
//
// Stored form (FX-060/061): every continuous FX parameter is a step fraction v = (i − lo)/(hi − 1 − lo) of its grid
// [lo, hi), by internal index k = 0…5. Time and rate parameters have a free and a sync grid (Family, FX-072).
//
// The knob sets (ported from v1 core/params/catalogue/fx_<name>.cpp, now plain data): fx/knobs/<name>.cpp defines one
// EffectParamSet per effect (two for the Compressor: bus and insert options), listed by effectParamSets(). The model
// stores a slot's six knobs as fx1.p1 … master.p6 step fractions (params/catalogue.def); these sets give their meaning
// per effect: key, labels, grids, SYNC family, per-slot defaults (FX-092/093), formatter. The EffectDescriptor names
// the same knobs "fx.<effect>.<key>" (fx/EffectRegistryOrder.h slotParamId).
#pragma once

#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace fx
{
using KnobFormatter = int (*)(float value, char* buf, int bufSize) noexcept;

// Slot mask bits (the same values as fx::SlotKind, which core may not include).
constexpr std::uint8_t kSlotInsert = 1, kSlotSend = 2, kSlotMaster = 4;

struct Grid // [lo, hi): steps lo…hi − 1
{
    std::int32_t lo = 0, hi = 2;
    constexpr std::int32_t span() const noexcept { return hi - 1 - lo; }
    friend constexpr bool operator==(Grid, Grid) = default;
};

// Time and rate families (FX-072); Plain = no SYNC form.
enum class Family : std::uint8_t
{
    Plain,
    Chorus,
    Flanger,
    Phaser,
    InsertDelay,
    SendDelay,
    DuckerAttack,
    DuckerRelease
};
Grid freeGrid(Family) noexcept; // Plain: {0, 2}
Grid syncGrid(Family) noexcept; // Plain: {0, 2}
bool hasSync(Family f) noexcept;

struct EffectParamDef
{
    std::string_view key, label, shortLabel; // ParamSpec id suffix, caption, ≤ 8 chars
    std::int8_t k = 0;                       // internal index (FX-060)
    Grid free{0, 101};                       // the free grid (Plain: the only grid)
    Grid sync{};                             // ignored unless the family has SYNC
    Family family = Family::Plain;
    float defInsert = 0.0f, defSend = 0.0f, defMaster = 0.0f; // step fractions (FX-092/093)
    bool bipolar = false;
    KnobFormatter format = nullptr; // null: the family's free-mode text (format())
};

struct EffectOptionDef // an enum/bool option row entry (type1/type2/sync/lookAhead or the effect's own)
{
    std::string_view key, label, shortLabel;
    std::span<const std::string_view> enumLabels{}; // empty = Bool
    float defInsert = 0.0f, defSend = 0.0f, defMaster = 0.0f;
};

struct EffectParamSet // what registerEffect recorded for one effect
{
    std::string_view effect;
    std::span<const EffectParamDef> params;
    std::span<const EffectOptionDef> options;
    std::uint8_t slotMask = 0;
    std::string_view featureFlag;
};

// The knob sets (fx/knobs/<name>.cpp; None and GainTest in Knobs.cpp).
extern const EffectParamSet kNoneParamSet, kGainTestParamSet, kChorusParamSet, kFlangerParamSet, kEq2ParamSet,
    kFilterParamSet, kDelayParamSet, kDelayBusParamSet, kReverbParamSet, kLofiParamSet, kDistortionParamSet,
    kCompressorBusParamSet, kCompressorInsertParamSet, kDuckerParamSet, kPhaserParamSet, kVpitchParamSet,
    kPluginParamSet, kUtilityParamSet, kStudioEqParamSet, kStudioCompParamSet, kAutoFilterParamSet,
    kSaturatorParamSet, kMasterLimiterParamSet, kMultiDelayParamSet, kMultiReverbParamSet;

// Every effect's knob sets, in the order above.
std::span<const EffectParamSet* const> effectParamSets() noexcept;
// The set of `effect` that covers `slot` (kSlotInsert / kSlotSend / kSlotMaster; 0 = the first one), null if none.
const EffectParamSet* effectParams(std::string_view effect, std::uint8_t slot = 0) noexcept;
const EffectParamDef* paramByK(const EffectParamSet&, int k) noexcept;
KnobFormatter freeFormatter(Family) noexcept; // the family's free-mode text (a def without its own format)
KnobFormatter syncFormatter(Family) noexcept; // the SYNC text ("1/4" …)
// The slot's default of def (kSlotInsert / kSlotSend / kSlotMaster).
float defaultFor(const EffectParamDef&, std::uint8_t slot) noexcept;

// Step law (FX-063): i = roundToInt(f32(lo + f32(v·(hi − 1 − lo)))) (half to even); v = f32(f32(i − lo)/f32(hi − 1 −
// lo)).
int stepIndex(float v, Grid) noexcept;
float valueOfStep(int i, Grid) noexcept;
float step(float v, Grid, int delta, int multiplier) noexcept;               // FX-063
int coarseMultiplier(Grid, Family, float v, bool sync, bool shift) noexcept; // FX-064 (our law)
float convertSync(float v, Family, bool toSync, double bpm) noexcept;        // FX-073 (float32 arithmetic)
float ccToValue(int cc, Grid) noexcept;                                      // FX-086
// FX-068 value text into buf (≤ n − 1 chars + NUL); returns the length.
int format(Family, float v, bool sync, char* buf, int n) noexcept;
// FX-1210 Ducker sync tables (Sixteen's own, by formula): sixteenths at step k = 0…127.
float duckerSixteenths(Family attackOrRelease, int k) noexcept;
// Beats (rates: per LFO cycle; delays: of delay) of sync step i (FX-072 divisions), and its "num/den" text.
float syncBeats(Family, int i) noexcept;
} // namespace fx
