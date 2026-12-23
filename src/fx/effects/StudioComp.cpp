#include "fx/effects/StudioComp.h"

#include "dsp/Numerics.h"
#include "dsp/Vec.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace fx::effects
{
namespace
{
constexpr float kLevelFloor = 1e-8f;
constexpr float kKneeWidthDb = 6.0f;
constexpr float kHalfKneeDb = 3.0f;
constexpr float kInvBlock = 1.0f / static_cast<float>(base::kBlockFrames);
constexpr double kButterworthQ = 0.7071067811865476;
constexpr float kLog2_10 = 3.32192809488736234787f;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

float coeffMs(double ms, double fs) noexcept
{
    const double samples = ms * 0.001 * fs;
    if (samples <= 1.0)
        return 0.0f;
    return static_cast<float>(std::exp(-1.0 / samples));
}

bool hasNonFinite(const float* l, const float* r, int n) noexcept
{
    std::uint32_t acc = 0;
    for (int i = 0; i < n; ++i)
    {
        std::uint32_t bl, br;
        std::memcpy(&bl, l + i, sizeof(bl));
        std::memcpy(&br, r + i, sizeof(br));
        acc |= ((bl & 0x7FFFFFFFu) + 0x00800000u) | ((br & 0x7FFFFFFFu) + 0x00800000u);
    }
    return (acc & 0x80000000u) != 0;
}

void scrubNonFinite(float* buf, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        std::uint32_t b;
        std::memcpy(&b, buf + i, sizeof(b));
        if ((((b & 0x7FFFFFFFu) + 0x00800000u) & 0x80000000u) != 0)
            buf[i] = 0.0f;
    }
}

float fastLog2(float x) noexcept
{
    std::uint32_t bits = 0;
    std::memcpy(&bits, &x, sizeof(bits));
    const int exponent = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    bits = (bits & 0x007FFFFFu) | 0x3F800000u;
    float mantissa = 1.0f;
    std::memcpy(&mantissa, &bits, sizeof(mantissa));
    const float y = (mantissa - 1.0f) / (mantissa + 1.0f);
    const float y2 = y * y;
    const float logMantissa =
        (2.0f * y) *
        (1.0f + y2 * (1.0f / 3.0f + y2 * (1.0f / 5.0f +
                                          y2 * (1.0f / 7.0f + y2 * (1.0f / 9.0f + y2 / 11.0f)))));
    return static_cast<float>(exponent) + logMantissa * 1.44269504088896340736f;
}

float fastExp2(float x) noexcept
{
    if (x < -126.0f)
        x = -126.0f;
    const int exponent = static_cast<int>(x);
    const int whole = x < static_cast<float>(exponent) ? exponent - 1 : exponent;
    const float fraction = x - static_cast<float>(whole);
    constexpr float kLn2 = 0.69314718055994530942f;
    const float y = fraction * kLn2;
    const float polynomial =
        1.0f + y * (1.0f + y * (0.5f + y * (1.0f / 6.0f + y * (1.0f / 24.0f +
                                                               y * (1.0f / 120.0f + y * (1.0f / 720.0f))))));
    const std::uint32_t scaleBits = static_cast<std::uint32_t>(whole + 127) << 23;
    float scale = 0.0f;
    std::memcpy(&scale, &scaleBits, sizeof(scale));
    return scale * polynomial;
}
} // namespace

void StudioComp::prepare(double sampleRate, int)
{
    if (! std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0)
        sampleRate = 44100.0;
    fs_ = sampleRate;
    delaySamples_ = std::max(1, static_cast<int>(std::lround(0.002 * sampleRate)));
    laLen_ = delaySamples_ + 1;
    laL_.assign(static_cast<std::size_t>(laLen_), 0.0f); // rt-ok: prepare, message thread
    laR_.assign(static_cast<std::size_t>(laLen_), 0.0f); // rt-ok: prepare, message thread
    rmsCoeff_ = coeffMs(10.0, sampleRate);
    clear();
}

