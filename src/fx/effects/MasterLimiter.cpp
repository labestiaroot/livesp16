#include "fx/effects/MasterLimiter.h"

#include "dsp/Numerics.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/effects/Effects.h"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace fx::effects
{
namespace
{
constexpr float kLevelFloor = 1e-8f;
constexpr float kInvBlock = 1.0f / static_cast<float>(base::kBlockFrames);

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

float dbToLin(float db) noexcept
{
    return static_cast<float>(std::pow(10.0, static_cast<double>(db * 0.05f)));
}

float softClipSample(float x, float ceilLin, float amount) noexcept
{
    APP_FX_NOFUSE
    if (amount <= 0.0f || ceilLin <= 1e-6f)
        return x;
    const float kneeStart = ceilLin * (1.0f - 0.35f * amount);
    const float ax = dsp::absf(x);
    if (ax <= kneeStart)
        return x;
    const float excess = ax - kneeStart;
    const float head = ceilLin - kneeStart + 1e-6f;
    const float comp = kneeStart + head * (excess / (excess + head));
    const float y = x >= 0.0f ? comp : -comp;
    return x + amount * (y - x);
}
} // namespace

void MasterLimiter::Deque::prepare(int capacity)
{
    cap = capacity;
    val.assign(static_cast<std::size_t>(cap), 0.0f); // rt-ok: prepare, message thread
    pos.assign(static_cast<std::size_t>(cap), 0u);   // rt-ok: prepare, message thread
    reset();
}

void MasterLimiter::Deque::reset() noexcept
{
    head = 0;
    tail = 0;
    count = 0;
}

float MasterLimiter::Deque::pushAndMax(float v, std::uint16_t sampleIdx, std::uint16_t winLen) noexcept
{
    if (! std::isfinite(v))
        v = 0.0f;
    while (count > 0)
    {
        const int prev = (tail - 1 + cap) % cap;
        if (val[static_cast<std::size_t>(prev)] <= v)
        {
            tail = prev;
            --count;
        }
        else
            break;
    }
    val[static_cast<std::size_t>(tail)] = v;
    pos[static_cast<std::size_t>(tail)] = sampleIdx;
    tail = (tail + 1) % cap;
    ++count;

    while (count > 0 && static_cast<std::uint16_t>(sampleIdx - pos[static_cast<std::size_t>(head)]) >= winLen)
    {
        head = (head + 1) % cap;
        --count;
    }
    return count > 0 ? val[static_cast<std::size_t>(head)] : 0.0f;
}

void MasterLimiter::prepare(double sampleRate, int)
{
    if (! std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0)
        sampleRate = 44100.0;
    fs_ = sampleRate;
    delaySamples_ = std::max(1, static_cast<int>(std::lround(0.002 * sampleRate)));
    laLen_ = delaySamples_ + 1;
    laL_.assign(static_cast<std::size_t>(laLen_), 0.0f); // rt-ok: prepare, message thread
    laR_.assign(static_cast<std::size_t>(laLen_), 0.0f); // rt-ok: prepare, message thread
    dqL_.prepare(laLen_);
    dqR_.prepare(laLen_);
    attCoeff_ = static_cast<float>(std::exp(-1.0 / (0.35 * static_cast<double>(delaySamples_))));
    rmsCoeff_ = static_cast<float>(std::exp(-1.0 / (0.300 * sampleRate)));
    clear();
}

void MasterLimiter::clear() noexcept
{
    p_[0] = 0.0f;   // 0 dB gain
    p_[1] = 0.975f; // -0.3 dB ceiling
    p_[2] = 0.5f;   // 100 ms release
    p_[3] = 0.0f;   // 0 % softClip
    p_[4] = 1.0f;   // 100 % link
    p_[5] = 0.5f;   // 50 % autoRel
    mode_ = 0;
    reset();
}

void MasterLimiter::updateConstants() noexcept
{
    gainTarget_ = dbToLin(clamp01(p_[0]) * 24.0f);
    ceilLin_ = dbToLin(-12.0f + clamp01(p_[1]) * 12.0f);
    const double relMs = 10.0 * std::pow(100.0, static_cast<double>(clamp01(p_[2])));
    const double modeScale = mode_ == 1 ? 0.5 : 1.0;
    relFastCoeff_ = static_cast<float>(std::exp(-1.0 / ((relMs * modeScale * 0.001) * fs_)));
    relSlowCoeff_ = static_cast<float>(std::exp(-1.0 / ((relMs * modeScale * 2.5 * 0.001) * fs_)));
    dirty_ = false;
}

void MasterLimiter::reset() noexcept
{
    updateConstants();
    gainCur_ = gainTarget_;
    envL_ = 1.0f;
    envR_ = 1.0f;
    minGain_ = 1.0f;
    rmsSq_ = 0.0f;
    grActivity_ = 0.0f;
    laPos_ = 0;
    sampleCounter_ = 0;
    std::fill(laL_.begin(), laL_.end(), 0.0f);
    std::fill(laR_.begin(), laR_.end(), 0.0f);
    dqL_.reset();
    dqR_.reset();
}

void MasterLimiter::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
    {
        p_[index] = clamp01(value01);
        dirty_ = true;
    }
}

void MasterLimiter::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptMode:
        mode_ = value < 0 ? 0 : (value > 2 ? 2 : value);
        dirty_ = true;
        break;
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

float MasterLimiter::telemetry(int which) const noexcept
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
    case kTelRmsLevel:
    {
        const float r = std::sqrt(rmsSq_);
        return r > 2.0f ? 2.0f : r;
    }
    default:
        return 0.0f;
    }
}

