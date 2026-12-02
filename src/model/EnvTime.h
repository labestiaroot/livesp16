// Amp-envelope time map, curve and stage enums (spec 02-features/amp-envelope.md ENV-001…003, ENV-011). Pure functions
// shared by the engine (engine/mod/AmpEnvelope*, which turns them into per-sample-rate tables once in prepare()) and
// the view-models (AMP ENVELOPE captions, the envelope thumbnail).
//
//   display index  0–127 finite; 128 = INFINITY (HOLD and RELEASE only, one detent past 127, UI-231)
//   stored value   the model's 0–1 (model::AmpEnvelope): attack index / 127; hold and release index / 128 for 0–127
//                  and exactly 1.0 for INFINITY (ENV-001/002: their finite values stay below 1). These are the
//                  catalogue's modelScale factors (env.attack 1/127, env.hold / env.release 1/128).
//   units          the stock firmware's time table (FW 1.6, tables 0x008a8c48 / 0x008a8e48, fn_000c8b2c…): piecewise
//                  linear in the index, 0…1 by 0.05, …2 by 0.1, …8 by 0.2, …16 by 0.25, then by 0.5, 1 and 2 up to 64
//                  (attack at 127; hold / release at 126, 127 = 65); a unit is a 1/16 note at 120 BPM
//   seconds        sync off: units × 125 ms (the stock's U × 5512.5 samples at 44.1 kHz); sync on: units 1/16 notes
//                  of the tempo (ENV-003), units × 15 / bpm
//
// So a stock project's index plays the stock's time: HOLD 18 = 0.9 units = 112.5 ms.
#pragma once

#include "model/Enums.h"

#include <cstdint>

namespace model::ampenv
{
using EnvCurve = EnvelopeCurve;
enum class EnvStage : std::uint8_t
{
    Attack,
    Hold,
    Release
};

inline constexpr std::uint8_t kMaxFiniteIndex = 127; // last finite display value
inline constexpr std::uint8_t kInfinityIndex = 128;  // HOLD / RELEASE "INF" (attack has none: clamped to 127)
inline constexpr double kUnitSeconds = 0.125;        // a time unit with sync off (a 1/16 note at 120 BPM)

constexpr bool hasInfinity(EnvStage s) noexcept
{
    return s != EnvStage::Attack;
}
// The index the engine and the UI use for a raw value (ParamChange value, lock value): rounded, clamped to 0–127, or to
// 0–128 for a stage with INFINITY.
std::uint8_t clampIndex(EnvStage, float value) noexcept;
constexpr bool isInfinite(EnvStage s, std::uint8_t index) noexcept
{
    return hasInfinity(s) && index >= kInfinityIndex;
}

// The stage's length in time units (1/16 notes) of a finite index (INFINITY reads as 127).
double envUnits(EnvStage, std::uint8_t index) noexcept;
// ENV-002/003: the stage's length in seconds; +infinity for INFINITY. `bpm` is read only when `sync` (clamped 20–999).
float envSeconds(EnvStage, std::uint8_t index, bool sync, double bpm) noexcept;
double envSecondsExact(EnvStage, std::uint8_t index, bool sync, double bpm) noexcept; // the same in double (tables)

// ENV-001: the model's normalised value (model::AmpEnvelope::attack / hold / release) of a display index and back.
double storedFromIndex(EnvStage, std::uint8_t index) noexcept;
std::uint8_t indexFromStored(EnvStage, double) noexcept; // hold / release ≥ 1.0 → 128; attack ≥ 1.0 → 127

// Caption text of a stage value: "0 ms", "50 ms", "113 ms", "1.25 s", "8.00 s", "INF", or with sync the 1/16 notes
// ("0.25 ST", "16 ST"). Returns the
// number of characters written (snprintf semantics); no allocation.
int formatEnvTime(EnvStage, std::uint8_t index, bool sync, char* buf, int bufSize) noexcept;
} // namespace model::ampenv
