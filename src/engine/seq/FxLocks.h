// The sequencer's FX p-locks (SEQ-025/026, FX-078…080; ported from v1 engine/sequencer/SequencerStage applyFxLocks):
// after the router applied the block's events and before the FX bank's beginBlock, every sequencer step of a track
// (On, Half or a PARAM step's LockOnly — not the Offs the sequencer pairs with its notes, and not ratchet repeats,
// which do not re-apply locks) gives that track's FX1 / FX2 slots all six parameters: the step's lock (LockSlot
// Fx1P1…Fx1P6 / Fx2P1…Fx2P6, 0–1 knob fractions) or the stored value, so unlocked FX parameters snap back (FX-079).
// The model does not record the effect type a lock was made for yet (FX-080): a lock applies to the type in the slot.
//
// Bank: engine::fxbank::FxSlotBank (slot(s).pending(), applyStepLocks); a template so the sequencer does not depend on
// the bank's header and tests can pass a recorder.
#pragma once

#include "engine/fx/FxSlotState.h"
#include "engine/notes/NoteRouter.h"
#include "model/Enums.h"

#include <cstdint>

namespace engine::seq
{
inline constexpr int kFxLockFirst = static_cast<int>(model::LockSlot::Fx1P1);
inline constexpr int kFxLocksPerUnit = static_cast<int>(model::LockSlot::Fx2P1) - kFxLockFirst;
static_assert(kFxLocksPerUnit == base::kKnobs &&
                  static_cast<int>(model::LockSlot::Fx2P6) == kFxLockFirst + 2 * kFxLocksPerUnit - 1,
              "one lock slot per FX knob, FX1 then FX2");

inline bool appliesFxLocks(const notes::NoteEvent& e) noexcept
{
    return e.source == notes::NoteSource::Sequencer &&
           (e.kind == notes::NoteKind::On || e.kind == notes::NoteKind::Half || e.kind == notes::NoteKind::LockOnly);
}

// The FxStepLocks of one step for a bank whose insert slots hold `type0` / `type1` / `type2` (pending types).
inline fxbank::FxStepLocks fxStepLocks(const notes::LockSet* locks, int type0, int type1, int type2 = -1) noexcept
{
    fxbank::FxStepLocks l;
    l.type[0] = static_cast<std::int8_t>(type0);
    l.type[1] = static_cast<std::int8_t>(type1);
    l.type[2] = static_cast<std::int8_t>(type2);
    if (locks == nullptr || locks->values == nullptr)
        return l;
    constexpr std::uint8_t kMaxLockChange = static_cast<std::uint8_t>(model::LockChange::Ring);
    for (int u = 0; u < 2; ++u) // Fx1 + Fx2 p-lock units (model::LockSlot does not define Fx3P1..Fx3P6 yet)
        for (int k = 0; k < kFxLocksPerUnit; ++k)
        {
            const int slot = kFxLockFirst + kFxLocksPerUnit * u + k;
            if (locks->get(slot, l.value[u][k]))
            {
                l.mask[u] = static_cast<std::uint8_t>(l.mask[u] | (1u << k));
                if (locks->change != nullptr)
                {
                    const std::uint8_t raw = locks->change[slot];
                    l.change[u][k] = raw <= kMaxLockChange ? raw : 0u;
                }
            }
        }
    return l;
}

// Returns the number of steps applied. Routes 2D (rack, track) step locks directly to sparse track chains when Bank
// supports multi-rack addressing, so non-focused Racks never collide with focusedRack_.
template <class Bank> int applyFxLocks(const notes::NoteRouter& router, Bank& bank) noexcept
{
    int n = 0;
    for (const auto& e : router.blockEvents())
    {
        if (! appliesFxLocks(e))
            continue;
        const int t = e.track & (kTracks - 1);
        if constexpr (requires {
                          bank.insertSlotForRack(0, 0, 0);
                          bank.physicalSlot(0).pending();
                          bank.applyTrackStepLocks(0, 0, fxbank::FxStepLocks{});
                      })
        {
            const int r = e.rack & (base::kRacks - 1);
            const int p0 = bank.insertSlotForRack(r, t, 0);
            const int p1 = bank.insertSlotForRack(r, t, 1);
            const int p2 = bank.insertSlotForRack(r, t, 2);
            const int type0 = p0 >= 0 ? bank.physicalSlot(p0).pending() : -1;
            const int type1 = p1 >= 0 ? bank.physicalSlot(p1).pending() : -1;
            const int type2 = p2 >= 0 ? bank.physicalSlot(p2).pending() : -1;
            bank.applyTrackStepLocks(r, t, fxStepLocks(e.locks, type0, type1, type2));
        }
        else
        {
            bank.applyStepLocks(t, fxStepLocks(e.locks, bank.slot(fxbank::insertSlot(t, 0)).pending(),
                                               bank.slot(fxbank::insertSlot(t, 1)).pending(),
                                               bank.slot(fxbank::insertSlot(t, 2)).pending()));
        }
        ++n;
    }
    return n;
}
} // namespace engine::seq
