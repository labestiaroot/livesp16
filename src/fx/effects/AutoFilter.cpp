#include "fx/effects/AutoFilter.h"

#include "dsp/Numerics.h"
#include "dsp/kernels/afs_ladder.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "fx/Knobs.h"
#include "fx/effects/Effects.h"

#include <cmath>
#include <string_view>

namespace fx::effects
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr int kSubBlock = base::kBlockFrames / 8; // 8 sub-blocks of 8 frames
constexpr std::uint32_t kShSeed = 0x5EED1600u;

float clamp01(float v) noexcept
{
    return v >= 0.0f ? (v <= 1.0f ? v : 1.0f) : 0.0f;
}

float flushDenormal(float v) noexcept
{
    return (std::isfinite(v) && dsp::absf(v) >= 1e-24f) ? v : 0.0f;
}

float nextSh(std::uint32_t& state) noexcept
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(state >> 8) * (1.0f / 8388608.0f) - 1.0f;
}
} // namespace

void AutoFilter::prepare(double sampleRate, int)
{
    if (! std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0)
        sampleRate = 44100.0;
    fs_ = sampleRate;
    envAtt_ = static_cast<float>(std::exp(-1.0 / (0.002 * sampleRate)));
    envRel_ = static_cast<float>(std::exp(-1.0 / (0.080 * sampleRate)));
    clear();
}

void AutoFilter::clear() noexcept
{
    p_[0] = 0.926f;         // 12000 Hz
    p_[1] = 0.0f;           // 0 % resonance
    p_[2] = 0.0f;           // 0 dB drive
    p_[3] = 0.5f;           // 0 % envAmt
    p_[4] = 99.0f / 999.0f; // 1.00 Hz
    p_[5] = 1.0f;           // 100 % mix
    topo_ = 0;
    lfoMode_ = 0;
    sync_ = false;
    reset();
}

void AutoFilter::zeroFilterState() noexcept
{
    ic1_[0] = ic1_[1] = ic2_[0] = ic2_[1] = 0.0f;
    for (auto& st : ladder_)
        st[0] = st[1] = 0.0f;
}

void AutoFilter::reset() noexcept
{
    for (int k = 0; k < base::kKnobs; ++k)
        cur_[k] = p_[k];
    prevTopo_ = topo_;
    env_ = 0.0f;
    normCutoff_ = p_[0];
    retrigger();
    zeroFilterState();
}

void AutoFilter::retrigger() noexcept
{
    lfoPhase_ = 0.0f;
    shRng_ = kShSeed;
    shVal_ = 0.0f;
}

void AutoFilter::setParam(int index, float value01) noexcept
{
    if (index >= 0 && index < base::kKnobs)
        p_[index] = clamp01(value01);
}

void AutoFilter::setOption(int which, int value) noexcept
{
    switch (which)
    {
    case kOptTopology:
        topo_ = value < 0 ? 0 : (value > 4 ? 4 : value);
        break;
    case kOptLfo:
        lfoMode_ = value < 0 ? 0 : (value > 4 ? 4 : value);
        break;
    case kOptSync:
        sync_ = value != 0;
        break;
    case kRetrigger:
        if (value != 0)
            retrigger();
        break;
    case kClearState:
        if (value != 0)
            clear();
        break;
    default:
        break;
    }
}

float AutoFilter::telemetry(int which) const noexcept
{
    return which == kTelCutoffNorm ? normCutoff_ : 0.0f;
}

