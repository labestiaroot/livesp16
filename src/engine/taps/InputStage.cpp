#include "engine/taps/InputStage.h"

#include "dsp/BlockOps.h"

#include <bit>
#include <cmath>
#include <cstring>

namespace engine::taps
{
void InputStage::process(BlockBuffers& b) noexcept
{
    clip_ = 0;
    std::uint64_t present = 0;
    for (int c = 0; c < kInputs; ++c)
    {
        if (b.inputs[static_cast<std::size_t>(c)] != nullptr)
            present |= std::uint64_t {1} << c;
    }
    if (present == 0 && activeMask_ == 0)
        return;

    for (std::uint64_t stale = activeMask_ & ~present; stale != 0; stale &= stale - 1u)
        peak_[static_cast<std::size_t>(std::countr_zero(stale))] = 0.0f;

    std::uint64_t nextActive = 0;
    for (std::uint64_t m = present; m != 0; m &= m - 1u)
    {
        const int c = std::countr_zero(m);
        const auto ci = static_cast<std::size_t>(c);
        const std::uint64_t bit = std::uint64_t {1} << c;
        const float* in = b.inputs[ci];
        const float p = dsp::peakAbs(in, kBlockFrames);
        if (! std::isfinite(p) || p >= kClipLevel)
            clip_ |= bit;
        if (! limiterOn_ || (std::isfinite(p) && p <= limiter_.threshold()))
        {
            if (p != 0.0f)
            {
                peak_[ci] = p; // the shaper is the identity here: the raw input is the post-limiter input
                nextActive |= bit;
            }
            else if ((activeMask_ & bit) != 0)
            {
                peak_[ci] = 0.0f;
            }
            continue;
        }
        float* out = shaped_[ci].data();
        std::memcpy(out, in, sizeof(float) * kBlockFrames);
        limiter_.processChannel(out, kBlockFrames);
        // The shaper is monotonic in |x| for finite inputs; if non-finite samples were scrubbed, measure the output.
        const float shapedPeak = std::isfinite(p) ? limiter_.shape(p) : dsp::peakAbs(out, kBlockFrames);
        peak_[ci] = shapedPeak;
        if (shapedPeak != 0.0f)
            nextActive |= bit;
        b.inputs[ci] = out;
    }
    activeMask_ = nextActive;
}
} // namespace engine::taps
