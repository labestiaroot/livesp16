#include "fx/effects/MultiDelay.h"

#include "base/simd/F32x4.h"
#include "dsp/Numerics.h"
#include "dsp/Vec.h"
#include "dsp/stretch/StretchKernels.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/Knobs.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

namespace fx::effects
{
extern const EffectDescriptor kMultiDelayEffect;

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr float kDefaultTimeNorm = 490.0f / 1990.0f; // 500 ms on [10..2000] ms

struct SyncFrac
{
    int num;
    int den;
};
constexpr SyncFrac kSyncFracs[8] = {{1, 8}, {1, 4}, {1, 2}, {3, 4}, {1, 1}, {2, 1}, {4, 1}, {8, 1}};
constexpr double kBaseDiffMsL[4] = {7.0975, 11.3152, 17.8458, 24.0590};
constexpr double kBaseDiffMsR[4] = {7.8685, 11.8594, 18.6168, 25.3288};

float clamp01(float v) noexcept
{
    return (v >= 0.0f) ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

float flushDenormal(float v) noexcept
{
    return dsp::absf(v) < 1e-24f ? 0.0f : v;
}

float softSat(float x) noexcept
{
    // Smooth rational soft-clipper for tape/BBD loop warmth (linear near 0, bounded to +/-1).
    const float xc = std::clamp(x, -4.0f, 4.0f);
    const float x2 = xc * xc;
    return xc * (27.0f + x2) / (27.0f + 9.0f * x2);
}

float safetyLimit(float x) noexcept
{
    if (! std::isfinite(x))
        return 0.0f;
    return std::clamp(x, -8.0f, 8.0f);
}

void readHermiteClamped(const dsp::DelayLine& delay, float age, float maxReadAge, float& l, float& r) noexcept
{
    const float safeAge = std::clamp(age, 3.0f, maxReadAge);
    delay.readHermite(safeAge, l, r);
}

float fastSine01(float phase01) noexcept
{
    float sine = 0.0f;
    float cosine = 0.0f;
    dsp::stretch::kernels::sinCos(phase01 * 6.2831853071795864769f, sine, cosine);
    return sine;
}

float tri01(float phase01) noexcept
{
    return 1.0f - 4.0f * dsp::absf(phase01 - 0.5f);
}
} // namespace

std::size_t MultiDelay::AllPass::prepare(int maxSamplesL, int maxSamplesR)
{
    lenL = maxSamplesL > 4 ? maxSamplesL : 4;
    lenR = maxSamplesR > 4 ? maxSamplesR : 4;
    bufL = std::make_unique<float[]>(static_cast<std::size_t>(lenL)); // rt-ok: prepare, message thread
    bufR = std::make_unique<float[]>(static_cast<std::size_t>(lenR)); // rt-ok: prepare, message thread
    clear();
    return sizeof(float) * static_cast<std::size_t>(lenL + lenR);
}

void MultiDelay::AllPass::clear() noexcept
{
    if (bufL && lenL > 0)
        std::memset(bufL.get(), 0, sizeof(float) * static_cast<std::size_t>(lenL));
    if (bufR && lenR > 0)
        std::memset(bufR.get(), 0, sizeof(float) * static_cast<std::size_t>(lenR));
    idxL = 0;
    idxR = 0;
}

void MultiDelay::AllPass::processSample(float& l, float& r, float g) noexcept
{
    // No per-sample denormal flush: the canonical FPSCR.FZ|DN policy flushes subnormals in hardware,
    // and block-end flushes (processBank tail) clear any residual state. Keeps the Schroeder diffusion exact.
    APP_FX_NOFUSE
    const int il = idxL;
    const float dl = bufL[static_cast<std::size_t>(il)];
    const float vl = l + g * dl;
    bufL[static_cast<std::size_t>(il)] = vl;
    l = dl - g * vl;
    idxL = (il + 1 < lenL) ? (il + 1) : 0;

    const int ir = idxR;
    const float dr = bufR[static_cast<std::size_t>(ir)];
    const float vr = r + g * dr;
    bufR[static_cast<std::size_t>(ir)] = vr;
    r = dr - g * vr;
    idxR = (ir + 1 < lenR) ? (ir + 1) : 0;
}

std::size_t MultiDelay::Bank::prepare(int maxAge, double fs)
{
    std::size_t total = delay.prepare(maxAge);
    for (int i = 0; i < kNumDiffusers; ++i)
    {
        const int nL = std::max(8, static_cast<int>(std::lround(kBaseDiffMsL[i] * 0.001 * fs)));
        const int nR = std::max(8, static_cast<int>(std::lround(kBaseDiffMsR[i] * 0.001 * fs)));
        total += ap[static_cast<std::size_t>(i)].prepare(nL, nR);
    }
    return total;
}

void MultiDelay::Bank::clear(float snapDelaySamples) noexcept
{
    delay.clear();
    for (auto& a : ap)
        a.clear();
    lpfState[0] = lpfState[1] = 0.0f;
    lpf2State[0] = lpf2State[1] = 0.0f;
    hpfState[0] = hpfState[1] = 0.0f;
    dcIn[0] = dcIn[1] = 0.0f;
    dcOut[0] = dcOut[1] = 0.0f;
    lfoPhaseL = 0.0f;
    lfoPhaseR = 0.25f;
    lfo2Phase = 0.0f;
    delaySamplesCur = snapDelaySamples;
}

float MultiDelay::freeMs(float value01) noexcept
{
    const int ms = fx::stepIndex(clamp01(value01), fx::Grid{10, 2001});
    return static_cast<float>(std::clamp(ms, 10, 2000));
}

float MultiDelay::syncMs(float value01, double bpm) noexcept
{
    const double safeBpm = (std::isfinite(bpm) && bpm >= 1.0) ? std::clamp(bpm, 1.0, 999.0) : 120.0;
    const int idx = std::clamp(fx::stepIndex(clamp01(value01), fx::Grid{0, 8}), 0, 7);
    const auto [num, den] = kSyncFracs[idx];
    const double beats = static_cast<double>(num) / static_cast<double>(den);
    const double ms = beats * (60000.0 / safeBpm);
    return static_cast<float>(std::clamp(ms, 10.0, static_cast<double>(kMaxDelayMs)));
}

void MultiDelay::prepare(double sampleRate, int)
{
    fs_ = (std::isfinite(sampleRate) && sampleRate >= 8000.0) ? sampleRate : 44100.0;
    maxDelaySamples_ = static_cast<int>(std::ceil(static_cast<double>(kMaxDelayMs) * 0.001 * fs_));
    const int modHeadroom = static_cast<int>(std::ceil(0.010 * fs_)) + 64;
    const int allocAge = maxDelaySamples_ + modHeadroom;

    minDelaySamples_ = std::max(8.0f, static_cast<float>(0.001 * fs_));
    maxSafeDelaySamples_ = static_cast<float>(maxDelaySamples_);

    dcCoeff_ = static_cast<float>(std::exp(-kTwoPi * 10.0 / fs_));
    tapeLpCoeff_ = static_cast<float>(1.0 - std::exp(-kTwoPi * 4800.0 / fs_));
    bbdLpCoeff_ = static_cast<float>(1.0 - std::exp(-kTwoPi * 2400.0 / fs_));
    diffLpCoeff_ = static_cast<float>(1.0 - std::exp(-kTwoPi * 7500.0 / fs_));

    bytes_ = banks_[0].prepare(allocAge, fs_) + banks_[1].prepare(allocAge, fs_);
    initDefaults();
}

void MultiDelay::initDefaults() noexcept
{
    p_[0] = kDefaultTimeNorm; // 500 ms
    p_[1] = 0.45f;            // 45 % feedback
    p_[2] = 0.5f;             // 0 % tone (neutral)
    p_[3] = 0.25f;            // 25 % mod
    p_[4] = 0.5f;             // 50 % spread/ratio
    p_[5] = 0.35f;            // 35 % mix (shell)
    targetAlgo_ = kDigitalStereo;
    sync_ = false;
    reset();
}

void MultiDelay::reset() noexcept
{
    for (int k = 0; k < base::kKnobs; ++k)
        cur_[k] = p_[k];
    activeBank_ = 0;
    activeAlgo_ = targetAlgo_;
    incomingAlgo_ = targetAlgo_;
    fadeRemaining_ = 0;
    const float snapSamples = computeTargetDelaySamples(120.0);
    banks_[0].clear(snapSamples);
    banks_[1].clear(snapSamples);
    tapLevels_.fill(0.0f);
}

void MultiDelay::retrigger() noexcept
{
    for (auto& b : banks_)
    {
        b.lfoPhaseL = 0.0f;
        b.lfoPhaseR = 0.25f;
        b.lfo2Phase = 0.0f;
    }
}

void MultiDelay::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        p_[index] = clamp01(value01);
}

