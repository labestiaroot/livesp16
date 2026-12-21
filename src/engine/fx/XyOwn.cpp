#include "engine/fx/XyOwn.h"

#include "base/IntMath.h"
#include "base/NearMath.h"
#include "engine/Block.h"

#include <algorithm>
#include <cmath>

namespace engine::fxbank
{
namespace
{
constexpr double kPi = 3.14159265358979;
constexpr double kDelaySeconds = 2.0; // on-demand echo tank (1 bar @ 120 BPM)

float clamp01(float v) noexcept
{
    return std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
}

XyFilterCoefficients svfCoef(double hz, float q, double sr) noexcept
{
    const double g = std::tan(kPi * std::clamp(hz, 20.0, 0.45 * sr) / sr);
    const double k = 1.0 / static_cast<double>(std::max(0.5f, q));
    const double a1 = 1.0 / (1.0 + g * (g + k));
    return {static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1), static_cast<float>(k)};
}

struct Sweep
{
    XyFilterCoefficients current, step;
    Sweep(XyFilterCoefficients& previous, XyFilterCoefficients target) noexcept
        : current(previous.a1 > 0.0f ? previous : target),
          step{(target.a1 - current.a1) / kBlockFrames, (target.a2 - current.a2) / kBlockFrames,
               (target.a3 - current.a3) / kBlockFrames, (target.k - current.k) / kBlockFrames}
    {
        previous = target;
    }
    const XyFilterCoefficients& next() noexcept
    {
        current.a1 += step.a1;
        current.a2 += step.a2;
        current.a3 += step.a3;
        current.k += step.k;
        return current;
    }
};

enum class SvfMode : std::uint8_t
{
    Band,
    High,
    Low
};

template <SvfMode Mode> float svfTick(float& ic1, float& ic2, const XyFilterCoefficients& c, float v0) noexcept
{
    if (! std::isfinite(v0))
        v0 = 0.0f;
    const float v3 = v0 - ic2;
    const float v1 = c.a1 * ic1 + c.a2 * v3;
    const float v2 = ic2 + c.a2 * ic1 + c.a3 * v3;
    ic1 = 2.0f * v1 - ic1;
    ic2 = 2.0f * v2 - ic2;
    if (! std::isfinite(ic1) || ! std::isfinite(ic2))
    {
        ic1 = 0.0f;
        ic2 = 0.0f;
        return 0.0f;
    }
    if (std::fabs(ic1) < 1e-20f)
        ic1 = 0.0f;
    if (std::fabs(ic2) < 1e-20f)
        ic2 = 0.0f;
    if constexpr (Mode == SvfMode::High)
        return v0 - c.k * v1 - v2;
    else if constexpr (Mode == SvfMode::Low)
        return v2;
    else
        return c.k * v1;
}

double blockBeats(const XyOwnBlock& b) noexcept
{
    if (b.playing && std::isfinite(b.ppqStart) && std::isfinite(b.ppqEnd) && b.ppqEnd > b.ppqStart)
        return b.ppqEnd - b.ppqStart;
    const double bpm = std::isfinite(b.bpm) && b.bpm > 0.0 ? b.bpm : 120.0;
    return static_cast<double>(kBlockFrames) * bpm / (60.0 * b.sampleRate);
}

float polyBlep(double t, double dt) noexcept
{
    if (t < dt)
    {
        t /= dt;
        return static_cast<float>(t + t - t * t - 1.0);
    }
    if (t > 1.0 - dt)
    {
        t = (t - 1.0) / dt;
        return static_cast<float>(t * t + t + t + 1.0);
    }
    return 0.0f;
}

float spiralFeedback(float x) noexcept
{
    if (std::fabs(x) > 2.0f)
        return std::tanh(x);
    const float z = x * x;
    return x * (135135.0f + z * (17325.0f + z * (378.0f + z))) /
           (135135.0f + z * (62370.0f + z * (3150.0f + 28.0f * z)));
}

constexpr float kDetune[] = {0.0f, -0.11f, 0.11f, -0.23f, 0.23f, -0.37f, 0.37f};
constexpr float kPan[] = {0.0f, -0.35f, 0.35f, -0.7f, 0.7f, -1.0f, 1.0f};

double beatFrames(const XyOwnBlock& b) noexcept
{
    const double bpm = std::isfinite(b.bpm) && b.bpm > 0.0 ? b.bpm : 120.0;
    return 60.0 / bpm * b.sampleRate;
}
} // namespace

