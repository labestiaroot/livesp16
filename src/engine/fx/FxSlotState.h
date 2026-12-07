// Plain data of the FX slot bank: the scene snapshot the bridge prepares for a scene switch, the step locks the
// sequencer's lock applier passes, and the meter feed the effect panels read. Trivially copyable, fixed size, no
// engine state: prepared off the audio thread and installed (copy) at a block start.
//
// Unified 174-slot logical layout (ADR-TWL-02 / Dual Global Send, matching domain/ModelSlots.h):
//   0..95     Track[0..15] x Unit[0..5]   (insertSlot(track, unit))
//   96..159   RackBus[0..15] x Unit[0..3] (rackSlot(rack, unit))
//   160..163  Send A x Unit[0..3]         (sendASlot(unit), kSendASlotBase = 160, compat kSendSlotBase = 160)
//   164..167  Send B x Unit[0..3]         (sendBSlot(unit), kSendBSlotBase = 164)
//   168..173  Master x Unit[0..5]         (masterSlot(unit), kMasterSlotBase = 168)
//
// Sparse 462-slot physical engine layout (ADR-TWL-05, PR-MR-03 / PR-MR-05):
//   0..383    TrackChain[0..63] x Unit[0..5] (sparseInsertSlot(chain, unit), fxMap_[rack][track])
//   384..447  RackBus[0..15] x Unit[0..3]    (sparseRackSlot(rack, unit))
//   448..451  Send A x Unit[0..3]            (sparseSendASlot(unit), kSparseSendASlotBase = 448)
//   452..455  Send B x Unit[0..3]            (sparseSendBSlot(unit), kSparseSendBSlotBase = 452)
//   456..461  Master x Unit[0..5]            (sparseMasterSlot(unit), kSparseMasterSlotBase = 456)
// Type index: the position in the slot kind's list (fx/EffectRegistryOrder.h engineTypes), -1 = Off.
// Knob k: the effect's internal index (FX-060, fx::EffectParamDef::k), not the page position.
#pragma once

