#include "engine/mod/AmpEnvelopeKernels.h"

#include "base/simd/F32x4.h"

namespace engine::mod::envk
{
namespace scalar
{
void fillConstant(float* g, int n, float v) noexcept
{
    for (int i = 0; i < n; ++i)
        g[i] = v;
}

void fillLinear(float* g, int n, float a, float d, float k0) noexcept
{
    // Same operation order as the vector body: one multiply, one add per sample, index exact in float (< 2^24).
    for (int i = 0; i < n; ++i)
    {
        const float prod = d * (k0 + static_cast<float>(i));
        g[i] = a + prod;
    }
}

void fillGeometric(float* g, int n, float a, const GeoSeed& s) noexcept
{
    float t0 = s.lane[0], t1 = s.lane[1], t2 = s.lane[2], t3 = s.lane[3];
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        g[i] = a + t0;
        g[i + 1] = a + t1;
        g[i + 2] = a + t2;
        g[i + 3] = a + t3;
        t0 *= s.step;
        t1 *= s.step;
        t2 *= s.step;
        t3 *= s.step;
    }
    const float tail[3] = {t0, t1, t2};
    for (int k = 0; i < n; ++i, ++k)
        g[i] = a + tail[k];
}

void applyGain(float* l, float* r, const float* g, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        l[i] *= g[i];
        r[i] *= g[i];
    }
}

void applyConstant(float* l, float* r, float v, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        l[i] *= v;
        r[i] *= v;
    }
}
} // namespace scalar

namespace vector
{
using base::simd::F32x4;

void fillConstant(float* g, int n, float v) noexcept
{
    const F32x4 vv = F32x4::splat(v);
    int i = 0;
    for (; i + 4 <= n; i += 4)
        vv.store(g + i);
    for (; i < n; ++i)
        g[i] = v;
}

void fillLinear(float* g, int n, float a, float d, float k0) noexcept
{
    const F32x4 va = F32x4::splat(a), vd = F32x4::splat(d), four = F32x4::splat(4.0f);
    F32x4 idx = F32x4::set(k0, k0 + 1.0f, k0 + 2.0f, k0 + 3.0f);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        (va + vd * idx).store(g + i); // separate multiply and add: the scalar reference's rounding
        idx = idx + four;
    }
    for (; i < n; ++i)
    {
        const float prod = d * (k0 + static_cast<float>(i));
        g[i] = a + prod;
    }
}

void fillGeometric(float* g, int n, float a, const GeoSeed& s) noexcept
{
    const F32x4 va = F32x4::splat(a), step = F32x4::splat(s.step);
    F32x4 t = F32x4::load(s.lane);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        (va + t).store(g + i);
        t = t * step;
    }
    if (i < n)
    {
        float tail[4];
        t.store(tail);
        for (int k = 0; i < n; ++i, ++k)
            g[i] = a + tail[k];
    }
}

void applyGain(float* l, float* r, const float* g, int n) noexcept
{
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        const F32x4 vg = F32x4::load(g + i);
        (F32x4::load(l + i) * vg).store(l + i);
        (F32x4::load(r + i) * vg).store(r + i);
    }
    for (; i < n; ++i)
    {
        l[i] *= g[i];
        r[i] *= g[i];
    }
}

void applyConstant(float* l, float* r, float v, int n) noexcept
{
    const F32x4 vv = F32x4::splat(v);
    int i = 0;
    for (; i + 4 <= n; i += 4)
    {
        (F32x4::load(l + i) * vv).store(l + i);
        (F32x4::load(r + i) * vv).store(r + i);
    }
    for (; i < n; ++i)
    {
        l[i] *= v;
        r[i] *= v;
    }
}
} // namespace vector

namespace
{
constexpr KernelSet kScalar {&scalar::fillConstant, &scalar::fillLinear, &scalar::fillGeometric, &scalar::applyGain,
                             &scalar::applyConstant};
constexpr KernelSet kVector {&vector::fillConstant, &vector::fillLinear, &vector::fillGeometric, &vector::applyGain,
                             &vector::applyConstant};
} // namespace

const KernelSet& scalarKernels() noexcept { return kScalar; }
const KernelSet& vectorKernels() noexcept { return kVector; }
} // namespace engine::mod::envk
