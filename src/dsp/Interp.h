// Interpolation kernels of the effects DSP kit (fractional delay reads, table oscillators). Scalar, inline, non-fused
// (Numerics.h). `f` is the fractional position in [0, 1) between x0 and x1.
//
// NOTE: dsp::interp::hermite is the fractional-delay FX-domain interpolator. It is intentionally separate from the
// voice-resampling kernels in engine/voice/InterpKernels.h (Q32.32 sample-clocked hermite4/linear/sinc16) and the
// Vintage Pitch kernels in dsp/kernels/vpitch_kernels.h (V2 lane-pair hermite): different domains, rates and
// trade-offs — do not unify them.
#pragma once

#include "dsp/Numerics.h"

namespace dsp::interp
{
// x0 + f·(x1 − x0)
inline float linear(float x0, float x1, float f) noexcept
{
    APP_FX_NOFUSE
    const float d = x1 - x0;
    const float p = f * d;
    return x0 + p;
}

// 4-point, 3rd-order Hermite (Catmull-Rom) through xm1, x0, x1, x2 at x0 + f.
inline float hermite(float xm1, float x0, float x1, float x2, float f) noexcept
{
    APP_FX_NOFUSE
    const float c1 = 0.5f * (x1 - xm1);
    const float c2 = (xm1 - 2.5f * x0) + (2.0f * x1 - 0.5f * x2);
    const float c3 = 0.5f * (x2 - xm1) + 1.5f * (x0 - x1);
    return ((c3 * f + c2) * f + c1) * f + x0;
}
} // namespace dsp::interp