#include "base/Limits.h"
#include "model/Enums.h"
#include "model/Track.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace engine::fxbank
{
constexpr int kInsertUnits = base::kTrackChainMax;            // 6
constexpr int kInsertSlots = base::kTracks * kInsertUnits;    // 96
constexpr int kRackUnits = base::kRackChainMax;               // 4
constexpr int kRackSlots = base::kRackBuses * kRackUnits;     // 64
constexpr int kRackSlotBase = kInsertSlots;                   // 96
constexpr int kSendUnits = base::kSendChainMax;                  // 4
constexpr int kSendBuses = base::kSendBuses;                     // 2
constexpr int kSendASlotBase = kRackSlotBase + kRackSlots;       // 160
constexpr int kSendSlotBase = kSendASlotBase;                    // backward-compat alias
constexpr int kSendSlot = kSendASlotBase;                        // Send A unit 0
constexpr int kSendBSlotBase = kSendASlotBase + kSendUnits;      // 164
constexpr int kSendBSlot = kSendBSlotBase;                       // Send B unit 0
constexpr int kMasterUnits = base::kMasterChainMax;              // 6
constexpr int kMasterSlotBase = kSendASlotBase + kSendBuses * kSendUnits; // 168
constexpr int kMasterSlot = kMasterSlotBase;                     // Master unit 0
constexpr int kFxSlots = base::kTotalFxChainSlots;               // 174 (logical)
constexpr int kSlotOptions = 8;

// Physical sparse 462-slot engine pool constants (ADR-TWL-05, PR-MR-03 / PR-MR-05).
constexpr int kMaxTrackChains = base::kMaxActiveTrackChains;                    // 64
constexpr int kTrackChainCount = kMaxTrackChains;                               // 64
constexpr int kSparseInsertSlots = kMaxTrackChains * kInsertUnits;              // 384
constexpr int kSparseRackSlotBase = kSparseInsertSlots;                         // 384
constexpr int kSparseSendASlotBase = kSparseRackSlotBase + kRackSlots;          // 448
constexpr int kSparseSendSlotBase = kSparseSendASlotBase;                       // backward-compat alias
constexpr int kSparseSendBSlotBase = kSparseSendASlotBase + kSendUnits;         // 452
constexpr int kSparseMasterSlotBase = kSparseSendASlotBase + kSendBuses * kSendUnits; // 456
constexpr int kSparseFxSlots = base::kSparseTotalFxChainSlots;                  // 462
constexpr int kSparseMaskWords = 8;                                             // 512 >= 462 bits

static_assert(kMasterSlotBase + kMasterUnits == kFxSlots, "FX slot count must match base::kTotalFxChainSlots");
static_assert(kSparseMasterSlotBase + kMasterUnits == kSparseFxSlots,
              "Sparse FX slot count must match base::kSparseTotalFxChainSlots");
static_assert(kSparseFxSlots <= kSparseMaskWords * 64, "Sparse FX mask words hold one bit per slot");

constexpr int insertSlot(int track, int unit) noexcept
{
    return kInsertUnits * track + unit;
}

constexpr int rackSlot(int rack, int unit) noexcept
{
    return kRackSlotBase + kRackUnits * rack + unit;
}

constexpr int sendASlot(int unit = 0) noexcept
{
    return kSendASlotBase + unit;
}

constexpr int sendBSlot(int unit = 0) noexcept
{
    return kSendBSlotBase + unit;
}

constexpr int sendBusSlot(int bus, int unit = 0) noexcept
{
    return kSendASlotBase + bus * kSendUnits + unit;
}

constexpr int sendSlot(int unit = 0) noexcept
{
    return sendASlot(unit);
}

constexpr int masterSlot(int unit = 0) noexcept
{
    return kMasterSlotBase + unit;
}

constexpr int sparseInsertSlot(int chain, int unit) noexcept
{
    return kInsertUnits * chain + unit;
}

constexpr int sparseRackSlot(int rack, int unit) noexcept
{
    return kSparseRackSlotBase + kRackUnits * rack + unit;
}

constexpr int sparseSendASlot(int unit = 0) noexcept
{
    return kSparseSendASlotBase + unit;
}

constexpr int sparseSendBSlot(int unit = 0) noexcept
{
    return kSparseSendBSlotBase + unit;
}

constexpr int sparseSendBusSlot(int bus, int unit = 0) noexcept
{
    return kSparseSendASlotBase + bus * kSendUnits + unit;
}

constexpr int sparseSendSlot(int unit = 0) noexcept
{
    return sparseSendASlot(unit);
}

constexpr int sparseMasterSlot(int unit = 0) noexcept
{
    return kSparseMasterSlotBase + unit;
}

struct FxSlotSettings
{
    std::int8_t type = -1;                 // -1 = Off
    std::uint8_t bypass = 0;               // FX-044/045 inserts, FX-046 Send/Master
    std::uint8_t optionMask = 0;           // which of options[] are set
    model::SidechainSource sidechain {};   // optional external sidechain key (ADR-TWL-03)
    float params[base::kKnobs]{};          // stored step fractions, internal index k (FX-060)
    std::int16_t options[kSlotOptions]{};  // EffectBase::setOption(i, options[i]) for each set bit i
};

// One scene's FX (FX-004/045, OQ-12): applied at the switch block (FxSlotBank::applyScene).
struct FxSlotState
{
    std::uint8_t scene = 0;
    std::uint8_t fxMode = 0;     // fx::FxMode
    std::uint32_t quirkMask = 0; // FxShell kQuirkProfile* (project-wide; repeated here so one install is complete)
    std::array<FxSlotSettings, kFxSlots> slot{};
};

// The FX p-locks of one step of one track (FX-078..080): FX1 = unit 0, FX2 = unit 1; bit k of mask = k locked; the
// lock applies only while the slot holds `type` (FX-080).
struct FxStepLocks
{
    std::uint8_t mask[2]{};
    float value[2][base::kKnobs]{};
    std::int8_t type[2]{-1, -1};
};

// Effect panel feed (UID-834), published once per period with the engine's other feeds.
struct FxMeterFeed
{
    std::uint64_t blockIndex = 0;
    std::int16_t meteredSlot = -1;     // logical slot whose IN/OUT peaks are measured, -1 = none
    std::int16_t meteredPhysical = -1; // physical sparse slot (0..461), -1 = none
    std::int16_t meteredRack = -1;     // rack/scene for Track/Rack slots, -1 = none
    float inPeak = 0.0f, outPeak = 0.0f;
    float telemetry[2]{};                         // the metered slot's current effect: telemetry(0), telemetry(1)
    std::array<std::uint64_t, 3> runningMask {};  // bit s = slot s has an effect running (192 >= 170 bits)
    std::uint32_t triggerFlash = 0;               // tracks triggered in the last block (Ducker SOURCE flash)
    std::array<std::int8_t, kFxSlots> current{};  // current type index per slot, -1 = Off
    std::array<float, base::kRacks> rackGrDb{};   // max gain reduction (dB) across each Rack's 4 FX units

    constexpr bool isRunning(int slot) const noexcept
    {
        if (slot < 0 || slot >= kFxSlots)
            return false;
        const auto s = static_cast<std::size_t>(slot);
        return ((runningMask[s >> 6] >> (s & 63u)) & 1u) != 0;
    }

    constexpr void setRunning(int slot, bool on) noexcept
    {
        if (slot < 0 || slot >= kFxSlots)
            return;
        const auto s = static_cast<std::size_t>(slot);
        const std::uint64_t bit = std::uint64_t {1} << (s & 63u);
        if (on)
            runningMask[s >> 6] |= bit;
        else
            runningMask[s >> 6] &= ~bit;
    }
};

// Compatibility bit-shift helper for 192-bit runningMask expressions like `(feed.runningMask >> kMasterSlot) & 1u`.
constexpr std::uint64_t operator>> (const std::array<std::uint64_t, 3>& mask, int shift) noexcept
{
    if (shift < 0 || shift >= 192)
        return 0;
    const int word = shift >> 6;
    const int bit = shift & 63;
    std::uint64_t lo = mask[static_cast<std::size_t>(word)] >> bit;
    if (bit != 0 && word + 1 < 3)
        lo |= mask[static_cast<std::size_t>(word + 1)] << (64 - bit);
    return lo;
}

static_assert(std::is_trivially_copyable_v<FxSlotState> && std::is_trivially_copyable_v<FxStepLocks> &&
                  std::is_trivially_copyable_v<FxMeterFeed>,
              "FX bank data crosses threads by copy");
static_assert(kFxSlots <= 192, "FxMeterFeed::runningMask holds one bit per slot");
} // namespace engine::fxbank
