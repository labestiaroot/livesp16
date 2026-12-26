// Plain data of the FX slot bank: the scene snapshot the bridge prepares for a scene switch, the step locks the
// sequencer's lock applier passes, and the meter feed the effect panels read. Trivially copyable, fixed size, no
// engine state: prepared off the audio thread and installed (copy) at a block start.
//
// Unified 103-slot logical layout (Pro Groovebox 3/3/2/2/3, matching domain/ModelSlots.h):
//   0..47     Track[0..15] x Unit[0..2]   (insertSlot(track, unit))
//   48..95    RackBus[0..15] x Unit[0..2] (rackSlot(rack, unit))
//   96..97    Send A x Unit[0..1]         (sendASlot(unit), kSendASlotBase = 96, compat kSendSlotBase = 96)
//   98..99    Send B x Unit[0..1]         (sendBSlot(unit), kSendBSlotBase = 98)
//   100..102  Master x Unit[0..2]         (masterSlot(unit), kMasterSlotBase = 100)
//
// Sparse 439-slot physical engine layout (ADR-TWL-05, Pro Groovebox 128 chains):
//   0..383    TrackChain[0..127] x Unit[0..2] (sparseInsertSlot(chain, unit), fxMap_[rack][track])
//   384..431  RackBus[0..15] x Unit[0..2]     (sparseRackSlot(rack, unit))
//   432..433  Send A x Unit[0..1]             (sparseSendASlot(unit), kSparseSendASlotBase = 432)
//   434..435  Send B x Unit[0..1]             (sparseSendBSlot(unit), kSparseSendBSlotBase = 434)
//   436..438  Master x Unit[0..2]             (sparseMasterSlot(unit), kSparseMasterSlotBase = 436)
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
constexpr int kInsertUnits = base::kTrackChainMax;                        // 3
constexpr int kInsertSlots = base::kTracks * kInsertUnits;                // 48
constexpr int kRackUnits = base::kRackChainMax;                           // 3
constexpr int kRackSlots = base::kRackBuses * kRackUnits;                 // 48
constexpr int kRackSlotBase = kInsertSlots;                               // 48
constexpr int kSendUnits = base::kSendChainMax;                           // 2
constexpr int kSendBuses = base::kSendBuses;                              // 2
constexpr int kSendASlotBase = kRackSlotBase + kRackSlots;                // 96
constexpr int kSendSlotBase = kSendASlotBase;                             // backward-compat alias
constexpr int kSendSlot = kSendASlotBase;                                 // Send A unit 0
constexpr int kSendBSlotBase = kSendASlotBase + kSendUnits;               // 98
constexpr int kSendBSlot = kSendBSlotBase;                                // Send B unit 0
constexpr int kMasterUnits = base::kMasterChainMax;                       // 3
constexpr int kMasterSlotBase = kSendASlotBase + kSendBuses * kSendUnits; // 100
constexpr int kMasterSlot = kMasterSlotBase;                              // Master unit 0
constexpr int kFxSlots = base::kTotalFxChainSlots;                        // 103 (logical)
constexpr int kSlotOptions = 8;

// Physical sparse 439-slot engine pool constants (ADR-TWL-05, Pro Groovebox 128 chains).
constexpr int kMaxTrackChains = base::kMaxActiveTrackChains;                          // 128
constexpr int kTrackChainCount = kMaxTrackChains;                                     // 128
constexpr int kTrackChainMaskWords = (kMaxTrackChains + 63) / 64;                     // 2 words (128 bits)
constexpr int kSparseInsertSlots = kMaxTrackChains * kInsertUnits;                    // 384
constexpr int kSparseRackSlotBase = kSparseInsertSlots;                               // 384
constexpr int kSparseSendASlotBase = kSparseRackSlotBase + kRackSlots;                // 432
constexpr int kSparseSendSlotBase = kSparseSendASlotBase;                             // backward-compat alias
constexpr int kSparseSendBSlotBase = kSparseSendASlotBase + kSendUnits;               // 434
constexpr int kSparseMasterSlotBase = kSparseSendASlotBase + kSendBuses * kSendUnits; // 436
constexpr int kSparseFxSlots = base::kSparseTotalFxChainSlots;                        // 439
constexpr int kSparseMaskWords = (kSparseFxSlots + 63) / 64;                          // 7 words (448 >= 439 bits)