void MasterLimiter::fillTelemetry(EffectTelemetry& out) const noexcept
{
    const float g = (std::isfinite(minGain_) && minGain_ > kLevelFloor)
                        ? std::min(minGain_, 1.0f)
                        : (minGain_ <= kLevelFloor ? kLevelFloor : 1.0f);
    const float db = 20.0f * std::log10(g);
    out.grDb = std::isfinite(db) ? std::clamp(db, -96.0f, 0.0f) : 0.0f;
}

void MasterLimiter::process(float* left, float* right, const ProcessContext&) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;

    if (dirty_)
        updateConstants();

    const float gStep = (gainTarget_ - gainCur_) * kInvBlock;
    const float ceil = ceilLin_;
    const float link = clamp01(p_[4]);
    const float autoRel = clamp01(p_[5]);
    const float softAmt = mode_ == 2 ? std::max(0.35f, clamp01(p_[3])) : clamp01(p_[3]);
    const float att = attCoeff_;
    const float relFast = relFastCoeff_;
    const float relSlow = relSlowCoeff_;
    const float rmsA = rmsCoeff_;
    const float rmsB = 1.0f - rmsA;
    const std::uint16_t winLen = static_cast<std::uint16_t>(laLen_);

    float gIn = gainCur_;
    float eL = envL_;
    float eR = envR_;
    float blockMinGain = 1.0f;
    float rmsSq = rmsSq_;
    float grAct = grActivity_;
    int pos = laPos_;
    std::uint16_t sc = sampleCounter_;
    float* ringL = laL_.data();
    float* ringR = laR_.data();

    for (int i = 0; i < n; ++i)
    {
        gIn = gIn + gStep;
        float xL = left[i] * gIn;
        float xR = right[i] * gIn;
        if (! std::isfinite(xL)) [[unlikely]]
            xL = 0.0f;
        if (! std::isfinite(xR)) [[unlikely]]
            xR = 0.0f;

        if (softAmt > 0.0f)
        {
            xL = softClipSample(xL, ceil, softAmt);
            xR = softClipSample(xR, ceil, softAmt);
        }

        const int rd = (pos + 1 < laLen_) ? (pos + 1) : 0;
        const float delL = ringL[rd];
        const float delR = ringR[rd];
        ringL[pos] = xL;
        ringR[pos] = xR;
        pos = rd;

        const float pkL = dqL_.pushAndMax(dsp::absf(xL), sc, winLen);
        const float pkR = dqR_.pushAndMax(dsp::absf(xR), sc, winLen);
        ++sc;

        const float pkMax = pkL > pkR ? pkL : pkR;
        const float effL = pkL + link * (pkMax - pkL);
        const float effR = pkR + link * (pkMax - pkR);

        const float reqL = effL > ceil ? (ceil / effL) : 1.0f;
        const float reqR = effR > ceil ? (ceil / effR) : 1.0f;
        const float reqMin = reqL < reqR ? reqL : reqR;

        grAct = 0.995f * grAct + 0.005f * (1.0f - reqMin);
        const float blend = autoRel * (grAct > 1.0f ? 1.0f : grAct);
        const float rel = relFast + blend * (relSlow - relFast);

        eL = reqL < eL ? (att * eL + (1.0f - att) * reqL) : (rel * eL + (1.0f - rel) * reqL);
        eR = reqR < eR ? (att * eR + (1.0f - att) * reqR) : (rel * eR + (1.0f - rel) * reqR);

        const float adL = dsp::absf(delL);
        const float adR = dsp::absf(delR);
        if (adL > 1e-12f)
        {
            const float maxAllowedL = ceil / adL;
            if (eL > maxAllowedL)
                eL = maxAllowedL;
        }
        if (adR > 1e-12f)
        {
            const float maxAllowedR = ceil / adR;
            if (eR > maxAllowedR)
                eR = maxAllowedR;
        }
        if (eL > 1.0f)
            eL = 1.0f;
        if (eR > 1.0f)
            eR = 1.0f;

        const float yL = delL * eL;
        const float yR = delR * eR;
        left[i] = yL;
        right[i] = yR;

        const float eg = eL < eR ? eL : eR;
        if (eg < blockMinGain)
            blockMinGain = eg;

        const float sq = 0.5f * (yL * yL + yR * yR);
        rmsSq = rmsA * rmsSq + rmsB * sq;
        if (! (rmsSq >= 1e-24f))
            rmsSq = 0.0f;
    }

    if (! std::isfinite(eL) || eL < 0.0f)
        eL = 1.0f;
    if (! std::isfinite(eR) || eR < 0.0f)
        eR = 1.0f;
    if (! std::isfinite(rmsSq) || rmsSq < 1e-24f)
        rmsSq = 0.0f;
    if (! std::isfinite(grAct))
        grAct = 0.0f;
    if (! std::isfinite(blockMinGain))
        blockMinGain = 1.0f;
    gainCur_ = gainTarget_;
    envL_ = eL;
    envR_ = eR;
    minGain_ = blockMinGain;
    rmsSq_ = rmsSq;
    grActivity_ = grAct;
    laPos_ = pos;
    sampleCounter_ = sc;
}
} // namespace fx::effects

namespace
{
constexpr std::string_view kMasterLimiterOptions[] = {"fx.masterLimiter.type1"};
}

const fx::EffectDescriptor fx::effects::kMasterLimiterEffect{
    .id = "masterLimiter",
    .name = "MASTER LIMITER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.masterLimiter.gain", "fx.masterLimiter.ceiling", "fx.masterLimiter.release",
               "fx.masterLimiter.softClip", "fx.masterLimiter.link", "fx.masterLimiter.autoRel"},
    .options = kMasterLimiterOptions,
    .visual = "meters",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::WetOnly),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::MasterLimiter>,
    .featureFlag = {}};
