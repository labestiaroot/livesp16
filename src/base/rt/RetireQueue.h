// Deferred destruction of objects the audio thread stops using (the object swap protocol, base/rt/ObjectSwap.h):
// the audio thread installs a new object at a block start and retires the old one here; a non-RT thread (a worker, or
// the message thread) frees it after a grace period of >= 2 engine blocks, so no
// object is ever freed — or its memory touched by the allocator — on the audio thread (ported from v1
// core/util/RetireQueue.h).
//
// Audio thread:  retire(ptr, &destroyFn, blockIndex) or retireObject(ptr, blockIndex)   — wait-free, no allocation
// Collector:     collect(currentBlockIndex)                                            — frees what is old enough
// Exactly one producer (the audio thread) and one collector thread per queue.
#pragma once

#include "base/rt/SpscQueue.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace base::rt
{
struct RetiredObject
{
    const void* object = nullptr;
    void (*destroy)(const void*) noexcept = nullptr;
    std::uint64_t retiredAtBlock = 0;
};

template <std::size_t Capacity = 1024>
class RetireQueue
{
public:
    static constexpr std::uint64_t kGraceBlocks = 2; // threading.md: ">= 2 blocks"

    // Audio thread. False when the queue is full: the caller keeps the object installed and retries next block.
    bool retire(const void* object, void (*destroy)(const void*) noexcept, std::uint64_t blockIndex) noexcept
    {
        return object == nullptr || queue_.push(RetiredObject {object, destroy, blockIndex});
    }

    template <typename T>
    bool retireObject(const T* object, std::uint64_t blockIndex) noexcept
    {
        auto destroy = [](const void* p) noexcept {
            delete static_cast<const T*>(p); // rt-ok: message thread (collect)
        };
        return retire(object, destroy, blockIndex);
    }

    // Audio thread: room for one more retirement (check before taking a new object, so the old one is never lost).
    bool canRetire() const noexcept { return queue_.sizeApprox() < Capacity; }

    // Collector thread (never the audio thread): destroys every object retired at least kGraceBlocks blocks before
    // `currentBlock`; younger ones stay pending. Returns the number destroyed.
    std::size_t collect(std::uint64_t currentBlock, std::uint64_t graceBlocks = kGraceBlocks)
    {
        RetiredObject r;
        while (queue_.pop(r))
            pending_.push_back(r); // rt-ok: message thread (retire)
        std::size_t freed = 0, kept = 0;
        for (auto& p : pending_)
        {
            if (currentBlock >= p.retiredAtBlock && (currentBlock - p.retiredAtBlock) >= graceBlocks)
            {
                if (p.destroy != nullptr)
                    p.destroy(p.object);
                ++freed;
            }
            else
                pending_[kept++] = p;
        }
        pending_.resize(kept); // rt-ok: message thread (collect)
        return freed;
    }

    // Collector thread: number of objects popped but not yet old enough.
    std::size_t pending() const noexcept { return pending_.size(); }

private:
    SpscQueue<RetiredObject, Capacity> queue_;
    std::vector<RetiredObject> pending_; // collector side only
};
} // namespace base::rt