void MultiDelay::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptAlgo:
        targetAlgo_ = std::clamp(value, 0, static_cast<int>(kAlgoCount) - 1);
        break;
    case kOptSync:
        sync_ = (value != 0);
        break;
    case kRetrigger:
        if (value != 0)
            retrigger();
        break;
    case kClearState:
        if (value != 0)
            initDefaults();
        break;
    default:
        break;
    }
}

int MultiDelay::delaySamples() const noexcept
{
    const auto& b = banks_[static_cast<std::size_t>(activeBank_)];
    return static_cast<int>(std::lround(static_cast<double>(b.delaySamplesCur)));
}

float MultiDelay::telemetry(int which) const noexcept
{
    if (which == kTelDelayNorm)
        return clamp01(targetDelayMs_ / kMaxDelayMs);
    return 0.0f;
}

void MultiDelay::fillTelemetry(EffectTelemetry& out) const noexcept
{
    out.tapLevels = tapLevels_;
}

float MultiDelay::computeTargetDelaySamples(double bpm) noexcept
{
    const float ms = sync_ ? syncMs(p_[0], bpm) : freeMs(p_[0]);
    targetDelayMs_ = ms;
    const float samples = static_cast<float>(static_cast<double>(ms) * 0.001 * fs_);
    return std::clamp(samples, minDelaySamples_, maxSafeDelaySamples_);
}