void StudioComp::clear() noexcept
{
    p_[0] = 1.0f;         // 0 dB threshold
    p_[1] = 3.0f / 19.0f; // 4.0:1 ratio
    p_[2] = 2.0f / 3.0f;  // 10 ms attack
    p_[3] = 0.5f;         // 100 ms release
    p_[4] = 0.0f;         // 0 dB makeup
    p_[5] = 1.0f;         // 100 % mix
    mode_ = 0;
    scFilter_ = 0;
    lookAhead_ = false;
    reset();
}

void StudioComp::updateConstants() noexcept
{
    APP_FX_NOFUSE
    thrDb_ = -48.0f + clamp01(p_[0]) * 48.0f;
    const float ratio = 1.0f + clamp01(p_[1]) * 19.0f;
    invRatio_ = 1.0f / ratio;
    const double attMs = 0.1 * std::pow(1000.0, static_cast<double>(clamp01(p_[2])));
    const double relMs = 10.0 * std::pow(100.0, static_cast<double>(clamp01(p_[3])));
    attCoeff_ = coeffMs(attMs, fs_);
    relCoeff_ = coeffMs(mode_ == 2 ? relMs * 0.6 : relMs, fs_);
    relSlowCoeff_ = coeffMs(relMs * 3.0, fs_);
    const float makeupDb = clamp01(p_[4]) * 24.0f;
    makeupTarget_ = static_cast<float>(std::pow(10.0, static_cast<double>(makeupDb * 0.05f)));
    dirty_ = false;
}

void StudioComp::reset() noexcept
{
    updateConstants();
    makeupCur_ = makeupTarget_;
    prevScFilter_ = scFilter_;
    prevLookAhead_ = lookAhead_;
    rmsSq_ = 0.0f;
    grDb_ = 0.0f;
    minGain_ = 1.0f;
    inPeakL_ = 0.0f;
    inPeakR_ = 0.0f;
    outPeak_ = 0.0f;
    scLevel_ = 0.0f;
    scActive_ = false;
    laPos_ = 0;
    std::fill(laL_.begin(), laL_.end(), 0.0f);
    std::fill(laR_.begin(), laR_.end(), 0.0f);
    scHpf_.zero();
    if (scFilter_ == 1 || scFilter_ == 2)
        scHpf_.setParams(fs_, scFilter_ == 1 ? 90.0 : 180.0, kButterworthQ);
}

void StudioComp::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
    {
        p_[index] = clamp01(value01);
        dirty_ = true;
    }
}

void StudioComp::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptMode:
        mode_ = value < 0 ? 0 : (value > 2 ? 2 : value);
        dirty_ = true;
        break;
    case kOptScFilter:
        scFilter_ = value < 0 ? 0 : (value > 3 ? 3 : value);
        break;
    case kOptLookAhead:
        lookAhead_ = value != 0;
        break;
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

int StudioComp::latencySamples() const noexcept
{
    return lookAhead_ ? delaySamples_ : 0;
}

float StudioComp::telemetry(int which) const noexcept
{
    switch (which)
    {
    case kTelGainReduction:
    {
        const float g = minGain_ > kLevelFloor ? minGain_ : kLevelFloor;
        const float db = -20.0f * std::log10(g);
        const float v = db / kGrFullScaleDb;
        return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }
    case kTelOutput:
        return outPeak_ > 2.0f ? 2.0f : outPeak_;
    case kTelInputL:
        return inPeakL_ > 2.0f ? 2.0f : inPeakL_;
    case kTelInputR:
        return inPeakR_ > 2.0f ? 2.0f : inPeakR_;
    case kTelMinGain:
        return minGain_;
    default:
        return 0.0f;
    }
}

void StudioComp::fillTelemetry(EffectTelemetry& out) const noexcept
{
    const float g = (std::isfinite(minGain_) && minGain_ > kLevelFloor)
                        ? std::min(minGain_, 1.0f)
                        : (minGain_ <= kLevelFloor ? kLevelFloor : 1.0f);
    const float db = 20.0f * std::log10(g);
    out.grDb = std::isfinite(db) ? std::clamp(db, -96.0f, 0.0f) : 0.0f;
    if (scActive_ && std::isfinite(scLevel_) && scLevel_ > 1e-5f)
    {
        const float scDb = 20.0f * std::log10(scLevel_);
        out.scDb = std::isfinite(scDb) ? std::clamp(scDb, -96.0f, 12.0f) : -96.0f;
    }
    else
    {
        out.scDb = -96.0f;
    }
}

