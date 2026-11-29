// Hands an immutable object from a non-real-time thread to the audio thread and frees the old one off it (plan
// §4.4: SceneImage, sample maps, routing snapshots, stretcher banks — one mechanism for all of them).
//
//   writer (one non-RT thread)  swap.offer(std::make_unique<T>(...));       // replaces an offer not yet taken
//   audio thread, block start   const T* t = swap.update(blockIndex);       // takes the newest offer, retires the old
//   collector (non-RT)          swap.collect(engineBlockIndex);    // frees objects ≥ 2 blocks after retirement
//
// The audio thread never allocates or frees. An offer the audio thread never took is deleted by the writer itself
// (it was never visible to the audio thread). If the retire queue is full, update() keeps the current object for this
// block and takes the offer on a later block.
#pragma once

#include "base/rt/RetireQueue.h"

#include <atomic>
#include <cstdint>
#include <memory>

namespace base::rt
{
template <typename T, std::size_t RetireCapacity = 64>
class ObjectSwap
{
public:
    ObjectSwap() = default;
    explicit ObjectSwap(std::unique_ptr<T> initial) : current_(initial.release()) {}
    ~ObjectSwap()
    {
        delete pending_.exchange(nullptr); // rt-ok: message thread (destructor)
        delete current_; // rt-ok: message thread (destructor)
        retire_.collect(UINT64_MAX, 0);
    }
    ObjectSwap(const ObjectSwap&) = delete;
    ObjectSwap& operator= (const ObjectSwap&) = delete;

    // Writer thread.
    void offer(std::unique_ptr<T> next)
    {
        delete pending_.exchange(next.release(), std::memory_order_acq_rel); // rt-ok: message thread (offer)
    }
    bool offerPending() const noexcept { return pending_.load(std::memory_order_acquire) != nullptr; }

    // Audio thread, once per block before reading current().
    const T* update(std::uint64_t blockIndex) noexcept
    {
        if (pending_.load(std::memory_order_relaxed) != nullptr && retire_.canRetire())
        {
            if (T* next = pending_.exchange(nullptr, std::memory_order_acq_rel))
            {
                T* old = current_;
                current_ = next;
                retire_.retireObject(old, blockIndex); // room was checked; a null old needs none
                ++generation_;
            }
        }
        return current_;
    }
    // Audio thread.
    const T* current() const noexcept { return current_; }
    std::uint64_t generation() const noexcept { return generation_; } // number of swaps taken (audio thread)

    // Collector thread.
    std::size_t collect(std::uint64_t currentBlock) { return retire_.collect(currentBlock); }

private:
    T* current_ = nullptr;                // audio thread's object
    std::atomic<T*> pending_ {nullptr};   // offered, not yet taken
    RetireQueue<RetireCapacity> retire_;
    std::uint64_t generation_ = 0;
};
} // namespace base::rt