float tapeStopSeconds(float v) noexcept
{
    return kTapeMinSeconds * std::pow(kTapeMaxSeconds / kTapeMinSeconds, clamp01(v));
}
float noiseSweepHz(float v) noexcept
{
    return 100.0f * std::pow(120.0f, clamp01(v));
}
float synthNote(float v) noexcept
{
    return 33.0f + 60.0f * clamp01(v);
}
float synthHz(float note) noexcept
{
    return 440.0f * std::exp2((note - 69.0f) / 12.0f);
}

std::size_t XyOwnFx::echoTankFrames(double sampleRate) noexcept
{
    const double sr = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    return static_cast<std::size_t>(std::lround(kDelaySeconds * sr));
}

void XyOwnFx::prepare(double sampleRate) noexcept
{
    sampleRate_ = sampleRate > 0.0 ? sampleRate : base::kEngineRate;
    gatePole_ = std::exp(-1.0f / (0.002f * static_cast<float>(sampleRate_)));
    for (std::size_t v = 0; v < ratios_.size(); ++v)
        ratios_[v] = std::exp2(kDetune[v] / 12.0f);
    start(XyOwn::None);
}

void XyOwnFx::start(XyOwn kind) noexcept
{
    write_ = 0;
    lenNow_ = 0.0;
    lastTone_ = -1.0f;
    elapsed_ = 0;
    hp_[0] = hp_[1] = hpIn_[0] = hpIn_[1] = lp_[0] = lp_[1] = 0.0f;
    capture_ = 1.0f;
    gatePhase_ = 0.0;
    gate_ = 1.0f;
    if (kind != XyOwn::NoiseSweep && kind != XyOwn::Synth && kind != XyOwn::None)
        return;
    level_ = -1.0f;
    cutoff_ = {};
    svf_[0] = svf_[1] = {};
    if (kind != XyOwn::Synth)
        pink_ = {};
    if (kind != XyOwn::NoiseSweep)
    {
        for (std::size_t v = 0; v < phase_.size(); ++v)
            phase_[v] = std::fmod(static_cast<double>(v) * 0.618034, 1.0);
        synthHz_ = 0.0f;
    }
}

float XyOwnFx::noise() noexcept
{
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return static_cast<float>(static_cast<std::int32_t>(seed_)) * (1.0f / 2147483648.0f);
}

float XyOwnFx::pink(int ch, float w) noexcept
{
    auto& b = pink_[static_cast<std::size_t>(ch)];
    b[0] = 0.99886f * b[0] + w * 0.0555179f;
    b[1] = 0.99332f * b[1] + w * 0.0750759f;
    b[2] = 0.96900f * b[2] + w * 0.1538520f;
    b[3] = 0.86650f * b[3] + w * 0.3104856f;
    b[4] = 0.55000f * b[4] + w * 0.5329522f;
    b[5] = -0.7616f * b[5] - w * 0.0168980f;
    const float out = b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362f; // lint-ok: Kellet seventh term
    b[6] = w * 0.115926f;                                                           // lint-ok: Kellet seventh term
    return out * 0.11f;
}

void XyOwnFx::addDry(float* l, float* r, const float* gl, const float* gr) noexcept
{
    for (int n = 0; n < kBlockFrames; ++n)
    {
        l[n] += gl[n];
        r[n] += gr[n];
    }
    elapsed_ += kBlockFrames;
}

