// Gain-ramp kernels of the amp envelope: a block's gain curve is written run by run (one run = the samples of one
// envelope segment inside the block), then applied to the planar stereo block once. Every kernel has a scalar
// reference (`scalar::`) and a base::simd version (`vector::`: NEON on the unit, SSE2 on x86), equal bit for bit
// (tests/unit/engine/test_ampenv_kernels.cpp). Any n ≥ 0, any alignment (4-wide body plus a scalar tail); no
// allocation, no libm.
//
//   fillLinear     g[i] = a + d × (k0 + i)              k0 = samples into the segment + 1 (index-based: no drift)
//   fillGeometric  g[i] = a + t × ρ^(i + 1)             4 lanes seeded {tρ, tρ², tρ³, tρ⁴}, stepped by ρ⁴; the scalar
//                                                       reference runs the same four recurrences
//   applyGain      l[i] *= g[i], r[i] *= g[i]
//   applyConstant  l[i] *= v, r[i] *= v
#pragma once

namespace engine::mod::envk
{
// Lane seeds of a geometric run: t × ρ^1…4 and the lane step ρ^4 (computed by the caller from its double state).
struct GeoSeed
{
    float lane[4];
    float step;
};

#define APP_ENVK_DECLARE                                                                                              \
    void fillConstant(float* g, int n, float v) noexcept;                                                            \
    void fillLinear(float* g, int n, float a, float d, float k0) noexcept;                                           \
    void fillGeometric(float* g, int n, float a, const GeoSeed& s) noexcept;                                         \
    void applyGain(float* l, float* r, const float* g, int n) noexcept;                                              \
    void applyConstant(float* l, float* r, float v, int n) noexcept;
namespace scalar
{
APP_ENVK_DECLARE
} // namespace scalar
namespace vector
{
APP_ENVK_DECLARE
} // namespace vector
#undef APP_ENVK_DECLARE

// The set the envelope calls through (one indirect call per run, never per sample): the vector kernels, or the
// scalar references on request (tests compare whole envelopes both ways).
struct KernelSet
{
    void (*fillConstant)(float*, int, float) noexcept;
    void (*fillLinear)(float*, int, float, float, float) noexcept;
    void (*fillGeometric)(float*, int, float, const GeoSeed&) noexcept;
    void (*applyGain)(float*, float*, const float*, int) noexcept;
    void (*applyConstant)(float*, float*, float, int) noexcept;
};
const KernelSet& scalarKernels() noexcept;
const KernelSet& vectorKernels() noexcept;
} // namespace engine::mod::envk
