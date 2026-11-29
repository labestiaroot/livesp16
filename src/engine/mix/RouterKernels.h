// Block kernels of the output router, the headphone router and the input monitor (ported from v1
// engine/mixer/OutputRouterKernels; the NEON copies are gone: dsp/BlockOps is one F32x4 source for every
// architecture). One rounding per operation, no fused multiply-add, and only operations whose result does not depend
// on association: mono = (l + r) × 0.5 (exact), then × g, then dst + that.
#pragma once

#include "dsp/BlockOps.h"

namespace engine::mix::routing
{
inline void add(float* d, const float* s, int n) noexcept { dsp::add(d, s, n); }                         // d += s
inline void addGain(float* d, const float* s, const float* g, int n) noexcept { dsp::mulAdd(d, s, g, n); } // d += s × g
inline void addMono(float* d, const float* l, const float* r, int n) noexcept { dsp::addMono(d, l, r, n); }
inline void addMonoGain(float* d, const float* l, const float* r, const float* g, int n) noexcept
{
    dsp::addMonoGain(d, l, r, g, n);
}
inline void copyGain(float* d, const float* s, const float* g, int n) noexcept { dsp::copyGain(d, s, g, n); }
inline void copyScale(float* d, const float* s, float g, int n) noexcept { dsp::scale(d, s, g, n); }
inline void multiply(float* d, const float* g, int n) noexcept { dsp::multiply(d, g, n); }

// The 128-sample selector fade of MIX-033 / MIX-042: the research Selector's GainSmoother (tools/fx/headphone_mix.py
// Selector = track_mix.Smoother(128, 1.0), F209/F212), operation for operation. setTarget() starts a linear ramp from
// the gain reached to the target over 128 frames (step = (target − gain) × (1/128), gain += step per frame); the same
// target again changes nothing. From 1, the fade-out frames are (128 − k) / 128 (the last one 1/128); from 0, the
// fade-in frames are k / 128 (the first one 0); both exact in float. fill() writes the block's gains (null: advance).
class SelectorFade
{
public:
    static constexpr int kLength = 128;
    static constexpr float kInv = 1.0f / static_cast<float>(kLength); // exact

    void reset(float g) noexcept
    {
        cur_ = target_ = g;
        step_ = 0.0f;
        count_ = 0;
    }
    void setTarget(float t) noexcept
    {
        if (target_ == t)
            return;
        const float diff = t - cur_;
        step_ = diff * kInv;
        target_ = t;
        count_ = kLength;
    }
    bool idle() const noexcept { return count_ == 0; }
    float current() const noexcept { return cur_; }
    float target() const noexcept { return target_; }

    void fill(float* out, int n) noexcept
    {
        int i = 0;
        if (count_ > 0)
        {
            const int k = count_ < n ? count_ : n;
            float g = cur_;
            for (; i < k; ++i)
            {
                if (out != nullptr)
                    out[i] = g;
                g = g + step_;
            }
            if (count_ > k)
            {
                count_ -= k;
                cur_ = g;
                return;
            }
            cur_ = target_;
            count_ = 0;
            step_ = 0.0f;
        }
        if (out != nullptr)
            for (; i < n; ++i)
                out[i] = cur_;
    }

private:
    float cur_ = 1.0f, target_ = 1.0f, step_ = 0.0f;
    int count_ = 0;
};
} // namespace engine::mix::routing