static_assert(kMaxTrackChains > 0 && kMaxTrackChains <= 128,
              "fxMap int8_t cell holds chain indices 0..127 (-1 = unassigned)");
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
    std::int8_t type = -1;                // -1 = Off
    std::uint8_t bypass = 0;              // FX-044/045 inserts, FX-046 Send/Master
    std::uint8_t optionMask = 0;          // which of options[] are set
    model::SidechainSource sidechain{};   // optional external sidechain key (ADR-TWL-03)
    float params[base::kKnobs]{};         // stored step fractions, internal index k (FX-060)
    std::int16_t options[kSlotOptions]{}; // EffectBase::setOption(i, options[i]) for each set bit i
};

// One scene's FX (FX-004/045, OQ-12): applied at the switch block (FxSlotBank::applyScene).
struct FxSlotState
{
    std::uint8_t scene = 0;
    std::uint8_t fxMode = 0;     // fx::FxMode
    std::uint32_t quirkMask = 0; // FxShell kQuirkProfile* (project-wide; repeated here so one install is complete)
    std::array<FxSlotSettings, kFxSlots> slot{};
};

// The FX p-locks of one step of one track (FX-078..080, PR-B6C): FX1 = unit 0, FX2 = unit 1, FX3 = unit 2; bit k of
// mask = k locked; change[u][k] carries model::LockChange (0 Revert/STEP, 1 Hold/LATCH, 2 Glide, 3 Ring); the lock
// applies only while the slot holds `type` (FX-080).
static_assert(base::kTrackChainMax == 3, "FxStepLocks::type initializer matches base::kTrackChainMax");
struct FxStepLocks
{
    std::uint8_t mask[base::kTrackChainMax]{};
    float value[base::kTrackChainMax][base::kKnobs]{};
    std::int8_t type[base::kTrackChainMax]{-1, -1, -1};
    std::uint8_t change[base::kTrackChainMax][base::kKnobs]{};
};

// Effect panel feed (UID-834), published once per period with the engine's other feeds.
struct FxMeterFeed
{
    std::uint64_t blockIndex = 0;
    std::int16_t meteredSlot = -1;     // logical slot whose IN/OUT peaks are measured, -1 = none
    std::int16_t meteredPhysical = -1; // physical sparse slot (0..461), -1 = none
    std::int16_t meteredRack = -1;     // rack/scene for Track/Rack slots, -1 = none
    float inPeak = 0.0f, outPeak = 0.0f;
    float telemetry[2]{};                        // the metered slot's current effect: telemetry(0), telemetry(1)
    std::array<std::uint64_t, 3> runningMask{};  // bit s = slot s has an effect running (192 >= 170 bits)
    std::uint32_t triggerFlash = 0;              // tracks triggered in the last block (Ducker SOURCE flash)
    std::array<std::int8_t, kFxSlots> current{}; // current type index per slot, -1 = Off
    std::array<float, base::kRacks> rackGrDb{};  // max gain reduction (dB) across each Rack's 4 FX units
    std::array<float, 2> inPeakStereo{};
    std::array<float, 2> outPeakStereo{};
    float grDb = 0.0f;
    float scDb = -96.0f;
    float lfoPhase01 = 0.0f;
    float envFollow01 = 0.0f;
    float correlation = 1.0f;
    std::array<float, 8> delayTapLevels{};
    std::uint32_t telemetrySeq = 0;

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
        const std::uint64_t bit = std::uint64_t{1} << (s & 63u);
        if (on)
            runningMask[s >> 6] |= bit;
        else
            runningMask[s >> 6] &= ~bit;
    }
};

// Compatibility bit-shift helper for 192-bit runningMask expressions like `(feed.runningMask >> kMasterSlot) & 1u`.
constexpr std::uint64_t operator>>(const std::array<std::uint64_t, 3>& mask, int shift) noexcept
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