void XyOwnFx::synthBlock(float* l, float* r, const XyOwnBlock& b) noexcept
{
    const int wave = b.option[0];
    float note = synthNote(b.knob[0]);
    if (b.option[1] == 1)
        note = std::round(note);
    const float target = synthHz(note);
    const float glide = 1.0f - std::exp(-static_cast<float>(kBlockFrames) / (0.04f * static_cast<float>(b.sampleRate)));
    const float from = synthHz_ > 0.0f ? synthHz_ : target;
    const float to = from + (target - from) * glide;
    synthHz_ = to;
    const float y = clamp01(b.knob[1]);
    Sweep sweep(cutoff_, svfCoef(static_cast<double>(to) * std::pow(48.0, static_cast<double>(y)), 1.6f, b.sampleRate));
    const float level = 0.35f * clamp01(b.knob[2]) * clamp01(b.knob[2]);
    const int voices = wave == 0 ? kVoices : 1;
    const float norm = wave == 0 ? 0.42f : 1.0f;
    float gl[kBlockFrames], gr[kBlockFrames];
    const double invRate = 1.0 / b.sampleRate;
    float gain = level_ < 0.0f ? level : level_;
    const float increment = (level - gain) / kBlockFrames;
    level_ = level;
    for (int n = 0; n < kBlockFrames; ++n)
    {
        const float hz = from + (to - from) * static_cast<float>(n + 1) / static_cast<float>(kBlockFrames);
        float sl = 0.0f, sr = 0.0f;
        for (int v = 0; v < voices; ++v)
        {
            auto& t = phase_[static_cast<std::size_t>(v)];
            const double dt = static_cast<double>(hz * ratios_[static_cast<std::size_t>(v)]) * invRate;
            float o = 0.0f;
            if (wave == 2)
            {
                o = t < 0.5 ? 1.0f : -1.0f;
                o += polyBlep(t, dt);
                o -= polyBlep(base::fmodNear(t + 0.5, 1.0), dt);
            }
            else
                o = static_cast<float>(2.0 * t - 1.0) - polyBlep(t, dt);
            t += dt;
            if (t >= 1.0)
                t -= 1.0;
            const float pan = kPan[v];
            sl += o * (0.5f - 0.5f * pan) * 1.41f;
            sr += o * (0.5f + 0.5f * pan) * 1.41f;
        }
        const auto& c = sweep.next();
        sl = svfTick<SvfMode::Low>(svf_[0].ic1, svf_[0].ic2, c, sl * norm);
        sr = svfTick<SvfMode::Low>(svf_[1].ic1, svf_[1].ic2, c, sr * norm);
        gain += increment;
        gl[n] = gain * sl;
        gr[n] = gain * sr;
    }
    addDry(l, r, gl, gr);
}

void XyOwnFx::readDelay(float& left, float& right) const noexcept
{
    if (echoTank_ == nullptr || echoTank_->delayL.size() < 66 || echoTank_->delayR.size() < echoTank_->delayL.size() ||
        lenNow_ > base::toDouble(elapsed_))
    {
        left = right = 0.0f;
        return;
    }
    const auto& delayL = echoTank_->delayL;
    const auto& delayR = echoTank_->delayR;
    double pos = static_cast<double>(write_) - lenNow_;
    if (pos < 0.0)
        pos += static_cast<double>(delayL.size());
    if (! std::isfinite(pos) || pos < 0.0)
        pos = 0.0;
    const auto i = static_cast<std::size_t>(pos);
    const auto a = i >= delayL.size() ? 0 : i;
    const auto b = a + 1 == delayL.size() ? 0 : a + 1;
    const float f = static_cast<float>(pos - static_cast<double>(i));
    left = delayL[a] + (delayL[b] - delayL[a]) * f;
    right = delayR[a] + (delayR[b] - delayR[a]) * f;
}

