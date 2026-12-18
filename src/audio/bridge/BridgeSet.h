// The secondary bridges the master's audio thread runs (plan §8.2: "attach/detach via lock-free slot table"). The
// device manager (message thread) fills and empties the slots; the master takes a snapshot of them at the start of
// each period and walks it around the engine. A detached bridge may still be in use for the rest of that period, so
// its owner frees it only once masterPeriods() has moved on by two.
#pragma once

#include "audio/bridge/SecondaryBridge.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace audio::bridge
{
inline constexpr int kMaxSecondaries = 4;

class BridgeSet
{
public:
    // ---- master thread ----
    void beginPeriod(int frames, std::uint64_t periodIndex, std::int64_t nowNs) noexcept
    {
        activePeriods_.fetch_add(1, std::memory_order_seq_cst);
        for (int i = 0; i < kMaxSecondaries; ++i)
        {
            taken_[static_cast<std::size_t>(i)] = slots_[static_cast<std::size_t>(i)].load(std::memory_order_seq_cst);
            if (auto* b = taken_[static_cast<std::size_t>(i)])
                b->beginPeriod(frames, periodIndex, nowNs);
        }
    }
    void collectInputs(const float** engineIn, int numIn) const noexcept
    {
        for (const auto* b : taken_)
            if (b != nullptr)
                b->collectInputs(engineIn, numIn);
    }
    void endPeriod(const float* const* engineOut, int numOut, int frames) noexcept
    {
        for (auto* b : taken_)
            if (b != nullptr)
                b->endPeriod(engineOut, numOut, frames);
        taken_.fill(nullptr);
        periods_.fetch_add(1, std::memory_order_acq_rel);
        activePeriods_.fetch_sub(1, std::memory_order_seq_cst);
    }

    // ---- message thread ----
    bool attach(SecondaryBridge* bridge) noexcept
    {
        for (auto& s : slots_)
            if (s.load(std::memory_order_relaxed) == nullptr)
            {
                s.store(bridge, std::memory_order_release);
                return true;
            }
        return false;
    }
    void detach(const SecondaryBridge* bridge) noexcept
    {
        for (auto& s : slots_)
            if (s.load(std::memory_order_relaxed) == bridge)
                s.store(nullptr, std::memory_order_seq_cst);
    }
    std::uint64_t masterPeriods() const noexcept { return periods_.load(std::memory_order_acquire); }
    bool isMasterActive() const noexcept { return activePeriods_.load(std::memory_order_seq_cst) > 0; }

private:
    std::array<std::atomic<SecondaryBridge*>, kMaxSecondaries> slots_ {};
    std::array<SecondaryBridge*, kMaxSecondaries> taken_ {}; // master: this period's snapshot
    std::atomic<std::uint64_t> periods_ {0};
    std::atomic<int> activePeriods_ {0};
};
} // namespace audio::bridge