void AutoFilter::process(float* left, float* right, const ProcessContext& ctx) noexcept
{
    APP_FX_NOFUSE
    constexpr int n = base::kBlockFrames;

    if (topo_ != prevTopo_)
    {
        prevTopo_ = topo_;
        zeroFilterState();
    }

    const float* keyL = ctx.sidechainL != nullptr ? ctx.sidechainL : left;
    const float* keyR = ctx.sidechainR != nullptr ? ctx.sidechainR : right;

    const double bpm = (std::isfinite(ctx.bpm) && ctx.bpm >= 0.5) ? (ctx.bpm <= 999.0 ? ctx.bpm : 999.0) : 0.5;
    double lfoHz = 1.0;
    if (sync_)
    {
        const int idx = fx::stepIndex(p_[4], fx::syncGrid(fx::Family::Phaser));
        const double beats = static_cast<double>(fx::syncBeats(fx::Family::Phaser, idx));
        lfoHz = (bpm / 60.0) / (beats > 1e-4 ? beats : 1.0);
    }
    else
    {
        const int idx = fx::stepIndex(p_[4], fx::freeGrid(fx::Family::Phaser));
        lfoHz = static_cast<double>(idx) * 0.01;
    }
    const float lfoInc = static_cast<float>(lfoHz / fs_);

    float step[base::kKnobs]{};
    for (int k = 0; k < base::kKnobs; ++k)
        step[k] = (p_[k] - cur_[k]) * 0.125f;

    const float maxFc = static_cast<float>(0.45 * fs_);
    const float att = envAtt_;
    const float rel = envRel_;

    for (int sub = 0; sub < 8; ++sub)
    {
        for (int k = 0; k < base::kKnobs; ++k)
            cur_[k] = sub == 7 ? p_[k] : (cur_[k] + step[k]);

        // Advance envelope follower and LFO over this 8-sample sub-block
        float lfoOut = 0.0f;
        const int baseIdx = sub * kSubBlock;
        for (int j = 0; j < kSubBlock; ++j)
        {
            const int idx = baseIdx + j;
            const float kl = keyL[idx];
            const float kr = keyR[idx];
            const float al = std::isfinite(kl) ? dsp::absf(kl) : 0.0f;
            const float ar = std::isfinite(kr) ? dsp::absf(kr) : 0.0f;
            const float pk = al > ar ? al : ar;
            const float c = pk > env_ ? att : rel;
            env_ = c * env_ + (1.0f - c) * pk;
            if (! (env_ >= 1e-24f) || ! std::isfinite(env_))
                env_ = 0.0f;

            lfoPhase_ = lfoPhase_ + lfoInc;
            if (! std::isfinite(lfoPhase_))
                lfoPhase_ = 0.0f;
            else if (lfoPhase_ >= 1.0f)
            {
                lfoPhase_ = lfoPhase_ - std::floor(lfoPhase_);
                shVal_ = nextSh(shRng_);
            }
        }

        switch (lfoMode_)
        {
        case 1:
            lfoOut = 0.25f * static_cast<float>(std::sin(kTwoPi * static_cast<double>(lfoPhase_)));
            break;
        case 2:
            lfoOut = 0.60f * static_cast<float>(std::sin(kTwoPi * static_cast<double>(lfoPhase_)));
            break;
        case 3:
        {
            const float tri = 4.0f * dsp::absf(lfoPhase_ - 0.5f) - 1.0f;
            lfoOut = 0.50f * tri;
            break;
        }
        case 4:
            lfoOut = 0.50f * shVal_;
            break;
        default:
            lfoOut = 0.0f;
            break;
        }

        const double baseHz = 20.0 * std::pow(1000.0, static_cast<double>(cur_[0]));
        const double envAmt = static_cast<double>(cur_[3]) * 2.0 - 1.0;
        const double octMod = envAmt * static_cast<double>(env_) * 5.0 + static_cast<double>(lfoOut) * 3.0;
        double modHz = baseHz * std::exp2(octMod);
        if (! (modHz >= 20.0))
            modHz = 20.0;
        if (modHz > static_cast<double>(maxFc))
            modHz = static_cast<double>(maxFc);
        if (modHz > 20000.0)
            modHz = 20000.0;

        normCutoff_ = clamp01(static_cast<float>(std::log10(modHz / 20.0) / 3.0));
        const float driveLin = static_cast<float>(std::pow(10.0, static_cast<double>(cur_[2] * 24.0f * 0.05f)));
        const float res = cur_[1];

        if (topo_ < 4)
        {
            const double g = std::tan(kPi * modHz / fs_);
            const double q = 0.5 + 11.5 * static_cast<double>(res * res);
            const double kD = 1.0 / q;
            const double a1d = 1.0 / (1.0 + g * (g + kD));
            const float a1 = static_cast<float>(a1d);
            const float a2 = static_cast<float>(g * a1d);
            const float a3 = static_cast<float>(g * g * a1d);
            const float k = static_cast<float>(kD);

            for (int c = 0; c < 2; ++c)
            {
                float* ch = (c == 0 ? left : right) + baseIdx;
                float s1 = ic1_[c], s2 = ic2_[c];
                for (int j = 0; j < kSubBlock; ++j)
                {
                    const float in = driveLin > 1.001f ? dsp::afs::saturate(ch[j] * driveLin) : ch[j];
                    const float v3 = in - s2;
                    const float v1 = a1 * s1 + a2 * v3;
                    const float v2 = s2 + a2 * s1 + a3 * v3;
                    s1 = 2.0f * v1 - s1;
                    s2 = 2.0f * v2 - s2;
                    if (topo_ == 0)
                        ch[j] = v2;
                    else if (topo_ == 1)
                        ch[j] = (in - k * v1) - v2;
                    else if (topo_ == 2)
                        ch[j] = v1;
                    else
                        ch[j] = in - k * v1;
                }
                ic1_[c] = flushDenormal(s1);
                ic2_[c] = flushDenormal(s2);
            }
        }
        else
        {
            const double gTan = std::tan(kPi * modHz / fs_);
            const double gd = gTan / (1.0 + gTan);
            const double g2 = gd * gd;
            const double g3 = g2 * gd;
            const double g4 = g2 * g2;
            const double kFb = 3.9 * static_cast<double>(res);
            const double invD = 1.0 / (1.0 + kFb * g4);
            const float G = static_cast<float>(gd);
            const float G2 = static_cast<float>(g2);
            const float G3 = static_cast<float>(g3);
            const float inv = static_cast<float>(invD);
            const float kio = static_cast<float>(kFb * invD * (1.0 - gd));
            const float comp = 1.0f + 0.35f * static_cast<float>(kFb);

            for (int c = 0; c < 2; ++c)
            {
                float* ch = (c == 0 ? left : right) + baseIdx;
                float s1 = ladder_[0][c];
                float s2 = ladder_[1][c];
                float s3 = ladder_[2][c];
                float s4 = ladder_[3][c];
                for (int j = 0; j < kSubBlock; ++j)
                {
                    const float x = ch[j] * driveLin;
                    const float sumS = (G3 * s1 + G2 * s2) + (G * s3 + s4);
                    const float u = dsp::afs::saturate(x * inv - kio * sumS);

                    const float v1 = (u - s1) * G;
                    const float y1 = v1 + s1;
                    s1 = y1 + v1;

                    const float v2 = (dsp::afs::saturateInner(y1) - s2) * G;
                    const float y2 = v2 + s2;
                    s2 = y2 + v2;

                    const float v3 = (dsp::afs::saturateInner(y2) - s3) * G;
                    const float y3 = v3 + s3;
                    s3 = y3 + v3;

                    const float v4 = (dsp::afs::saturateInner(y3) - s4) * G;
                    const float y4 = v4 + s4;
                    s4 = y4 + v4;

                    ch[j] = y4 * comp;
                }
                ladder_[0][c] = flushDenormal(s1);
                ladder_[1][c] = flushDenormal(s2);
                ladder_[2][c] = flushDenormal(s3);
                ladder_[3][c] = flushDenormal(s4);
            }
        }
    }
    (void) n;
}
} // namespace fx::effects

namespace
{
constexpr std::string_view kAutoFilterOptions[] = {"fx.autoFilter.type1", "fx.autoFilter.type2", "fx.autoFilter.sync"};
}

const fx::EffectDescriptor fx::effects::kAutoFilterEffect{
    .id = "autoFilter",
    .name = "AUTO FILTER",
    .slots = fx::kAllSlotKinds,
    .params = {"fx.autoFilter.cutoff", "fx.autoFilter.resonance", "fx.autoFilter.drive", "fx.autoFilter.envAmt",
               "fx.autoFilter.lfoRate", "fx.autoFilter.mix"},
    .options = kAutoFilterOptions,
    .visual = "autoFilterCurve",
    .shell = {.gateMode = static_cast<std::uint8_t>(fx::GateMode::Open),
              .mixLaw = static_cast<std::uint8_t>(fx::MixLaw::CrossfadeK5),
              .wetHighPass = false,
              .skipWhenSilent = false,
              .clampOutput = false},
    .create = &fx::make<fx::effects::AutoFilter>,
    .featureFlag = {}};
