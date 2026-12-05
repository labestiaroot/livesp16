// Single-slot mono spectrum tap fed from the metered FX slot (wait-free SPSC, inline storage, zero heap allocs).
#pragma once

#include "base/Limits.h"
#include "base/rt/SpscQueue.h"

#include <array>
#include <cstddef>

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
        Block mono;
        for (int i = 0; i < base::kBlockFrames; ++i)
            mono[static_cast<std::size_t>(i)] = 0.5f * (l[i] + r[i]);
        (void) queue_.push(mono);
    }

    bool popBlock(Block& out) noexcept { return queue_.pop(out); }
    std::size_t sizeApprox() const noexcept { return queue_.sizeApprox(); }
    void releaseOwnership() noexcept { queue_.releaseOwnership(); }

private:
    base::rt::SpscQueue<Block, kCapacity> queue_ {};
};
} // namespace engine::fxbank
