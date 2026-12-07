// Single-slot mono spectrum tap fed from the metered FX slot (wait-free SPSC, inline storage, zero heap allocs).
// Blocks are tagged with an atomic slot epoch bumped on metered-slot switch so stale blocks from a prior slot are
// discarded cleanly by the GUI/consumer side without mutating SPSC ownership pointers from the audio thread.
#pragma once

#include "base/Compiler.h"
#include "base/Limits.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace engine::fxbank
{
class SpectrumTap
{
public:
    static constexpr std::size_t kCapacity = 16;
    using Block = std::array<float, base::kBlockFrames>;

    void pushStereoBlock(const float* l, const float* r) noexcept
    {
        if (l == nullptr || r == nullptr)
            return;
        TaggedBlock item {};
        item.epoch = epoch_.load(std::memory_order_acquire);
        for (int i = 0; i < base::kBlockFrames; ++i)
            item.samples[static_cast<std::size_t>(i)] = 0.5f * (l[i] + r[i]);

        const auto head = head_.load(std::memory_order_relaxed);
        if (head - tailCache_ == kCapacity)
        {
            tailCache_ = tail_.load(std::memory_order_acquire);
            if (head - tailCache_ == kCapacity)
                return;
        }
        slots_[head & (kCapacity - 1)] = item;
        head_.store(head + 1, std::memory_order_release);
    }

    bool popBlock(Block& out) noexcept
    {
        std::uint64_t curEpoch = epoch_.load(std::memory_order_acquire);
        while (true)
        {
            const auto tail = tail_.load(std::memory_order_relaxed);
            if (tail == headCache_)
            {
                headCache_ = head_.load(std::memory_order_acquire);
                if (tail == headCache_)
                    return false;
            }
            const auto& item = slots_[tail & (kCapacity - 1)];
            const std::uint64_t itemEpoch = item.epoch;
            if (itemEpoch > curEpoch)
                curEpoch = epoch_.load(std::memory_order_acquire);
            const bool match = (itemEpoch == curEpoch);
            if (match)
                out = item.samples;
            tail_.store(tail + 1, std::memory_order_release);
            if (match)
                return true;
        }
    }

    std::size_t sizeApprox() const noexcept
    {
        return head_.load(std::memory_order_acquire) - tail_.load(std::memory_order_acquire);
    }

    void bumpEpoch() noexcept { epoch_.fetch_add(1, std::memory_order_acq_rel); }

private:
    struct TaggedBlock
    {
        Block samples {};
        std::uint64_t epoch = 0;
    };
    static_assert((kCapacity & (kCapacity - 1)) == 0 && kCapacity >= 2, "capacity must be a power of two");
    static_assert(std::is_trivially_copyable_v<TaggedBlock>, "payloads cross threads by copy");

    alignas(kCacheLine) std::atomic<std::uint64_t> epoch_ {1};
    alignas(kCacheLine) std::atomic<std::size_t> head_ {0};
    std::size_t tailCache_ = 0;
    alignas(kCacheLine) std::atomic<std::size_t> tail_ {0};
    std::size_t headCache_ = 0;
    alignas(kCacheLine) std::array<TaggedBlock, kCapacity> slots_ {};
};
} // namespace engine::fxbank
