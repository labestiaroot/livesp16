// SLICE pad mode through the note router (SLC-003/005; ported from v1 engine/voice/SliceMapPads.h). A pad hit in
// SLICE mode carries its slice the way a sequencer step does: as a slice-number lock (model::LockSlot::Slice) in a
// LockSet this object owns. One path for both producers: SampleInstrument plays an On with a slice lock as that
// slice's region, and the recorder (LiveHitSink) sees the lock on the live hit it records.
//
//   block start   setMap(track, table)                        the current scene's tables (null = default grid)
//   live pads     router.pushLive (SLICE mode) → slice(track, pad), lock(slice)
//   router        process() → endBlock()                      flips the two lock banks
// Lifetime (LockSet contract: owned by the sender for the whole block): the locks of block N's live hits live in bank
// N mod 2, which block N + 1's hits do not touch, so blockEvents() of block N stay valid until block N + 2 starts.
// Real-time: fixed arrays, no allocation.
#pragma once

#include "base/Limits.h"
#include "engine/notes/NoteEvent.h"
#include "engine/voice/SliceMap.h"
#include "model/Enums.h"

#include <array>
#include <cstdint>

namespace engine::voice
{
class SlicePadLocks
{
public:
    static constexpr int kPerBlock = 64; // ≥ NoteRouter::kMaxLiveEvents
    static constexpr int kSlots = model::kLockSlotCount;

    void setMap(int track, const SliceMap* map) noexcept { maps_[static_cast<std::size_t>(track & (base::kTracks - 1))] = map; }
    const SliceMap* map(int track) const noexcept { return maps_[static_cast<std::size_t>(track & (base::kTracks - 1))]; }

    // The slice pad `pad` (0 = bottom-left) plays on `track`: kPads·windowOffset + pad of the installed table, or the
    // pad itself on the default grid; −1 = the grid has no such slice (the hit is silent).
    int slice(int track, int pad) const noexcept
    {
        const SliceMap* m = map(track);
        if (m == nullptr)
            return pad >= 0 && pad < base::kPads ? pad : -1;
        return m->sliceForPad(pad, m->windowOffset());
    }
    // A LockSet with only the slice-number slot set (change Revert); null when this block's bank is full.
    const notes::LockSet* lock(int slice) noexcept
    {
        if (used_ >= kPerBlock)
            return nullptr;
        Entry& e = bank_[bankIndex_][static_cast<std::size_t>(used_++)];
        e.values[kLockSlotSlice] = static_cast<float>(slice);
        e.set.mask = std::uint64_t {1} << kLockSlotSlice;
        e.set.values = e.values.data();
        e.set.change = nullptr;
        return &e.set;
    }
    void endBlock() noexcept
    {
        bankIndex_ ^= 1;
        used_ = 0;
    }

private:
    struct Entry
    {
        notes::LockSet set;
        std::array<float, kSlots> values;
    };
    std::array<const SliceMap*, base::kTracks> maps_ {};
    Entry bank_[2][kPerBlock]; // written before read
    int bankIndex_ = 0, used_ = 0;
};
} // namespace engine::voice