void StudioComp::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;

    if (dirty_)
        updateConstants();

    if (lookAhead_ && ! prevLookAhead_)
    {
        std::fill(laL_.begin(), laL_.end(), 0.0f);
        std::fill(laR_.begin(), laR_.end(), 0.0f);
        laPos_ = 0;
    }
    prevLookAhead_ = lookAhead_;

    if (scFilter_ != prevScFilter_)
    {
        if (scFilter_ == 1 || scFilter_ == 2)
        {
            if (prevScFilter_ == 0 || prevScFilter_ == 3)
                scHpf_.zero();
            scHpf_.setParams(fs_, scFilter_ == 1 ? 90.0 : 180.0, kButterworthQ);
        }
        prevScFilter_ = scFilter_;
    }

    inPeakL_ = dsp::vec::peakAbs(left, n);
    inPeakR_ = dsp::vec::peakAbs(right, n);

    alignas(16) float kL[n];
    alignas(16) float kR[n];
    const bool extSc = (ctx.sidechainL != nullptr || ctx.sidechainR != nullptr);
    scActive_ = extSc;
    const float* srcL = ctx.sidechainL != nullptr ? ctx.sidechainL : left;
    const float* srcR = ctx.sidechainR != nullptr ? ctx.sidechainR : right;
    dsp::vec::copy(kL, srcL, n);
    dsp::vec::copy(kR, srcR, n);
    if (hasNonFinite(kL, kR, n)) [[unlikely]]
    {
        scrubNonFinite(kL, n);
        scrubNonFinite(kR, n);
        scHpf_.zero();
    }

    if (scFilter_ == 1 || scFilter_ == 2)
        scHpf_.process(dsp::Svf::Mode::HighPass, kL, kR, n);

    if (scFilter_ == 3)
    {
        if (lookAhead_)
        {
            for (int i = 0; i < n; ++i)
            {
                const int rd = (laPos_ + 1 < laLen_) ? (laPos_ + 1) : 0;
                const float dl = laL_[static_cast<std::size_t>(rd)];
                const float dr = laR_[static_cast<std::size_t>(rd)];
                laL_[static_cast<std::size_t>(laPos_)] = kL[i];
                laR_[static_cast<std::size_t>(laPos_)] = kR[i];
                laPos_ = rd;
                left[i] = dl;
                right[i] = dr;
            }
        }
        else
        {
            dsp::vec::copy(left, kL, n);
            dsp::vec::copy(right, kR, n);
        }
        minGain_ = 1.0f;
        if (extSc)
        {
            const float skL = dsp::vec::peakAbs(kL, n);
            const float skR = dsp::vec::peakAbs(kR, n);
            const float sk = skL > skR ? skL : skR;
            scLevel_ = std::isfinite(sk) ? sk : 0.0f;
        }
        else
        {
            scLevel_ = 0.0f;
        }
        const float oL = dsp::vec::peakAbs(left, n);
        const float oR = dsp::vec::peakAbs(right, n);
        const float oPk = oL > oR ? oL : oR;
        outPeak_ = std::isfinite(oPk) ? oPk : 0.0f;
        if (! std::isfinite(inPeakL_))
            inPeakL_ = 0.0f;
        if (! std::isfinite(inPeakR_))
            inPeakR_ = 0.0f;
        return;
    }

    const float thr = thrDb_;
    const float invR = invRatio_;
    const float att = attCoeff_;
    const float rel = relCoeff_;
    const float relSlow = relSlowCoeff_;
    const float rmsA = rmsCoeff_;
    const float rmsB = 1.0f - rmsA;
    const float mkStep = (makeupTarget_ - makeupCur_) * kInvBlock;

    float rmsSq = rmsSq_;
    float gr = grDb_;
    float mk = makeupCur_;
    float blockMinGain = 1.0f;
    float blockScPeak = 0.0f;
    float* ringL = laL_.data();
    float* ringR = laR_.data();
    int pos = laPos_;

    for (int i = 0; i < n; ++i)
    {
        const float kl = kL[i];
        const float kr = kR[i];
        float level = 0.0f;
        if (mode_ == 0)
        {
            const float al = dsp::absf(kl);
            const float ar = dsp::absf(kr);
            level = al > ar ? al : ar;
        }
        else
        {
            const float sq = 0.5f * (kl * kl + kr * kr);
            rmsSq = rmsA * rmsSq + rmsB * sq;
            if (! (rmsSq >= 1e-24f))
                rmsSq = 0.0f;
            level = std::sqrt(rmsSq);
        }
        if (! (level >= kLevelFloor))
            level = kLevelFloor;
        if (extSc && level > blockScPeak)
            blockScPeak = level;

        const float inDb = 6.020599913279624f * fastLog2(level);
        float outDb = inDb;
        const float diff = inDb - thr;
        if (diff >= kHalfKneeDb)
            outDb = thr + diff * invR;
        else if (diff > -kHalfKneeDb)
        {
            const float kd = diff + kHalfKneeDb;
            outDb = inDb + ((invR - 1.0f) * (kd * kd)) / (2.0f * kKneeWidthDb);
        }

        const float targetGr = inDb - outDb;
        if (targetGr > gr)
        {
            gr = att * gr + (1.0f - att) * targetGr;
        }
        else
        {
            const float effRel = (mode_ == 2 && gr < 6.0f) ? relSlow : rel;
            gr = effRel * gr + (1.0f - effRel) * targetGr;
        }
        if (! (gr >= 1e-6f))
            gr = 0.0f;

        const float gain = gr == 0.0f ? 1.0f : fastExp2(-gr * 0.05f * kLog2_10);
        if (gain < blockMinGain)
            blockMinGain = gain;

        mk = mk + mkStep;
        const float totalGain = gain * mk;

        if (lookAhead_)
        {
            const int rd = (pos + 1 < laLen_) ? (pos + 1) : 0;
            const float dl = ringL[rd];
            const float dr = ringR[rd];
            ringL[pos] = left[i];
            ringR[pos] = right[i];
            pos = rd;
            left[i] = dl * totalGain;
            right[i] = dr * totalGain;
        }
        else
        {
            left[i] = left[i] * totalGain;
            right[i] = right[i] * totalGain;
        }
    }

    if (! std::isfinite(rmsSq) || rmsSq < 1e-24f)
        rmsSq = 0.0f;
    if (! std::isfinite(gr) || gr < 1e-6f)
        gr = 0.0f;
    if (! std::isfinite(blockMinGain))
        blockMinGain = 1.0f;
    rmsSq_ = rmsSq;
    grDb_ = gr;
    makeupCur_ = makeupTarget_;
    minGain_ = blockMinGain;
    scLevel_ = (extSc && std::isfinite(blockScPeak)) ? blockScPeak : 0.0f;
    laPos_ = pos;

    const float oL = dsp::vec::peakAbs(left, n);
    const float oR = dsp::vec::peakAbs(right, n);
    const float oPk = oL > oR ? oL : oR;
    outPeak_ = std::isfinite(oPk) ? oPk : 0.0f;
    if (! std::isfinite(inPeakL_))
        inPeakL_ = 0.0f;
    if (! std::isfinite(inPeakR_))
        inPeakR_ = 0.0f;
}
} // namespace fx::effects

namespace
{
constexpr std::string_view kStudioCompOptions[] = {"fx.studioComp.type1", "fx.studioComp.type2",
                                                   "fx.studioComp.lookAhead"};
}

const fx::EffectDescriptor fx::effects::kStudioCompEffect{
    .id = "studioComp",
    .name = "STUDIO COMP",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.studioComp.threshold", "fx.studioComp.ratio", "fx.studioComp.attack", "fx.studioComp.release",
               "fx.studioComp.makeup", "fx.studioComp.mix"},
    .options = kStudioCompOptions,
    .visual = "meters",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::StudioComp>,
    .featureFlag = {}};