void MultiDelay::processBank(Bank& bank, int algo, const float* inL, const float* inR, float* outL, float* outR, int n,
                             float targetDelaySamples, std::array<float, 8>& tapPeaks) noexcept
{
    APP_FX_NOFUSE
    tapPeaks.fill(0.0f);
    const int safeAlgo = std::clamp(algo, 0, static_cast<int>(kAlgoCount) - 1);
    const float maxReadAge = static_cast<float>(bank.delay.maxAge() - 4);

    // Parameter targets
    const float fbTarget = clamp01(cur_[1]) * 0.95f;
    const float toneSigned = clamp01(cur_[2]) * 2.0f - 1.0f;
    const float modAmt = clamp01(cur_[3]);
    const float spreadAmt = clamp01(cur_[4]);

    // Tone filter coefficients (computed once per block from smoothed cur_[2])
    float toneLpAlpha = 1.0f;
    float toneHpAlpha = 0.0f;
    if (toneSigned < -0.01f)
    {
        const double fc = 18000.0 * std::pow(450.0 / 18000.0, static_cast<double>(-toneSigned));
        toneLpAlpha = static_cast<float>(1.0 - std::exp(-kTwoPi * std::min(fc, 0.45 * fs_) / fs_));
    }
    else if (toneSigned > 0.01f)
    {
        const double fc = 20.0 * std::pow(1200.0 / 20.0, static_cast<double>(toneSigned));
        toneHpAlpha = static_cast<float>(1.0 - std::exp(-kTwoPi * std::min(fc, 0.45 * fs_) / fs_));
    }

    // LFO rates per algorithm
    double lfo1Hz = 0.70;
    double lfo2Hz = 5.30;
    switch (safeAlgo)
    {
    case kDigitalStereo:
        lfo1Hz = 0.70;
        break;
    case kPingPong:
        lfo1Hz = 0.55;
        break;
    case kTapeWarm:
        lfo1Hz = 0.65;
        lfo2Hz = 5.30;
        break;
    case kBbdAnalog:
        lfo1Hz = 0.37;
        lfo2Hz = 1.90;
        break;
    case kDualTap:
        lfo1Hz = 0.85;
        break;
    case kDiffused:
        lfo1Hz = 0.95;
        lfo2Hz = 1.31;
        break;
    default:
        break;
    }
    const float lfo1Inc = static_cast<float>(lfo1Hz / fs_);
    const float lfo2Inc = static_cast<float>(lfo2Hz / fs_);
    const float delaySlew = 1.0f - std::exp(-1.0f / (0.025f * static_cast<float>(fs_)));
    const float msSamples = static_cast<float>(0.001 * fs_);

    // Hoisted per-block invariants (spread/mod are block-constant; the feedback ring, Hermite reads and the
    // Schroeder diffusion stay sample-exact below).
    const float haas = 1.0f - 0.015f * spreadAmt;
    const float digModSmp = modAmt * 0.5f * msSamples;
    const float digCross = 0.12f * spreadAmt;
    const float digCrossSelf = 1.0f - digCross;
    const float ppModSmp = modAmt * 0.4f * msSamples;
    const float ppDirect = 0.5f + 0.5f * spreadAmt;
    const float ppCrossG = 0.5f - 0.5f * spreadAmt;
    const float tapeDepth = (0.15f + 0.85f * modAmt) * 3.0f * msSamples;
    const float tapeAz = 0.35f * spreadAmt;
    const float tapeXtalk = 0.08f * spreadAmt;
    const float tapeXtalkSelf = 1.0f - tapeXtalk;
    const float bbdDepth = (0.15f + 0.85f * modAmt) * 2.0f * msSamples;
    const float bbdHaas = 1.0f - 0.03f * spreadAmt;
    const float dualRatio = 0.625f + 0.25f * spreadAmt;
    const float dualModSmp = modAmt * 0.6f * msSamples;
    const float diffModSmp = (0.15f + 0.85f * modAmt) * 1.2f * msSamples;
    const float diffG = 0.45f + 0.22f * spreadAmt;
    const float ppSpreadInv = (1.0f - spreadAmt) * 0.5f;

    float lp0 = bank.lpfState[0];
    float lp1 = bank.lpfState[1];
    float lp2_0 = bank.lpf2State[0];
    float lp2_1 = bank.lpf2State[1];
    float hp0 = bank.hpfState[0];
    float hp1 = bank.hpfState[1];
    float dcIn0 = bank.dcIn[0];
    float dcIn1 = bank.dcIn[1];
    float dcOut0 = bank.dcOut[0];
    float dcOut1 = bank.dcOut[1];
    float pkTap0 = 0.0f;
    float pkTap1 = 0.0f;
    float pkTap2 = 0.0f;
    float pkTap3 = 0.0f;
    float pkDiff[kNumDiffusers]{};

    for (int i = 0; i < n; ++i)
    {
        bank.delaySamplesCur += (targetDelaySamples - bank.delaySamplesCur) * delaySlew;
        const float dBase = std::clamp(bank.delaySamplesCur, minDelaySamples_, maxSafeDelaySamples_);

        bank.lfoPhaseL += lfo1Inc;
        if (bank.lfoPhaseL >= 1.0f)
            bank.lfoPhaseL -= 1.0f;
        bank.lfoPhaseR += lfo1Inc;
        if (bank.lfoPhaseR >= 1.0f)
            bank.lfoPhaseR -= 1.0f;
        bank.lfo2Phase += lfo2Inc;
        if (bank.lfo2Phase >= 1.0f)
            bank.lfo2Phase -= 1.0f;

        const float sinL = fastSine01(bank.lfoPhaseL);
        const float sinR = fastSine01(bank.lfoPhaseR);

        const float xL = inL[i];
        const float xR = inR[i];
        float wL = 0.0f;
        float wR = 0.0f;
        float fbL = 0.0f;
        float fbR = 0.0f;

        switch (safeAlgo)
        {
        case kDigitalStereo:
        {
            const float ageL = dBase * haas + sinL * digModSmp;
            const float ageR = dBase + sinR * digModSmp;
            float tapL = 0.0f;
            float tapR = 0.0f;
            readHermiteClamped(bank.delay, ageL, maxReadAge, tapL, tapR);
            const float yL = tapL;
            readHermiteClamped(bank.delay, ageR, maxReadAge, tapL, tapR);
            const float yR = tapR;

            wL = yL;
            wR = yR;
            fbL = digCrossSelf * yL + digCross * yR;
            fbR = digCrossSelf * yR + digCross * yL;
            break;
        }
        case kPingPong:
        {
            float yL = 0.0f;
            float yR = 0.0f;
            readHermiteClamped(bank.delay, dBase + sinL * ppModSmp, maxReadAge, yL, yR);

            // Width controls mono-to-hard-ping-pong stereo spread.
            wL = ppDirect * yL + ppCrossG * yR;
            wR = ppDirect * yR + ppCrossG * yL;

            // Classic Ping-Pong: input summed to L channel, cross-coupled L -> R -> L.
            fbL = yR;
            fbR = yL;
            break;
        }
        case kTapeWarm:
        {
            const float wow = fastSine01(bank.lfoPhaseL);
            const float flutter = fastSine01(bank.lfo2Phase);
            const float wowR = fastSine01(bank.lfoPhaseR);
            const float ageL = dBase + tapeDepth * (0.7f * wow + 0.3f * flutter);
            const float ageR = dBase + tapeDepth * (0.7f * ((1.0f - tapeAz) * wow + tapeAz * wowR) - 0.3f * flutter);

            float yL = 0.0f;
            float unusedR = 0.0f;
            float unusedL = 0.0f;
            float yR = 0.0f;
            readHermiteClamped(bank.delay, ageL, maxReadAge, yL, unusedR);
            readHermiteClamped(bank.delay, ageR, maxReadAge, unusedL, yR);

            // Tape saturation + 4.8 kHz head rolloff + DC blocker (no per-sample denormal flush;
            // block-end state flush covers residuals under FPSCR.FZ|DN).
            const float sL = softSat(yL * 1.35f + 0.04f) - softSat(0.04f);
            const float sR = softSat(yR * 1.35f + 0.04f) - softSat(0.04f);
            lp2_0 += tapeLpCoeff_ * (sL - lp2_0);
            lp2_1 += tapeLpCoeff_ * (sR - lp2_1);

            const float dcL = lp2_0 - dcIn0 + dcCoeff_ * dcOut0;
            dcIn0 = lp2_0;
            dcOut0 = dcL;
            const float dcR = lp2_1 - dcIn1 + dcCoeff_ * dcOut1;
            dcIn1 = lp2_1;
            dcOut1 = dcR;

            wL = dcL;
            wR = dcR;
            fbL = tapeXtalkSelf * dcL + tapeXtalk * dcR;
            fbR = tapeXtalkSelf * dcR + tapeXtalk * dcL;
            break;
        }
        case kBbdAnalog:
        {
            const float driftL = 0.6f * sinL + 0.4f * tri01(bank.lfo2Phase);
            const float driftR = 0.6f * sinR - 0.4f * tri01(bank.lfo2Phase);
            const float ageL = dBase * bbdHaas + bbdDepth * driftL;
            const float ageR = dBase + bbdDepth * driftR;

            float yL = 0.0f;
            float unusedR = 0.0f;
            float unusedL = 0.0f;
            float yR = 0.0f;
            readHermiteClamped(bank.delay, ageL, maxReadAge, yL, unusedR);
            readHermiteClamped(bank.delay, ageR, maxReadAge, unusedL, yR);

            // Two-pole 2.4 kHz BBD darkening + compander soft-limiting
            const float compL = yL / (1.0f + 0.30f * dsp::absf(yL));
            const float compR = yR / (1.0f + 0.30f * dsp::absf(yR));
            lp2_0 += bbdLpCoeff_ * (compL - lp2_0);
            lp2_1 += bbdLpCoeff_ * (compR - lp2_1);
            const float bbdL = softSat(lp2_0 * 1.15f);
            const float bbdR = softSat(lp2_1 * 1.15f);

            wL = bbdL;
            wR = bbdR;
            fbL = bbdL;
            fbR = bbdR;
            break;
        }
        case kDualTap:
        {
            // 0.75 (dotted 8th) at 50%
            const float ageMain = dBase + sinL * dualModSmp;
            const float ageSub = std::max(minDelaySamples_, dBase * dualRatio + sinR * dualModSmp);

            float mainL = 0.0f;
            float mainR = 0.0f;
            float subL = 0.0f;
            float subR = 0.0f;
            readHermiteClamped(bank.delay, ageMain, maxReadAge, mainL, mainR);
            readHermiteClamped(bank.delay, ageSub, maxReadAge, subL, subR);

            pkTap0 = std::max(pkTap0, dsp::absf(mainL));
            pkTap1 = std::max(pkTap1, dsp::absf(mainR));
            pkTap2 = std::max(pkTap2, dsp::absf(subL));
            pkTap3 = std::max(pkTap3, dsp::absf(subR));

            wL = mainL + 0.30f * subR;
            wR = subR + 0.30f * mainL;
            fbL = 0.70f * mainL + 0.30f * subL;
            fbR = 0.70f * mainR + 0.30f * subR;
            break;
        }
        case kDiffused:
        {
            const float mod2 = fastSine01(bank.lfo2Phase);
            float yL = 0.0f;
            float unusedR = 0.0f;
            float unusedL = 0.0f;
            float yR = 0.0f;
            readHermiteClamped(bank.delay, dBase + sinL * diffModSmp, maxReadAge, yL, unusedR);
            readHermiteClamped(bank.delay, dBase + mod2 * diffModSmp, maxReadAge, unusedL, yR);

            pkTap0 = std::max(pkTap0, dsp::absf(yL));
            pkTap1 = std::max(pkTap1, dsp::absf(yR));

            // 4-stage series Schroeder allpass diffusion + gentle 7.5 kHz damping (exact, bit-safe)
            for (int s = 0; s < kNumDiffusers; ++s)
            {
                bank.ap[static_cast<std::size_t>(s)].processSample(yL, yR, diffG);
                const float stagePk = std::max(dsp::absf(yL), dsp::absf(yR));
                if (stagePk > pkDiff[s])
                    pkDiff[s] = stagePk;
            }

            lp2_0 += diffLpCoeff_ * (yL - lp2_0);
            lp2_1 += diffLpCoeff_ * (yR - lp2_1);
            wL = lp2_0;
            wR = lp2_1;
            fbL = 0.90f * lp2_0 + 0.10f * lp2_1;
            fbR = 0.90f * lp2_1 + 0.10f * lp2_0;
            break;
        }
        default:
            break;
        }

        // User tone filter inside feedback path (neutral at tone == 0.5)
        if (toneSigned < -0.01f)
        {
            lp0 += toneLpAlpha * (fbL - lp0);
            lp1 += toneLpAlpha * (fbR - lp1);
            fbL = lp0;
            fbR = lp1;
        }
        else if (toneSigned > 0.01f)
        {
            hp0 += toneHpAlpha * (fbL - hp0);
            hp1 += toneHpAlpha * (fbR - hp1);
            fbL -= hp0;
            fbR -= hp1;
        }

        // Write next sample to delay ring: F32x4-safe L/R feedback mix (same mul + add order per lane,
        // never fused); the ring write stays scalar and serial, safetyLimit keeps its scalar clamp/finite behavior.
        {
            using base::simd::F32x4;
            if (safeAlgo == kPingPong)
            {
                const float monoIn = 0.5f * (xL + xR);
                const float rDirect = ppSpreadInv * xR;
                const F32x4 mixed =
                    F32x4::set(monoIn, rDirect, 0.0f, 0.0f) + F32x4::set(fbL, fbR, 0.0f, 0.0f) * fbTarget;
                bank.delay.write(safetyLimit(mixed.lane(0)), safetyLimit(mixed.lane(1)));
            }
            else
            {
                const F32x4 mixed =
                    F32x4::set(xL, xR, 0.0f, 0.0f) + F32x4::set(fbL, fbR, 0.0f, 0.0f) * fbTarget;
                bank.delay.write(safetyLimit(mixed.lane(0)), safetyLimit(mixed.lane(1)));
            }
        }

        outL[i] = wL;
        outR[i] = wR;
    }

    bank.lpfState[0] = flushDenormal(lp0);
    bank.lpfState[1] = flushDenormal(lp1);
    bank.lpf2State[0] = flushDenormal(lp2_0);
    bank.lpf2State[1] = flushDenormal(lp2_1);
    bank.hpfState[0] = flushDenormal(hp0);
    bank.hpfState[1] = flushDenormal(hp1);
    bank.dcIn[0] = flushDenormal(dcIn0);
    bank.dcIn[1] = flushDenormal(dcIn1);
    bank.dcOut[0] = flushDenormal(dcOut0);
    bank.dcOut[1] = flushDenormal(dcOut1);

    if (safeAlgo == kDualTap)
    {
        tapPeaks[0] = pkTap0;
        tapPeaks[1] = pkTap1;
        tapPeaks[2] = pkTap2;
        tapPeaks[3] = pkTap3;
    }
    else if (safeAlgo == kDiffused)
    {
        tapPeaks[0] = pkTap0;
        tapPeaks[1] = pkTap1;
        for (int s = 0; s < kNumDiffusers; ++s)
            tapPeaks[static_cast<std::size_t>(2 + s)] = pkDiff[s];
    }
    else
    {
        tapPeaks[0] = dsp::vec::peakAbs(outL, n);
        tapPeaks[1] = dsp::vec::peakAbs(outR, n);
    }
}

