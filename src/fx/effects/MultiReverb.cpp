// MultiReverb — 6-algorithm studio stereo reverb with <= 1.0 MiB preallocated workspace at 48 kHz,
// zero RT allocations, and click-free 448-frame (~10 ms) equal-power dual-bank algorithm crossfade.
#include "base/Limits.h"
#include "fx/effects/MultiReverb.h"

#include "dsp/Filters.h"
#include "dsp/Numerics.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace fx::effects
{
namespace
{
constexpr int kN = base::kBlockFrames;
static_assert(kN <= dsp::reverb::kMaxN);

constexpr float kRoomGlide = 0.03f;
constexpr float kPreGlide = 0.15f;
constexpr float kCoefSmooth = 0.3f;
constexpr float kInvSqrt8 = 0.35355339f;
constexpr float kHalfPi = 1.57079632679f;
constexpr float kMaxModDepthMs = 1.25f;

struct AlgoSpec
{
    float baseMs[MultiReverb::kLines];
    float diffMsL[MultiReverb::kDiffusers];
    float diffMsR[MultiReverb::kDiffusers];
    float diffG[MultiReverb::kDiffusers];
    int diffStages;
    float erMs[MultiReverb::kErTaps];
    float erGainL[MultiReverb::kErTaps];
    float erGainR[MultiReverb::kErTaps];
    float erMix;
    float hpfHz;
    float lpfHz;
    float t60Scale;
    float dampRatio;
    float dampFloorHz;
    float modDepthMinMs;
    float modDepthMaxMs;
    double modHz[MultiReverb::kLines / 2];
    float widthBase;
    float outGain;
    float earlyBias;
};

constexpr AlgoSpec kAlgoSpecs[MultiReverb::kAlgoCount] = {
    // 0: Hall — broad prime FDN8, wide slow ER, 4-stage diffusion, warm damping
    {.baseMs = {48.7f, 31.3f, 67.3f, 43.9f, 54.1f, 35.9f, 61.7f, 39.7f},
     .diffMsL = {3.41f, 4.57f, 8.83f, 11.69f},
     .diffMsR = {3.73f, 4.21f, 9.47f, 12.31f},
     .diffG = {0.72f, 0.72f, 0.60f, 0.60f},
     .diffStages = 4,
     .erMs = {11.3f, 17.9f, 23.7f, 31.1f, 38.3f, 44.9f},
     .erGainL = {0.42f, 0.22f, 0.31f, 0.16f, 0.20f, 0.11f},
     .erGainR = {0.20f, 0.40f, 0.18f, 0.30f, 0.12f, 0.19f},
     .erMix = 0.28f,
     .hpfHz = 70.0f,
     .lpfHz = 11000.0f,
     .t60Scale = 1.00f,
     .dampRatio = 3.0f,
     .dampFloorHz = 900.0f,
     .modDepthMinMs = 0.08f,
     .modDepthMaxMs = 0.55f,
     .modHz = {0.53, 0.71, 0.89, 1.07},
     .widthBase = 1.35f,
     .outGain = 1.45f,
     .earlyBias = 0.30f},

    // 1: Room — tight prominent ER, compact FDN8, 2-stage light diffusion, faster decay
    {.baseMs = {21.1f, 13.7f, 27.7f, 18.1f, 23.3f, 15.1f, 25.7f, 19.9f},
     .diffMsL = {2.53f, 3.67f, 5.47f, 7.51f},
     .diffMsR = {2.77f, 3.41f, 5.87f, 7.87f},
     .diffG = {0.62f, 0.54f, 0.0f, 0.0f},
     .diffStages = 2,
     .erMs = {3.7f, 6.1f, 8.9f, 12.7f, 16.3f, 21.1f},
     .erGainL = {0.48f, 0.32f, 0.36f, 0.22f, 0.24f, 0.14f},
     .erGainR = {0.30f, 0.46f, 0.24f, 0.34f, 0.16f, 0.22f},
     .erMix = 0.55f,
     .hpfHz = 110.0f,
     .lpfHz = 14000.0f,
     .t60Scale = 0.55f,
     .dampRatio = 2.5f,
     .dampFloorHz = 1200.0f,
     .modDepthMinMs = 0.02f,
     .modDepthMaxMs = 0.22f,
     .modHz = {0.41, 0.59, 0.77, 0.93},
     .widthBase = 1.05f,
     .outGain = 1.35f,
     .earlyBias = 0.45f},

    // 2: Plate — instant onset, dense 4-stage metallic diffusion, bright low-end rolloff, wide image
    {.baseMs = {31.7f, 24.1f, 37.9f, 28.3f, 33.1f, 25.7f, 39.7f, 29.3f},
     .diffMsL = {2.41f, 3.37f, 5.87f, 7.93f},
     .diffMsR = {2.57f, 3.53f, 6.13f, 8.27f},
     .diffG = {0.78f, 0.78f, 0.70f, 0.70f},
     .diffStages = 4,
     .erMs = {2.1f, 3.3f, 4.7f, 6.1f, 7.9f, 9.7f},
     .erGainL = {0.30f, 0.18f, 0.24f, 0.14f, 0.16f, 0.10f},
     .erGainR = {0.18f, 0.30f, 0.14f, 0.24f, 0.10f, 0.16f},
     .erMix = 0.08f,
     .hpfHz = 180.0f,
     .lpfHz = 16500.0f,
     .t60Scale = 1.05f,
     .dampRatio = 1.7f,
     .dampFloorHz = 1800.0f,
     .modDepthMinMs = 0.06f,
     .modDepthMaxMs = 0.42f,
     .modHz = {0.83, 1.17, 1.49, 1.87},
     .widthBase = 1.60f,
     .outGain = 1.50f,
     .earlyBias = 0.15f},

    // 3: Chamber — reflective alt-polarity ER cluster, 3-stage diffusion, mid-focus presence
    {.baseMs = {36.7f, 23.9f, 44.3f, 29.3f, 38.9f, 26.3f, 46.1f, 31.7f},
     .diffMsL = {2.93f, 4.09f, 7.27f, 10.13f},
     .diffMsR = {3.11f, 3.89f, 7.69f, 10.61f},
     .diffG = {0.68f, 0.65f, 0.55f, 0.0f},
     .diffStages = 3,
     .erMs = {7.3f, 11.9f, 17.3f, 22.9f, 28.1f, 34.7f},
     .erGainL = {0.44f, -0.26f, 0.34f, -0.20f, 0.24f, -0.14f},
     .erGainR = {-0.26f, 0.44f, -0.20f, 0.34f, -0.14f, 0.24f},
     .erMix = 0.42f,
     .hpfHz = 140.0f,
     .lpfHz = 9500.0f,
     .t60Scale = 0.80f,
     .dampRatio = 2.6f,
     .dampFloorHz = 1000.0f,
     .modDepthMinMs = 0.04f,
     .modDepthMaxMs = 0.32f,
     .modHz = {0.47, 0.67, 0.83, 1.01},
     .widthBase = 1.20f,
     .outGain = 1.40f,
     .earlyBias = 0.38f},

    // 4: Shimmer — lush FDN8 + +12 st dual-head granular pitch-shifter inside feedback loop
    {.baseMs = {45.7f, 33.1f, 61.3f, 41.9f, 50.3f, 37.3f, 57.7f, 43.3f},
     .diffMsL = {3.59f, 5.09f, 9.19f, 12.13f},
     .diffMsR = {3.83f, 4.79f, 9.67f, 12.49f},
     .diffG = {0.74f, 0.74f, 0.62f, 0.62f},
     .diffStages = 4,
     .erMs = {9.7f, 15.1f, 21.3f, 28.9f, 35.3f, 42.1f},
     .erGainL = {0.36f, 0.20f, 0.28f, 0.16f, 0.18f, 0.10f},
     .erGainR = {0.20f, 0.36f, 0.16f, 0.28f, 0.10f, 0.18f},
     .erMix = 0.20f,
     .hpfHz = 90.0f,
     .lpfHz = 13500.0f,
     .t60Scale = 1.15f,
     .dampRatio = 2.0f,
     .dampFloorHz = 1400.0f,
     .modDepthMinMs = 0.07f,
     .modDepthMaxMs = 0.45f,
     .modHz = {0.59, 0.79, 0.97, 1.13},
     .widthBase = 1.45f,
     .outGain = 1.38f,
     .earlyBias = 0.22f},

    // 5: SpringNonLinear — 6-stage short dispersion allpass chirp + soft saturation + flutter + NL env
    {.baseMs = {37.3f, 53.1f, 41.9f, 59.3f, 39.7f, 55.7f, 44.3f, 61.7f},
     .diffMsL = {1.91f, 2.71f, 4.31f, 5.93f},
     .diffMsR = {2.03f, 2.83f, 4.57f, 6.17f},
     .diffG = {0.58f, 0.52f, 0.0f, 0.0f},
     .diffStages = 2,
     .erMs = {4.3f, 8.7f, 13.1f, 18.7f, 24.3f, 30.1f},
     .erGainL = {0.38f, -0.24f, 0.30f, -0.18f, 0.22f, -0.12f},
     .erGainR = {-0.24f, 0.38f, -0.18f, 0.30f, -0.12f, 0.22f},
     .erMix = 0.18f,
     .hpfHz = 140.0f,
     .lpfHz = 4800.0f,
     .t60Scale = 0.72f,
     .dampRatio = 3.2f,
     .dampFloorHz = 850.0f,
     .modDepthMinMs = 0.15f,
     .modDepthMaxMs = 1.05f,
     .modHz = {3.17, 4.21, 5.03, 6.13},
     .widthBase = 0.95f,
     .outGain = 1.35f,
     .earlyBias = 0.25f}};

constexpr float kSpringDelayMsL[MultiReverb::kSpringStages] = {1.07f, 1.43f, 1.91f, 2.53f, 3.17f, 3.89f};
constexpr float kSpringDelayMsR[MultiReverb::kSpringStages] = {1.13f, 1.51f, 2.03f, 2.67f, 3.31f, 4.07f};
constexpr float kSpringDispG = 0.65f;

float finiteClamp01(float v) noexcept
{
    if (! std::isfinite(v))
        return 0.0f;
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

float sanitizeSample(float x) noexcept
{
    if (! std::isfinite(x))
        return 0.0f;
    return dsp::absf(x) < 1.0e-24f ? 0.0f : x;
}

int clampAlgo(int v) noexcept
{
    return v < 0 ? 0 : (v >= MultiReverb::kAlgoCount ? MultiReverb::kAlgoCount - 1 : v);
}

float oddRound(float x) noexcept
{
    return 2.0f * std::floor(x * 0.5f) + 1.0f;
}

float peak(const float* l, const float* r, int n) noexcept
{
    const float a = dsp::vec::peakAbs(l, n);
    const float b = dsp::vec::peakAbs(r, n);
    return a > b ? a : b;
}

float softSat(float x, float drive) noexcept
{
    return x / (1.0f + drive * dsp::absf(x));
}

float smoothstepWindow(float ph) noexcept
{
    const float t = ph < 0.5f ? (2.0f * ph) : (2.0f * (1.0f - ph));
    return t * t * (3.0f - 2.0f * t);
}
} // namespace

// ------------------------------------------------------------------------------------------------ laws

float MultiReverb::decaySeconds(float v) noexcept
{
    const double x = static_cast<double>(finiteClamp01(v));
    const double ratio = static_cast<double>(kMaxDecaySec) / static_cast<double>(kMinDecaySec);
    return static_cast<float>(static_cast<double>(kMinDecaySec) * std::pow(ratio, x));
}

float MultiReverb::preDelayMs(float v) noexcept
{
    return 100.0f * finiteClamp01(v);
}

float MultiReverb::dampingHz(float v, double fs) noexcept
{
    const double x = 1.0 - static_cast<double>(finiteClamp01(v));
    const double hz = 1000.0 * std::pow(18.0, x);
    const double nyqCap = 0.42 * (std::isfinite(fs) && fs >= 8000.0 ? fs : 44100.0);
    const double mx = nyqCap < 18000.0 ? nyqCap : 18000.0;
    return static_cast<float>(hz < mx ? hz : mx);
}

float MultiReverb::shimmerFeedback(float mod01) noexcept
{
    return finiteClamp01(mod01) * kMaxShimmerFeedback;
}

// ------------------------------------------------------------------------------------------------ VarAllPass

std::size_t MultiReverb::VarAllPass::prepare(int maxDelaySamples)
{
    maxDelay = maxDelaySamples < dsp::reverb::kMaxN + 1 ? dsp::reverb::kMaxN + 1 : maxDelaySamples;
    delay = maxDelay;
    g = 0.0f;
    return ring.prepare(maxDelay + 2);
}

void MultiReverb::VarAllPass::configure(int delaySamples, float coef) noexcept
{
    const int lo = dsp::reverb::kMaxN + 1;
    delay = delaySamples < lo ? lo : (delaySamples > maxDelay ? maxDelay : delaySamples);
    g = std::isfinite(coef) ? std::clamp(coef, -0.88f, 0.88f) : 0.0f;
}

void MultiReverb::VarAllPass::process(float* x, int n) noexcept
{
    APP_FX_NOFUSE
    if (x == nullptr || n <= 0)
        return;
    const int clamped = n > dsp::reverb::kMaxN ? dsp::reverb::kMaxN : n;
    const std::size_t count = static_cast<std::size_t>(clamped);
    const std::size_t vecEnd = count & ~std::size_t{3};
    alignas(16) float z[dsp::reverb::kMaxN], v[dsp::reverb::kMaxN];
    ring.readInt(delay, z, clamped);
    const float coef = g;
    for (std::size_t k = 0; k < vecEnd; k += 4)
    {
        using base::simd::F32x4;
        const F32x4 zz = F32x4::load(z + k);
        const F32x4 vv = F32x4::load(x + k) + zz * coef;
        vv.store(v + k);
        (zz - vv * coef).store(x + k);
    }
    for (std::size_t k = vecEnd; k < count; ++k)
    {
        const float vv = x[k] + z[k] * coef;
        v[k] = vv;
        x[k] = z[k] - vv * coef;
    }
    ring.write(v, clamped);
}

// ------------------------------------------------------------------------------------------------ ShortAllPass

std::size_t MultiReverb::ShortAllPass::prepare(int capSamples)
{
    cap = capSamples < 8 ? 8 : capSamples;
    buf = std::make_unique<float[]>(static_cast<std::size_t>(cap)); // rt-ok: prepare(), message thread
    std::memset(buf.get(), 0, sizeof(float) * static_cast<std::size_t>(cap));
    delay = 1;
    w = 0;
    fill = 0;
    g = 0.0f;
    return sizeof(float) * static_cast<std::size_t>(cap);
}

void MultiReverb::ShortAllPass::configure(int delaySamples, float coef) noexcept
{
    const int maxD = cap - 2;
    delay = delaySamples < 1 ? 1 : (delaySamples > maxD ? maxD : delaySamples);
    g = std::isfinite(coef) ? std::clamp(coef, -0.85f, 0.85f) : 0.0f;
}

float MultiReverb::ShortAllPass::processSample(float x) noexcept
{
    APP_FX_NOFUSE
    int r = w - delay;
    if (r < 0)
        r += cap;
    const float z = delay <= fill ? buf[static_cast<std::size_t>(r)] : 0.0f;
    const float v = x + g * z;
    buf[static_cast<std::size_t>(w)] = sanitizeSample(v);
    if (++w >= cap)
        w = 0;
    if (fill < cap)
        ++fill;
    return z - g * v;
}

// ------------------------------------------------------------------------------------------------ ShimmerShifter

std::size_t MultiReverb::ShimmerShifter::prepare(int capPow2)
{
    cap = capPow2 < 1024 ? 1024 : capPow2;
    mask = cap - 1;
    win = cap / 2;
    invWin = 1.0f / static_cast<float>(win);
    bufL = std::make_unique<float[]>(static_cast<std::size_t>(cap)); // rt-ok: prepare(), message thread
    bufR = std::make_unique<float[]>(static_cast<std::size_t>(cap)); // rt-ok: prepare(), message thread
    std::memset(bufL.get(), 0, sizeof(float) * static_cast<std::size_t>(cap));
    std::memset(bufR.get(), 0, sizeof(float) * static_cast<std::size_t>(cap));
    clear();
    return 2u * sizeof(float) * static_cast<std::size_t>(cap);
}

void MultiReverb::ShimmerShifter::clear() noexcept
{
    w = 0;
    fill = 0;
    phA = 0.0f;
    lpStateL = lpStateR = 0.0f;
    hpX1L = hpY1L = hpX1R = hpY1R = 0.0f;
}

void MultiReverb::ShimmerShifter::process(const float* inL, const float* inR, float* outL, float* outR,
                                          int n) noexcept
{
    APP_FX_NOFUSE
    const float wf = static_cast<float>(win);
    const float* bL = bufL.get();
    const float* bR = bufR.get();
    float* wL = bufL.get();
    float* wR = bufR.get();

    for (int k = 0; k < n; ++k)
    {
        wL[static_cast<std::size_t>(w)] = sanitizeSample(inL[k]);
        wR[static_cast<std::size_t>(w)] = sanitizeSample(inR[k]);

        float phB = phA + 0.5f;
        if (phB >= 1.0f)
            phB -= 1.0f;

        const float dA = 2.0f + (1.0f - phA) * wf;
        const float dB = 2.0f + (1.0f - phB) * wf;

        const int dAi = static_cast<int>(dA);
        const int dBi = static_cast<int>(dB);
        const float fA = dA - static_cast<float>(dAi);
        const float fB = dB - static_cast<float>(dBi);

        const int iA0 = (w - dAi) & mask;
        const int iA1 = (w - dAi - 1) & mask;
        const int iB0 = (w - dBi) & mask;
        const int iB1 = (w - dBi - 1) & mask;

        const float sAL0 = (dAi <= fill) ? bL[static_cast<std::size_t>(iA0)] : 0.0f;
        const float sAL1 = (dAi + 1 <= fill) ? bL[static_cast<std::size_t>(iA1)] : 0.0f;
        const float sAR0 = (dAi <= fill) ? bR[static_cast<std::size_t>(iA0)] : 0.0f;
        const float sAR1 = (dAi + 1 <= fill) ? bR[static_cast<std::size_t>(iA1)] : 0.0f;

        const float sBL0 = (dBi <= fill) ? bL[static_cast<std::size_t>(iB0)] : 0.0f;
        const float sBL1 = (dBi + 1 <= fill) ? bL[static_cast<std::size_t>(iB1)] : 0.0f;
        const float sBR0 = (dBi <= fill) ? bR[static_cast<std::size_t>(iB0)] : 0.0f;
        const float sBR1 = (dBi + 1 <= fill) ? bR[static_cast<std::size_t>(iB1)] : 0.0f;

        const float gAL = sAL0 + (sAL1 - sAL0) * fA;
        const float gAR = sAR0 + (sAR1 - sAR0) * fA;
        const float gBL = sBL0 + (sBL1 - sBL0) * fB;
        const float gBR = sBR0 + (sBR1 - sBR0) * fB;

        const float wA = smoothstepWindow(phA);
        const float wB = smoothstepWindow(phB);

        const float rawL = gAL * wA + gBL * wB;
        const float rawR = gAR * wA + gBR * wB;

        // Gentle feedback-loop conditioning (HPF ~220 Hz, LPF ~9.5 kHz) to keep +12 st shimmer musical
        const float hpL = 0.965f * (hpY1L + rawL - hpX1L);
        const float hpR = 0.965f * (hpY1R + rawR - hpX1R);
        hpX1L = rawL;
        hpX1R = rawR;
        hpY1L = sanitizeSample(hpL);
        hpY1R = sanitizeSample(hpR);

        lpStateL = sanitizeSample(lpStateL + 0.55f * (hpY1L - lpStateL));
        lpStateR = sanitizeSample(lpStateR + 0.55f * (hpY1R - lpStateR));

        outL[k] = lpStateL;
        outR[k] = lpStateR;

        w = (w + 1) & mask;
        if (fill < cap)
            ++fill;
        phA += invWin;
        if (phA >= 1.0f)
            phA -= 1.0f;
    }
}

// ------------------------------------------------------------------------------------------------ Bank

std::size_t MultiReverb::Bank::prepare(double fs, float spm, const float (&maxFdnDelay)[kLines])
{
    std::size_t bytes = 0;

    // Early reflection rings (up to 48 ms)
    const int erLen = static_cast<int>(48.0f * spm) + kN + 4;
    bytes += erL.prepare(erLen) + erR.prepare(erLen);

    // 4-stage variable input diffusers (max across all algorithms)
    constexpr float kMaxDiffMs[kDiffusers] = {4.0f, 5.5f, 9.8f, 12.7f};
    for (int j = 0; j < kDiffusers; ++j)
    {
        const int maxD = static_cast<int>(kMaxDiffMs[j] * spm + 1.0f);
        bytes += apL[j].prepare(maxD);
        bytes += apR[j].prepare(maxD);
    }

    // 6-stage short dispersion allpasses for SpringNonLinear
    const int springCap = static_cast<int>(4.5f * spm) + 8;
    for (int s = 0; s < kSpringStages; ++s)
    {
        bytes += springL[s].prepare(springCap);
        bytes += springR[s].prepare(springCap);
    }

    // Shared FDN8 tank sized for the longest algorithm
    const float maxDepth = kMaxModDepthMs * spm;
    for (int i = 0; i < kLines; ++i)
        dMax[i] = oddRound(maxFdnDelay[i] * spm) + maxDepth + 4.0f;
    bytes += fdn.prepare(dMax);
    const float inGains[kLines] = {0.0f, 1.0f, -1.0f, 1.0f, 0.0f, 1.0f, -1.0f, 1.0f};
    fdn.setInputGains(inGains);

    // Preallocated +12 st dual-head granular pitch-shifter ring (4096 @ <= 64 kHz, 8192 @ > 64 kHz)
    const int shimCap = fs > 64000.0 ? 8192 : 4096;
    bytes += shimmer.prepare(shimCap);

    // Chamber mid-focus peaking filter coefficients (fixed for sample rate)
    const auto mid = dsp::BiquadCoefs::design(dsp::BiquadCoefs::Type::Peaking, fs, 1600.0, 1.1, 2.8);
    midB0 = mid.b0;
    midB1 = mid.b1;
    midB2 = mid.b2;
    midA1 = mid.a1;
    midA2 = mid.a2;

    nlAtt = static_cast<float>(1.0 - std::exp(-1.0 / (0.015 * fs)));
    nlRel = static_cast<float>(1.0 - std::exp(-1.0 / (0.120 * fs)));

    clear();
    return bytes;
}

void MultiReverb::Bank::clear() noexcept
{
    erL.clear();
    erR.clear();
    for (int j = 0; j < kDiffusers; ++j)
    {
        apL[j].clear();
        apR[j].clear();
    }
    for (int s = 0; s < kSpringStages; ++s)
    {
        springL[s].clear();
        springR[s].clear();
    }
    fdn.clear();
    shimmer.clear();
    std::memset(fbL, 0, sizeof(fbL));
    std::memset(fbR, 0, sizeof(fbR));
    for (int c = 0; c < 2; ++c)
    {
        hpX[c] = hpY[c] = lpY[c] = 0.0f;
        midX1[c] = midX2[c] = midY1[c] = midY2[c] = 0.0f;
    }
    nlEnv = 0.0f;
}

void MultiReverb::Bank::configure(int algoIdx, double fs, float spm, const float (&p)[base::kKnobs], bool snap) noexcept
{
    algo = clampAlgo(algoIdx);
    const AlgoSpec& spec = kAlgoSpecs[algo];

    hpA = static_cast<float>(1.0 / (1.0 + 2.0 * dsp::delay::kPi * static_cast<double>(spec.hpfHz) / fs));
    lpC = static_cast<float>(1.0 - std::exp(-2.0 * dsp::delay::kPi * static_cast<double>(spec.lpfHz) / fs));

    activeDiffusers = spec.diffStages;
    for (int j = 0; j < kDiffusers; ++j)
    {
        apL[j].configure(static_cast<int>(spec.diffMsL[j] * spm + 0.5f), spec.diffG[j]);
        apR[j].configure(static_cast<int>(spec.diffMsR[j] * spm + 0.5f), spec.diffG[j]);
    }

    const int maxErAge = erL.maxAge();
    for (int t = 0; t < kErTaps; ++t)
    {
        int age = static_cast<int>(spec.erMs[t] * spm + 0.5f);
        if (age < kN)
            age = kN;
        if (age > maxErAge)
            age = maxErAge;
        erTapAge[t] = age;
        erTapGainL[t] = spec.erGainL[t];
        erTapGainR[t] = spec.erGainR[t];
    }
    erGain = spec.erMix;

    for (int s = 0; s < kSpringStages; ++s)
    {
        springL[s].configure(static_cast<int>(kSpringDelayMsL[s] * spm + 0.5f), kSpringDispG);
        springR[s].configure(static_cast<int>(kSpringDelayMsR[s] * spm + 0.5f), kSpringDispG);
    }

    for (int i = 0; i < kLines / 2; ++i)
    {
        lfo[i].setRate(spec.modHz[i], fs, kN);
        if (snap)
        {
            lfo[i].setPhase(0.25 * static_cast<double>(i));
            mod[2 * i] = 0.0f;
            mod[2 * i + 1] = depth * lfo[i].s;
        }
    }

    for (auto& v : lastP)
        v = -1.0f;
    updateControls(fs, spm, p, snap);
}

void MultiReverb::Bank::updateControls(double fs, float spm, const float (&p)[base::kKnobs], bool snap) noexcept
{
    const AlgoSpec& spec = kAlgoSpecs[algo];
    const bool sizeChanged = p[3] != lastP[3];
    const bool decayChanged = sizeChanged || p[0] != lastP[0] || p[2] != lastP[2];
    const bool modChanged = p[4] != lastP[4];

    if (! decayChanged && ! modChanged && ! sizeChanged)
        return;

    if (modChanged || snap)
    {
        lastP[4] = p[4];
        const float m = finiteClamp01(p[4]);
        depth = (spec.modDepthMinMs + (spec.modDepthMaxMs - spec.modDepthMinMs) * m) * spm;
        const float maxDepth = kMaxModDepthMs * spm;
        if (depth > maxDepth)
            depth = maxDepth;
        shimmerFbGain = shimmerFeedback(m);
        shimmerMix = 0.35f * shimmerFbGain;
        nlDrive = 0.25f + 1.50f * m;
    }

    if (sizeChanged || snap)
    {
        lastP[3] = p[3];
        const float size01 = finiteClamp01(p[3]);
        const float sizeScale = 0.35f + 0.65f * size01;
        const float maxDepth = kMaxModDepthMs * spm;
        const float minD = static_cast<float>(kN) + maxDepth + 4.0f;
        float far = 0.0f;
        for (int i = 0; i < kLines; ++i)
        {
            float t = oddRound(spec.baseMs[i] * sizeScale * spm);
            if (t < minD)
                t = oddRound(minD) + 2.0f;
            const float ceilD = dMax[i] - maxDepth - 2.0f;
            if (t > ceilD)
                t = ceilD;
            dTgt[i] = t;
            dStart[i] = dCur[i];
            const float d = std::fabs(t - dCur[i]);
            far = d > far ? d : far;
        }
        glide = snap || far == 0.0f ? 1.0f : 0.0f;
        glideStep = far > 0.0f ? kRoomGlide * static_cast<float>(kN) / far : 1.0f;
        if (snap)
            for (int i = 0; i < kLines; ++i)
                dCur[i] = dStart[i] = dTgt[i];

        width = spec.widthBase * (0.75f + 0.50f * size01);
    }

    if (decayChanged || snap)
    {
        lastP[0] = p[0];
        lastP[2] = p[2];
        const float decay01 = finiteClamp01(p[0]);
        const double T = static_cast<double>(decaySeconds(decay01) * spec.t60Scale);
        const double dampCut = static_cast<double>(dampingHz(p[2], fs));
        const double fd = dampCut < static_cast<double>(spec.dampFloorHz) ? static_cast<double>(spec.dampFloorHz)
                                                                          : dampCut;
        const double maxFd = 0.42 * fs;
        const double fdSafe = fd > maxFd ? maxFd : fd;

        for (int i = 0; i < kLines; ++i)
        {
            float a = 0.0f, b = 0.0f;
            dsp::reverb::absorbent(static_cast<double>(dTgt[i]), fs, T, fdSafe, static_cast<double>(spec.dampRatio), a,
                                   b);
            aTgt[i] = a;
            bTgt[i] = b * kInvSqrt8;
        }
        // Attenuate input drive gently at very long decays to keep energy balanced
        inGain = decay01 <= 0.5f ? 0.22f : (0.22f - 0.11f * ((decay01 - 0.5f) * 2.0f));
        outGain = spec.outGain;
        coefMoving = true;
    }

    if (snap)
        updateCoefficients(true);
}

void MultiReverb::Bank::updateCoefficients(bool snap) noexcept
{
    if (! coefMoving && ! snap)
        return;
    bool moving = false;
    for (int i = 0; i < kLines; ++i)
    {
        float a = aTgt[i], b = bTgt[i];
        if (! snap)
        {
            const float da = aTgt[i] - aCur[i], db = bTgt[i] - bCur[i];
            if (std::fabs(da) > 1.0e-6f || std::fabs(db) > 1.0e-7f)
            {
                a = aCur[i] + da * kCoefSmooth;
                b = bCur[i] + db * kCoefSmooth;
                moving = true;
            }
        }
        aCur[i] = a;
        bCur[i] = b;
        fdn.setFilter(i, a, b);
    }
    coefMoving = moving;
}

void MultiReverb::Bank::process(const float* inL, const float* inR, float* outL, float* outR, float) noexcept
{
    APP_FX_NOFUSE
    updateCoefficients(false);

    alignas(16) float xl[kN], xr[kN];
    alignas(16) float erSumL[kN], erSumR[kN];
    alignas(16) float tapBuf[kN];

    for (int k = 0; k < kN; ++k)
    {
        xl[k] = inL[k] * inGain;
        xr[k] = inR[k] * inGain;
        erSumL[k] = 0.0f;
        erSumR[k] = 0.0f;
    }

    // Early reflections tap bank (read before write so erTapAge[t] >= kN is measured prior to this block's writes)
    for (int t = 0; t < kErTaps; ++t)
    {
        erL.readInt(erTapAge[t], tapBuf, kN);
        const float gl = erTapGainL[t];
        for (int k = 0; k < kN; ++k)
            erSumL[k] += tapBuf[k] * gl;

        erR.readInt(erTapAge[t], tapBuf, kN);
        const float gr = erTapGainR[t];
        for (int k = 0; k < kN; ++k)
            erSumR[k] += tapBuf[k] * gr;
    }
    erL.write(xl, kN);
    erR.write(xr, kN);

    // Input bandwidth filter (per-algo HPF/LPF)
    {
        float hxl = hpX[0], hyl = hpY[0], lyl = lpY[0];
        float hxr = hpX[1], hyr = hpY[1], lyr = lpY[1];
        const float a = hpA, c = lpC, c1 = 1.0f - lpC;
        for (int k = 0; k < kN; ++k)
        {
            const float il = xl[k], ir = xr[k];
            hyl = sanitizeSample(hyl * a + (il - hxl) * a);
            hyr = sanitizeSample(hyr * a + (ir - hxr) * a);
            hxl = il;
            hxr = ir;
            lyl = sanitizeSample(lyl * c1 + hyl * c);
            lyr = sanitizeSample(lyr * c1 + hyr * c);
            xl[k] = lyl;
            xr[k] = lyr;
        }
        hpX[0] = hxl;
        hpY[0] = hyl;
        lpY[0] = lyl;
        hpX[1] = hxr;
        hpY[1] = hyr;
        lpY[1] = lyr;
    }

    // SpringNonLinear: pre-tank soft-clip + 6-stage short dispersion allpass chirp
    if (algo == kSpringNonLinear)
    {
        const float drv = nlDrive;
        for (int k = 0; k < kN; ++k)
        {
            float sl = softSat(xl[k] * (1.0f + 0.8f * drv), drv);
            float sr = softSat(xr[k] * (1.0f + 0.8f * drv), drv);
            for (int s = 0; s < kSpringStages; ++s)
            {
                sl = springL[s].processSample(sl);
                sr = springR[s].processSample(sr);
            }
            xl[k] = sl;
            xr[k] = sr;
        }
    }

    // Input diffusion
    for (int j = 0; j < activeDiffusers; ++j)
    {
        apL[j].process(xl, kN);
        apR[j].process(xr, kN);
    }

    // Save diffused dry-ish ER feed before shimmer feedback injection
    alignas(16) float earlyL[kN], earlyR[kN];
    const float erMix = erGain;
    const float earlyBias = kAlgoSpecs[algo].earlyBias;
    for (int k = 0; k < kN; ++k)
    {
        earlyL[k] = erSumL[k] * erMix + xl[k] * earlyBias;
        earlyR[k] = erSumR[k] * erMix + xr[k] * earlyBias;
    }

    // Shimmer: inject pitch-shifted +12 st feedback from previous block into FDN8 input
    if (algo == kShimmer)
    {
        const float fbScale = 0.40f * shimmerFbGain;
        for (int k = 0; k < kN; ++k)
        {
            xl[k] += softSat(fbL[k] * fbScale, 0.5f);
            xr[k] += softSat(fbR[k] * fbScale, 0.5f);
        }
    }

    // Late FDN8 with room glide + modulation
    float d0[kLines], d1[kLines];
    if (glide < 1.0f)
        glide = glide + glideStep >= 1.0f ? 1.0f : glide + glideStep;
    for (int i = 0; i < kLines; ++i)
    {
        d0[i] = dCur[i] + mod[i];
        dCur[i] = glide >= 1.0f ? dTgt[i] : dStart[i] + (dTgt[i] - dStart[i]) * glide;
        if ((i & 1) != 0)
            mod[i] = depth * lfo[i >> 1].advance();
        d1[i] = dCur[i] + mod[i];
    }

    alignas(16) float fl[kN], fr[kN];
    fdn.process<true>(xl, xr, fl, fr, d0, d1, kN);

    // Shimmer: render next block's +12 st granular pitch-shifted feedback + octave blend
    if (algo == kShimmer)
    {
        alignas(16) float shimL[kN], shimR[kN];
        shimmer.process(fl, fr, shimL, shimR, kN);
        for (int k = 0; k < kN; ++k)
        {
            fbL[k] = shimL[k];
            fbR[k] = shimR[k];
            fl[k] = fl[k] * outGain + shimL[k] * shimmerMix + earlyL[k];
            fr[k] = fr[k] * outGain + shimR[k] * shimmerMix + earlyR[k];
        }
    }
    else
    {
        for (int k = 0; k < kN; ++k)
        {
            fl[k] = fl[k] * outGain + earlyL[k];
            fr[k] = fr[k] * outGain + earlyR[k];
        }
    }

    // Chamber: mid-focus peaking emphasis
    if (algo == kChamber)
    {
        const float b0 = midB0, b1 = midB1, b2 = midB2, a1 = midA1, a2 = midA2;
        float* ch[2] = {fl, fr};
        for (int c = 0; c < 2; ++c)
        {
            float x1 = midX1[c], x2 = midX2[c], y1 = midY1[c], y2 = midY2[c];
            float* buf = ch[c];
            for (int k = 0; k < kN; ++k)
            {
                const float x0 = buf[k];
                const float y0 = sanitizeSample((b0 * x0 + b1 * x1 + b2 * x2) - (a1 * y1 + a2 * y2));
                x2 = x1;
                x1 = x0;
                y2 = y1;
                y1 = y0;
                buf[k] = y0;
            }
            midX1[c] = x1;
            midX2[c] = x2;
            midY1[c] = y1;
            midY2[c] = y2;
        }
    }

    // SpringNonLinear: nonlinear envelope companding + soft tank saturation
    if (algo == kSpringNonLinear)
    {
        const float att = nlAtt, rel = nlRel, drv = nlDrive;
        float env = nlEnv;
        for (int k = 0; k < kN; ++k)
        {
            const float al = dsp::absf(fl[k]);
            const float ar = dsp::absf(fr[k]);
            const float pk = al > ar ? al : ar;
            const float c = pk > env ? att : rel;
            env = sanitizeSample(env + (pk - env) * c);
            const float comp = 1.0f / (1.0f + 0.35f * drv * env);
            fl[k] = softSat(fl[k] * comp, 0.35f * drv);
            fr[k] = softSat(fr[k] * comp, 0.35f * drv);
        }
        nlEnv = env;
    }

    // Mid/side width projection
    const float w = 0.5f * width;
    for (int k = 0; k < kN; ++k)
    {
        const float m = (fl[k] + fr[k]) * 0.5f;
        const float s = (fl[k] - fr[k]) * w;
        outL[k] = sanitizeSample(m + s);
        outR[k] = sanitizeSample(m - s);
    }
}

// ------------------------------------------------------------------------------------------------ MultiReverb

void MultiReverb::prepare(double sampleRate, int)
{
    fs_ = (std::isfinite(sampleRate) && sampleRate >= 8000.0 && sampleRate <= 384000.0) ? sampleRate : 44100.0;
    spm_ = static_cast<float>(fs_ / 1000.0);
    bytes_ = 0;

    // Shared 100 ms stereo pre-delay
    const int pdLen = static_cast<int>(100.0f * spm_) + kN + 4;
    bytes_ += pdL_.prepare(pdLen) + pdR_.prepare(pdLen);

    // Compute element-wise maximum FDN8 delay across all 6 algorithms
    float maxFdnDelay[kLines]{};
    for (int a = 0; a < kAlgoCount; ++a)
        for (int i = 0; i < kLines; ++i)
            if (kAlgoSpecs[a].baseMs[i] > maxFdnDelay[i])
                maxFdnDelay[i] = kAlgoSpecs[a].baseMs[i];

    for (int b = 0; b < 2; ++b)
        bytes_ += bank_[b].prepare(fs_, spm_, maxFdnDelay);

    reset();
}

void MultiReverb::clearState() noexcept
{
    pdL_.clear();
    pdR_.clear();
    bank_[0].clear();
    bank_[1].clear();
    quiet_ = 0;
    sleeping_ = false;
}

void MultiReverb::reset() noexcept
{
    activeBank_ = 0;
    activeAlgo_ = targetAlgo_;
    xfadePos_ = kCrossfadeFrames;
    clearState();
    bank_[0].configure(activeAlgo_, fs_, spm_, p_, true);
    bank_[1].configure(activeAlgo_, fs_, spm_, p_, true);
    lastPreDelay_ = -1.0f;
    updatePreDelay(true);
}

void MultiReverb::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        p_[index] = finiteClamp01(value01);
}

void MultiReverb::setOption(int which, int value) noexcept
{
    if (which == kOptAlgorithm)
    {
        targetAlgo_ = clampAlgo(value);
    }
    else if (which == kClearState && value != 0)
    {
        clearState();
    }
}

void MultiReverb::updateQuietNeeded() noexcept
{
    // Holdout blocks covering pre-delay + longest active line + diffusion
    const Bank& bk = bank_[activeBank_];
    float longest = 0.0f;
    for (int i = 0; i < kLines; ++i)
        if (bk.dTgt[i] > longest)
            longest = bk.dTgt[i];
    const float span = pdTgt_ + longest + 24.0f * spm_;
    const int needed = static_cast<int>(span / static_cast<float>(kN)) + 2;
    constexpr int kMinHoldoutBlocks = 16; // minimum quiet holdout window in audio blocks (independent of track count)
    quietNeeded_ = needed < kMinHoldoutBlocks ? kMinHoldoutBlocks : needed;
}

void MultiReverb::updatePreDelay(bool snap) noexcept
{
    if (p_[1] == lastPreDelay_ && ! snap)
        return;
    lastPreDelay_ = p_[1];
    const float ms = preDelayMs(p_[1]);
    const float t = std::round(ms * spm_);
    const float maxT = static_cast<float>(pdL_.maxAge() - kN - 2);
    const float clamped = t < 0.0f ? 0.0f : (t > maxT ? maxT : t);
    if (clamped != pdTgt_ || snap)
    {
        pdTgt_ = clamped;
        pdStart_ = pdCur_;
        const float dist = std::fabs(pdTgt_ - pdCur_);
        pdProg_ = snap || dist == 0.0f ? 1.0f : 0.0f;
        pdStep_ = dist > 0.0f ? kPreGlide * static_cast<float>(kN) / dist : 1.0f;
        if (snap)
            pdCur_ = pdStart_ = pdTgt_;
    }

    updateQuietNeeded();
}

void MultiReverb::beginCrossfade(int newAlgo) noexcept
{
    const int nextBank = 1 - activeBank_;
    bank_[nextBank].clear();
    bank_[nextBank].configure(newAlgo, fs_, spm_, p_, true);
    activeBank_ = nextBank;
    activeAlgo_ = newAlgo;
    xfadePos_ = 0;
    updateQuietNeeded();
}

void MultiReverb::process(float* left, float* right, const ProcessContext&) noexcept
{
    APP_FX_NOFUSE
    if (left == nullptr || right == nullptr)
        return;

    for (int k = 0; k < kN; ++k)
    {
        left[k] = sanitizeSample(left[k]);
        right[k] = sanitizeSample(right[k]);
    }

    // Algorithm switch handling: snap immediately if sleeping, otherwise start 448-frame crossfade
    if (targetAlgo_ != activeAlgo_ && xfadePos_ >= kCrossfadeFrames)
    {
        if (sleeping_)
        {
            activeAlgo_ = targetAlgo_;
            bank_[activeBank_].configure(activeAlgo_, fs_, spm_, p_, true);
            updateQuietNeeded();
        }
        else
        {
            beginCrossfade(targetAlgo_);
        }
    }

    const bool silent = peak(left, right, kN) <= kWakeLevel;
    if (silent)
    {
        if (quiet_ < (1 << 30))
            ++quiet_;
        if (sleeping_ && xfadePos_ >= kCrossfadeFrames)
        {
            dsp::delay::zero(left, kN);
            dsp::delay::zero(right, kN);
            return;
        }
    }
    else
    {
        quiet_ = 0;
        if (sleeping_)
        {
            sleeping_ = false;
            bank_[activeBank_].configure(activeAlgo_, fs_, spm_, p_, true);
            lastPreDelay_ = -1.0f;
            updatePreDelay(true);
        }
    }

    updatePreDelay(false);
    bank_[activeBank_].updateControls(fs_, spm_, p_, false);
    if (xfadePos_ < kCrossfadeFrames)
        bank_[1 - activeBank_].updateControls(fs_, spm_, p_, false);

    // Shared stereo pre-delay
    pdL_.write(left, kN);
    pdR_.write(right, kN);
    const float pd0 = pdCur_;
    if (pdProg_ < 1.0f)
    {
        pdProg_ = pdProg_ + pdStep_ >= 1.0f ? 1.0f : pdProg_ + pdStep_;
        pdCur_ = pdProg_ >= 1.0f ? pdTgt_ : pdStart_ + (pdTgt_ - pdStart_) * pdProg_;
    }
    alignas(16) float pdOutL[kN], pdOutR[kN];
    if (pd0 == pdCur_ && pdCur_ == std::floor(pdCur_))
    {
        const int a = kN + static_cast<int>(pdCur_);
        pdL_.readInt(a, pdOutL, kN);
        pdR_.readInt(a, pdOutR, kN);
    }
    else
    {
        const float a0 = static_cast<float>(kN) + pd0;
        const float da = (pdCur_ - pd0) / static_cast<float>(kN);
        pdL_.readLerp<true>(a0, da, pdOutL, kN);
        pdR_.readLerp<true>(a0, da, pdOutR, kN);
    }

    if (xfadePos_ >= kCrossfadeFrames)
    {
        bank_[activeBank_].process(pdOutL, pdOutR, left, right, spm_);
    }
    else
    {
        alignas(16) float outOldL[kN], outOldR[kN];
        alignas(16) float outNewL[kN], outNewR[kN];
        bank_[1 - activeBank_].process(pdOutL, pdOutR, outOldL, outOldR, spm_);
        bank_[activeBank_].process(pdOutL, pdOutR, outNewL, outNewR, spm_);

        const float invTotal = 1.0f / static_cast<float>(kCrossfadeFrames);
        for (int k = 0; k < kN; ++k)
        {
            const int pos = xfadePos_ + k;
            if (pos < kCrossfadeFrames)
            {
                const float t = (static_cast<float>(pos) + 0.5f) * invTotal;
                const float angle = kHalfPi * t;
                const float gOut = std::cos(angle);
                const float gIn = std::sin(angle);
                left[k] = sanitizeSample(outOldL[k] * gOut + outNewL[k] * gIn);
                right[k] = sanitizeSample(outOldR[k] * gOut + outNewR[k] * gIn);
            }
            else
            {
                left[k] = outNewL[k];
                right[k] = outNewR[k];
            }
        }
        xfadePos_ += kN;
        if (xfadePos_ >= kCrossfadeFrames)
        {
            xfadePos_ = kCrossfadeFrames;
            bank_[1 - activeBank_].clear();
        }
    }

    // Internal tail-sleep once input has been silent for quietNeeded_ and tail < -120 dBFS
    if (silent && quiet_ >= quietNeeded_ && xfadePos_ >= kCrossfadeFrames && peak(left, right, kN) < kSleepLevel)
    {
        sleeping_ = true;
        bank_[activeBank_].clear();
        dsp::delay::zero(left, kN);
        dsp::delay::zero(right, kN);
    }
}

namespace
{
constexpr std::string_view kMultiReverbOptions[] = {"fx.multiReverb.type1"};
} // namespace

extern const EffectDescriptor kMultiReverbEffect{
    .id = "multiReverb",
    .name = "MULTI REVERB",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.multiReverb.decay", "fx.multiReverb.preDelay", "fx.multiReverb.damping", "fx.multiReverb.size",
               "fx.multiReverb.mod", "fx.multiReverb.mix"},
    .options = kMultiReverbOptions,
    .visual = "multiDecayCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::ReverbPiecewise),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::MultiReverb>,
    .featureFlag = {}};
} // namespace fx::effects
