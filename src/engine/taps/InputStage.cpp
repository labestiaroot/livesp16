#include "engine/taps/InputStage.h"

#include "dsp/BlockOps.h"

#include <cstring>

namespace engine::taps
{
void InputStage::process(BlockBuffers& b) noexcept
{
    clip_ = 0;
    for (int c = 0; c < kInputs; ++c)
    {
        const auto ci = static_cast<std::size_t>(c);
        const float* in = b.inputs[ci];
        if (in == nullptr)
        {
            peak_[ci] = 0.0f;
            continue;
        }
        const float p = dsp::peakAbs(in, kBlockFrames);
        if (p >= kClipLevel)
            clip_ |= std::uint64_t {1} << c;
        if (! limiterOn_ || p <= limiter_.threshold())
        {
            peak_[ci] = p; // the shaper is the identity here: the raw input is the post-limiter input
            continue;
        }
        float* out = shaped_[ci].data();
        std::memcpy(out, in, sizeof(float) * kBlockFrames);
        limiter_.processChannel(out, kBlockFrames);
        // The shaper is monotonic in |x|, so the post-limiter peak is the shaped raw peak (no second pass).
        peak_[ci] = limiter_.shape(p);
        b.inputs[ci] = out;
    }
}
} // namespace engine::taps