void XyOwnFx::process(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept
{
    if (! std::isfinite(b.sampleRate) || b.sampleRate < 100.0)
        return;
    switch (kind)
    {
    case XyOwn::NoiseSweep:
    {
        const float q = 0.7f + 7.3f * clamp01(b.knob[2]);
        Sweep sweep(cutoff_, svfCoef(static_cast<double>(noiseSweepHz(b.knob[0])), q, b.sampleRate));
        const float level = 0.5f * clamp01(b.knob[1]) * clamp01(b.knob[1]);
        float gain = level_ < 0.0f ? level : level_;
        const float increment = (level - gain) / kBlockFrames;
        level_ = level;
        const bool high = b.option[0] == 0, pinkNoise = b.option[1] == 1;
        float gl[kBlockFrames], gr[kBlockFrames];
        for (int n = 0; n < kBlockFrames; ++n)
        {
            float w[2] = {noise(), noise()};
            if (pinkNoise)
                for (int ch = 0; ch < 2; ++ch)
                    w[ch] = pink(ch, w[ch]);
            const auto& c = sweep.next();
            const float sl = high ? svfTick<SvfMode::High>(svf_[0].ic1, svf_[0].ic2, c, w[0])
                                  : svfTick<SvfMode::Band>(svf_[0].ic1, svf_[0].ic2, c, w[0]);
            const float sr = high ? svfTick<SvfMode::High>(svf_[1].ic1, svf_[1].ic2, c, w[1])
                                  : svfTick<SvfMode::Band>(svf_[1].ic1, svf_[1].ic2, c, w[1]);
            gain += increment;
            gl[n] = gain * sl;
            gr[n] = gain * sr;
        }
        addDry(l, r, gl, gr);
        break;
    }
    case XyOwn::Synth: synthBlock(l, r, b); break;
    case XyOwn::Gate:
    {
        const double div = kRepeatBeats[stepOf<std::size(kRepeatBeats)>(b.knob[0])];
        const float depth = clamp01(b.knob[1]);
        const float a = b.sampleRate == sampleRate_
                            ? gatePole_
                            : std::exp(-1.0f / (0.002f * static_cast<float>(b.sampleRate)));
        double phase = gatePhase_;
        if (b.playing && b.ppqEnd > b.ppqStart && std::isfinite(b.ppqStart))
        {
            phase = std::fmod(b.ppqStart / div, 1.0);
            if (phase < 0.0)
                phase += 1.0;
        }
        const double step = blockBeats(b) / div / kBlockFrames;
        for (int n = 0; n < kBlockFrames; ++n)
        {
            const float target = phase < 0.5 ? 1.0f : 1.0f - depth;
            gate_ = target + (gate_ - target) * a;
            l[n] *= gate_;
            r[n] *= gate_;
            phase += step;
            if (phase >= 1.0)
                phase -= 1.0;
        }
        gatePhase_ = phase;
        break;
    }
    case XyOwn::EchoOut:
    case XyOwn::Spiral:
    case XyOwn::PingPong: echoBlock(kind, l, r, b); break;
    default: break;
    }
}

void XyOwnFx::echoBlock(XyOwn kind, float* l, float* r, const XyOwnBlock& b) noexcept
{
    if (echoTank_ == nullptr || echoTank_->delayL.size() < 66 || echoTank_->delayR.size() < echoTank_->delayL.size())
        return;
    auto& delayL = echoTank_->delayL;
    auto& delayR = echoTank_->delayR;
    const double maxLen = static_cast<double>(delayL.size()) - 2.0;
    const double beats = kEchoBeats[stepOf<std::size(kEchoBeats)>(b.knob[0])];
    const double target = std::clamp(beats * beatFrames(b), 64.0, maxLen);
    if (lenNow_ <= 0.0)
        lenNow_ = target;
    constexpr double glide = 0.0005, faster = -1.0, slower = 0.75;
    const double distance = target - lenNow_;
    const bool moving = distance != 0.0 && distance > faster * (1.0 / glide + kBlockFrames) &&
                        distance < slower * (1.0 / glide + kBlockFrames);
    const double stepNow = std::clamp(distance * glide, faster, slower);
    const float y = clamp01(b.knob[1]);
    const auto window = static_cast<std::int64_t>(target);
    int closeAt = kBlockFrames;
    if (kind == XyOwn::EchoOut && capture_ > 0.0f)
        closeAt = capture_ < 1.0f ? 0 : static_cast<int>(std::clamp<std::int64_t>(window - elapsed_, 0, kBlockFrames));
    const float tone = clamp01(b.knob[2]);
    if (kind != XyOwn::EchoOut && (tone != lastTone_ || b.sampleRate != sampleRate_))
    {
        const bool spiral = kind == XyOwn::Spiral;
        const float scale = -2.0f * static_cast<float>(kPi) * (spiral ? 100.0f : 1000.0f);
        pole_ = std::exp(scale * std::pow(spiral ? 20.0f : 16.0f, tone) / static_cast<float>(b.sampleRate));
        lastTone_ = b.sampleRate == sampleRate_ ? tone : -1.0f;
    }
    const float pole = pole_;
    float fb = 0.3f + 0.65f * y;
    if (kind == XyOwn::Spiral)
        fb = 0.5f + 0.55f * y;
    else if (kind == XyOwn::PingPong)
        fb = 0.9f * y;
    float gain = elapsed_ == 0 ? fb : feedback_;
    const float increment = (fb - gain) / kBlockFrames;
    feedback_ = fb;
    constexpr float step = 1.0f / kBlockFrames;
    float record = elapsed_ == 0 ? 0.0f : 1.0f;
    const float recordStep = elapsed_ == 0 ? step : 0.0f;
    const auto size = delayL.size();
    for (int n = 0; n < kBlockFrames; ++n)
    {
        lenNow_ += moving ? std::clamp((target - lenNow_) * glide, faster, slower) : stepNow;
        float dl, dr;
        readDelay(dl, dr);
        gain += increment;
        const float inL = l[n], inR = r[n];
        float wl = 0.0f, wr = 0.0f;
        switch (kind)
        {
        case XyOwn::EchoOut:
        {
            if (n >= closeAt)
                capture_ = std::max(0.0f, capture_ - step);
            const float gl = inL * capture_, gr = inR * capture_;
            wl = gl * record + dl * gain;
            wr = gr * record + dr * gain;
            l[n] = gl + dl;
            r[n] = gr + dr;
            break;
        }
        case XyOwn::Spiral:
        {
            float h[2] = {dl, dr};
            for (int ch = 0; ch < 2; ++ch)
            {
                hp_[ch] = pole * (hp_[ch] + h[ch] - hpIn_[ch]);
                hpIn_[ch] = h[ch];
                h[ch] = spiralFeedback(hp_[ch] * gain);
            }
            wl = inL * record + h[0];
            wr = inR * record + h[1];
            l[n] = inL + dl;
            r[n] = inR + dr;
            break;
        }
        case XyOwn::PingPong:
        {
            lp_[0] = dl + (lp_[0] - dl) * pole;
            lp_[1] = dr + (lp_[1] - dr) * pole;
            wl = 0.5f * (inL + inR) * record + lp_[1] * gain;
            wr = lp_[0] * gain;
            l[n] = inL + dl;
            r[n] = inR + dr;
            break;
        }
        default: break;
        }
        record += recordStep;
        delayL[write_] = std::isfinite(wl) ? wl : 0.0f;
        delayR[write_] = std::isfinite(wr) ? wr : 0.0f;
        if (++write_ == size)
            write_ = 0;
        ++elapsed_;
    }
}
} // namespace engine::fxbank
