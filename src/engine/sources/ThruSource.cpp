#include "engine/sources/ThruSource.h"

#include "engine/voice/TrackVoice.h"

#include <cmath>
#include <cstring>

namespace engine::sources
{
void ThruSource::prepare(double sampleRate) noexcept
{
    const double rate = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    const long fade = std::lround(static_cast<double>(voice::TrackVoice::kFadeMs) * 0.001 * rate);
    step_ = 1.0f / static_cast<float>(fade < 1 ? 1 : fade);
    gain_ = active_ ? 1.0f : 0.0f;
}

bool ThruSource::render(const float* const* in, int numIn, float* l, float* r, bool add) noexcept
{
    const float target = active_ ? 1.0f : 0.0f;
    if (gain_ == 0.0f && target == 0.0f)
        return false;
    const auto channel = [&](int i) noexcept { return in != nullptr && i >= 0 && i < numIn ? in[i] : nullptr; };
    const float* srcL = channel(input_.left);
    const float* srcR = channel(input_.right);
    if (srcL == nullptr || srcR == nullptr) // half a stereo pair is missing: the source is absent, not one-sided
    {
        gain_ = target; // no input: nothing to fade
        return false;
    }
    const bool mono = input_.special; // LINE IN MONO: L+R summed
    if (gain_ == target && ! mono && ! add)
    {
        std::memcpy(l, srcL, sizeof(float) * kBlockFrames); // unity pass-through, bit-exact (NFR-030)
        std::memcpy(r, srcR, sizeof(float) * kBlockFrames);
        return true;
    }
    float g = gain_;
    for (int i = 0; i < kBlockFrames; ++i)
    {
        if (g != target)
        {
            g += target > g ? step_ : -step_;
            g = target > 0.0f ? (g > 1.0f ? 1.0f : g) : (g < 0.0f ? 0.0f : g);
        }
        const float a = mono ? 0.5f * (srcL[i] + srcR[i]) : srcL[i];
        const float b = mono ? a : srcR[i];
        l[i] = (add ? l[i] : 0.0f) + a * g;
        r[i] = (add ? r[i] : 0.0f) + b * g;
    }
    gain_ = g;
    return true;
}
} // namespace engine::sources