void MultiDelay::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    APP_FX_NOFUSE
    if (left == nullptr || right == nullptr)
        return;
    constexpr int n = base::kBlockFrames;

    // F32x4 bulk copy (exact moves) with scalar finite scrub per lane, bit-equal to the scalar loop.
    for (int i = 0; i < n; i += 4)
    {
        base::simd::F32x4::load(left + i).store(cleanL_ + i);
        base::simd::F32x4::load(right + i).store(cleanR_ + i);
        for (int j = 0; j < 4; ++j)
        {
            const int k = i + j;
            if (! std::isfinite(cleanL_[k]))
                cleanL_[k] = 0.0f;
            if (! std::isfinite(cleanR_[k]))
                cleanR_[k] = 0.0f;
        }
    }

    for (int k = 0; k < base::kKnobs; ++k)
        cur_[k] = p_[k];

    const float targetDelaySamples = computeTargetDelaySamples(ctx.bpm);

    // Trigger 448-frame (~10 ms) click-free crossfade when algorithm changes
    if (fadeRemaining_ == 0 && targetAlgo_ != activeAlgo_)
    {
        const int inBank = 1 - activeBank_;
        banks_[static_cast<std::size_t>(inBank)].clear(targetDelaySamples);
        incomingAlgo_ = targetAlgo_;
        fadeRemaining_ = kCrossfadeFrames;
    }

    auto updateTapTelemetry = [this](const std::array<float, 8>& peaks, int algo) noexcept
    {
        const std::size_t activeCount = (algo == kDualTap) ? 4u : (algo == kDiffused ? 6u : 2u);
        for (std::size_t i = 0; i < tapLevels_.size(); ++i)
        {
            if (i >= activeCount)
            {
                tapLevels_[i] = 0.0f;
                continue;
            }
            const float cur = std::isfinite(peaks[i]) ? std::clamp(peaks[i], 0.0f, 1.0f) : 0.0f;
            const float prev = tapLevels_[i];
            const float next = cur > prev ? (prev + 0.55f * (cur - prev)) : (prev * 0.85f);
            tapLevels_[i] = (std::isfinite(next) && next > 1e-5f) ? std::clamp(next, 0.0f, 1.0f) : 0.0f;
        }
    };

    if (fadeRemaining_ > 0)
    {
        const int outIdx = activeBank_;
        const int inIdx = 1 - activeBank_;

        std::array<float, 8> outPeaks{};
        std::array<float, 8> inPeaks{};
        processBank(banks_[static_cast<std::size_t>(outIdx)], activeAlgo_, cleanL_, cleanR_, left, right, n,
                    targetDelaySamples, outPeaks);
        processBank(banks_[static_cast<std::size_t>(inIdx)], incomingAlgo_, cleanL_, cleanR_, fadeBufL_, fadeBufR_, n,
                    targetDelaySamples, inPeaks);

        constexpr float kHalfPi = static_cast<float>(0.5 * kPi);
        constexpr float kInvFade = 1.0f / static_cast<float>(kCrossfadeFrames);
        // Hoisted equal-power gains (scalar sinCos per sample, exact curve), then F32x4 stereo mix with the
        // same mul + add order per lane: (dry * gOut) + (wet * gIn), addition commuting exactly.
        alignas(16) float gInBuf[n];
        alignas(16) float gOutBuf[n];
        const int fadeCount = fadeRemaining_ < n ? fadeRemaining_ : n;
        const int fadeBase = kCrossfadeFrames - fadeRemaining_;
        for (int i = 0; i < fadeCount; ++i)
        {
            const float t = static_cast<float>(fadeBase + i) * kInvFade;
            const float theta = t * kHalfPi;
            dsp::stretch::kernels::sinCos(theta, gInBuf[i], gOutBuf[i]);
        }
        {
            using base::simd::F32x4;
            int i = 0;
            for (; i + 4 <= fadeCount; i += 4)
            {
                const F32x4 gIn = F32x4::load(gInBuf + i);
                const F32x4 gOut = F32x4::load(gOutBuf + i);
                const F32x4 dryL = F32x4::load(left + i);
                const F32x4 dryR = F32x4::load(right + i);
                const F32x4 wetL = F32x4::load(fadeBufL_ + i);
                const F32x4 wetR = F32x4::load(fadeBufR_ + i);
                mulAdd(wetL, gIn, dryL * gOut).store(left + i);
                mulAdd(wetR, gIn, dryR * gOut).store(right + i);
            }
            for (; i < fadeCount; ++i)
            {
                left[i] = left[i] * gOutBuf[i] + fadeBufL_[i] * gInBuf[i];
                right[i] = right[i] * gOutBuf[i] + fadeBufR_[i] * gInBuf[i];
            }
            int j = fadeCount;
            for (; j + 4 <= n; j += 4)
            {
                F32x4::load(fadeBufL_ + j).store(left + j);
                F32x4::load(fadeBufR_ + j).store(right + j);
            }
            for (; j < n; ++j)
            {
                left[j] = fadeBufL_[j];
                right[j] = fadeBufR_[j];
            }
        }
        fadeRemaining_ -= fadeCount;

        if (fadeRemaining_ == 0)
        {
            activeBank_ = inIdx;
            activeAlgo_ = incomingAlgo_;
            banks_[static_cast<std::size_t>(outIdx)].clear(targetDelaySamples);
        }
        updateTapTelemetry(inPeaks, incomingAlgo_);
        return;
    }

    std::array<float, 8> activePeaks{};
    processBank(banks_[static_cast<std::size_t>(activeBank_)], activeAlgo_, cleanL_, cleanR_, left, right, n,
                targetDelaySamples, activePeaks);
    updateTapTelemetry(activePeaks, activeAlgo_);
}
} // namespace fx::effects

namespace
{
constexpr std::string_view kMultiDelayOptions[] = {"fx.multiDelay.type1", "fx.multiDelay.sync"};
} // namespace

const fx::EffectDescriptor fx::effects::kMultiDelayEffect{
    .id = "multiDelay",
    .name = "MULTI DELAY",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.multiDelay.time", "fx.multiDelay.feedback", "fx.multiDelay.tone", "fx.multiDelay.mod",
               "fx.multiDelay.spread", "fx.multiDelay.mix"},
    .options = kMultiDelayOptions,
    .visual = "delayTaps",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::InputFade),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::DelayPiecewise),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::MultiDelay>,
    .featureFlag = {}};
