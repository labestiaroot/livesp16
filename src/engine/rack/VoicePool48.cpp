#include "engine/rack/VoicePool48.h"

#include <algorithm>
#include <cmath>

namespace engine::rack
{
namespace
{
constexpr float kTwoPi = 6.283185307179586f;

float dbVelGain(std::uint8_t vel) noexcept
{
    const float v = static_cast<float>(std::clamp<int>(vel, 0, 127)) / 127.0f;
    return v * v;
}
} // namespace

PoolVoice::~PoolVoice()
{
    setSample(nullptr);
}

void PoolVoice::setSample(const core::audio::SampleBuffer* s) noexcept
{
    if (s == sample_)
        return;
    if (sample_ != nullptr)
        core::audio::release(sample_);
    sample_ = s;
    if (sample_ != nullptr)
        core::audio::retain(sample_);
}

void PoolVoice::prepare(double sampleRate) noexcept
{
    fs_ = sampleRate > 0.0 ? sampleRate : 44100.0;
    chokeStep_ = 1.0f / std::max(1.0f, static_cast<float>(0.002 * fs_));
    killImmediate();
}

void PoolVoice::enterIdleSleep() noexcept
{
    active_ = false;
    stage_ = EnvStage::Idle;
    env_ = 0.0f;
    filterS_[0] = filterS_[1] = 0.0f;
    setSample(nullptr);
}

void PoolVoice::killImmediate() noexcept
{
    enterIdleSleep();
}

void PoolVoice::choke() noexcept
{
    if (! active_ || stage_ == EnvStage::ChokeFade)
        return;
    stage_ = EnvStage::ChokeFade;
}

void PoolVoice::trigger(const VoiceTrigger& t, std::uint64_t ageOrder) noexcept
{
    cell_ = t.cell;
    chokeGroup_ = t.chokeGroup;
    priority_ = t.priority;
    synth_ = t.synth;
    age_ = ageOrder;

    const float vel = dbVelGain(t.velocity);
    const float g = std::max(0.0f, t.gain) * vel;
    const float pan = std::clamp(t.pan, -1.0f, 1.0f);
    gainL_ = g * (pan > 0.0f ? 1.0f - pan : 1.0f);
    gainR_ = g * (pan < 0.0f ? 1.0f + pan : 1.0f);

    // Envelope rates (no per-sample libm).
    const float atkSamples = std::max(1.0f, static_cast<float>(static_cast<double>(t.attackMs) * 0.001 * fs_));
    attackStep_ = t.attackMs <= 0.1f ? 1.0f : (1.0f / atkSamples);
    holdLeft_ = std::max(0, static_cast<int>(static_cast<double>(t.holdMs) * 0.001 * fs_));
    const float relSamples = std::max(16.0f, static_cast<float>(static_cast<double>(t.releaseMs) * 0.001 * fs_));
    // Decay coefficient reaching -90 dB (1e-4.5) in releaseMs.
    releaseCoeff_ = static_cast<float>(std::exp(-10.361632918 / static_cast<double>(relSamples)));
    if (t.attackMs <= 0.1f)
    {
        env_ = 1.0f;
        stage_ = holdLeft_ > 0 ? EnvStage::Hold : EnvStage::Release;
    }
    else
    {
        env_ = 0.0f;
        stage_ = EnvStage::Attack;
    }

    // Filter setup.
    const float fc = std::clamp(t.cutoffHz, 20.0f, static_cast<float>(0.45 * fs_));
    filterOn_ = fc < static_cast<float>(0.42 * fs_) && fc < 19500.0f;
    if (filterOn_)
    {
        const double wd = std::tan(3.14159265358979323846 * static_cast<double>(fc) / fs_);
        filterG_ = static_cast<float>(wd / (1.0 + wd));
    }
    filterS_[0] = filterS_[1] = 0.0f;

    // Source setup.
    setSample(t.synth == SynthKind::None ? t.sample : nullptr);
    reverse_ = t.reverse;
    if (sample_ != nullptr && sample_->frames > 0)
    {
        const std::int64_t s = std::clamp<std::int64_t>(t.startFrame, 0, sample_->frames - 1);
        const std::int64_t e = (t.endFrame > s && t.endFrame <= sample_->frames) ? t.endFrame : sample_->frames;
        startPos_ = static_cast<double>(s);
        endPos_ = static_cast<double>(e);
        pos_ = reverse_ ? (endPos_ - 1.0) : startPos_;
        const double rateRatio = sample_->sampleRate > 0.0 ? (sample_->sampleRate / fs_) : 1.0;
        const double pitchRatio = std::exp2(static_cast<double>(std::clamp(t.pitchSemitones, -48.0f, 48.0f)) / 12.0);
        step_ = rateRatio * pitchRatio * (reverse_ ? -1.0 : 1.0);
        active_ = true;
    }
    else if (synth_ != SynthKind::None)
    {
        phase_ = 0.0f;
        modPhase_ = 0.0f;
        pitchEnv_ = 1.0f;
        rng_ = 0x5EED1234u ^ static_cast<std::uint32_t>(ageOrder + 1u);
        active_ = true;
    }
    else
    {
        enterIdleSleep();
    }
}

float PoolVoice::nextSynthSample() noexcept
{
    rng_ ^= rng_ << 13;
    rng_ ^= rng_ >> 17;
    rng_ ^= rng_ << 5;
    const float noise = (static_cast<float>(rng_ >> 8) * (1.0f / 16777216.0f)) * 2.0f - 1.0f;
    const float invFs = 1.0f / static_cast<float>(fs_);

    switch (synth_)
    {
    case SynthKind::Kick808:
    case SynthKind::Kick909:
    {
        const float fBase = synth_ == SynthKind::Kick808 ? 48.0f : 56.0f;
        const float fSweep = synth_ == SynthKind::Kick808 ? 140.0f : 220.0f;
        const float f = fBase + fSweep * pitchEnv_;
        pitchEnv_ *= (synth_ == SynthKind::Kick808 ? 0.9965f : 0.9940f);
        phase_ += f * invFs;
        if (phase_ >= 1.0f)
            phase_ -= 1.0f;
        const float body = std::sin(kTwoPi * phase_);
        const float click = synth_ == SynthKind::Kick909 ? noise * pitchEnv_ * pitchEnv_ * 0.25f : 0.0f;
        return body + click;
    }
    case SynthKind::Snare:
    {
        const float f = 185.0f + 90.0f * pitchEnv_;
        pitchEnv_ *= 0.992f;
        phase_ += f * invFs;
        if (phase_ >= 1.0f)
            phase_ -= 1.0f;
        return 0.55f * std::sin(kTwoPi * phase_) * pitchEnv_ + 0.45f * noise;
    }
    case SynthKind::Clap:
    {
        pitchEnv_ *= 0.997f;
        return noise * (0.5f + 0.5f * pitchEnv_);
    }
    case SynthKind::Hat:
    {
        // Metallic sum + noise
        phase_ += 540.0f * invFs;
        if (phase_ >= 1.0f)
            phase_ -= 1.0f;
        modPhase_ += 810.0f * invFs;
        if (modPhase_ >= 1.0f)
            modPhase_ -= 1.0f;
        const float sq = (phase_ < 0.5f ? 0.25f : -0.25f) + (modPhase_ < 0.5f ? 0.25f : -0.25f);
        return 0.35f * sq + 0.65f * noise;
    }
    case SynthKind::FmPerc:
    {
        modPhase_ += 310.0f * invFs;
        if (modPhase_ >= 1.0f)
            modPhase_ -= 1.0f;
        const float mod = std::sin(kTwoPi * modPhase_) * 2.5f * pitchEnv_;
        pitchEnv_ *= 0.995f;
        phase_ += 160.0f * invFs;
        if (phase_ >= 1.0f)
            phase_ -= 1.0f;
        return std::sin(kTwoPi * phase_ + mod);
    }
    case SynthKind::None:
        return 0.0f;
    }
    return 0.0f;
}

bool PoolVoice::render(float* dstL, float* dstR, int frames) noexcept
{
    if (! active_)
        return false; // Idle-Sleep: 0% CPU cost

    float peak = 0.0f;
    for (int i = 0; i < frames; ++i)
    {
        switch (stage_)
        {
        case EnvStage::Idle:
            enterIdleSleep();
            return peak > kIdleSleepLinear;
        case EnvStage::Attack:
            env_ += attackStep_;
            if (env_ >= 1.0f)
            {
                env_ = 1.0f;
                stage_ = holdLeft_ > 0 ? EnvStage::Hold : EnvStage::Release;
            }
            break;
        case EnvStage::Hold:
            if (--holdLeft_ <= 0)
                stage_ = EnvStage::Release;
            break;
        case EnvStage::Release:
            env_ *= releaseCoeff_;
            if (env_ <= kIdleSleepLinear)
            {
                enterIdleSleep();
                return peak > kIdleSleepLinear;
            }
            break;
        case EnvStage::ChokeFade:
            env_ -= chokeStep_;
            if (env_ <= kIdleSleepLinear)
            {
                enterIdleSleep();
                return peak > kIdleSleepLinear;
            }
            break;
        }

        float xl = 0.0f, xr = 0.0f;
        if (synth_ != SynthKind::None)
        {
            const float s = nextSynthSample();
            xl = xr = s;
        }
        else if (sample_ != nullptr)
        {
            if (pos_ < startPos_ || pos_ >= endPos_)
            {
                enterIdleSleep();
                return peak > kIdleSleepLinear;
            }
            const std::int64_t idx = static_cast<std::int64_t>(pos_);
            const float frac = static_cast<float>(pos_ - static_cast<double>(idx));
            const float* c0 = sample_->ch[0];
            const float* c1 = sample_->channels > 1 && sample_->ch[1] != nullptr ? sample_->ch[1] : c0;
            xl = c0[idx] + frac * (c0[idx + 1] - c0[idx]);
            xr = c1[idx] + frac * (c1[idx + 1] - c1[idx]);
            pos_ += step_;
        }

        if (filterOn_)
        {
            const float vl = (xl - filterS_[0]) * filterG_;
            const float yl = vl + filterS_[0];
            filterS_[0] = yl + vl;
            xl = yl;
            const float vr = (xr - filterS_[1]) * filterG_;
            const float yr = vr + filterS_[1];
            filterS_[1] = yr + vr;
            xr = yr;
        }

        const float ol = xl * env_ * gainL_;
        const float or_ = xr * env_ * gainR_;
        dstL[i] += ol;
        dstR[i] += or_;
        const float al = ol < 0.0f ? -ol : ol;
        const float ar = or_ < 0.0f ? -or_ : or_;
        peak = std::max(peak, std::max(al, ar));
    }
    return true;
}

// =============================================================================================== VoicePool48 ====

void VoicePool48::prepare(double sampleRate) noexcept
{
    for (auto& v : voices_)
        v.prepare(sampleRate);
    nextAge_ = 1;
    steals_ = 0;
    idleSleeps_ = 0;
}

void VoicePool48::reset() noexcept
{
    for (auto& v : voices_)
        v.killImmediate();
}

void VoicePool48::chokeGroup(std::uint8_t group) noexcept
{
    if (group == 0)
        return;
    for (auto& v : voices_)
        if (v.active() && v.chokeGroup() == group)
            v.choke();
}

void VoicePool48::chokeCell(std::uint8_t cell) noexcept
{
    for (auto& v : voices_)
        if (v.active() && v.cell() == cell)
            v.choke();
}

int VoicePool48::trigger(const VoiceTrigger& t) noexcept
{
    if (t.chokeGroup != 0)
        chokeGroup(t.chokeGroup);

    // 1. Prefer an Idle-Sleeping voice (0 steal).
    for (int i = 0; i < kPoolVoices; ++i)
    {
        if (! voices_[static_cast<std::size_t>(i)].active())
        {
            voices_[static_cast<std::size_t>(i)].trigger(t, nextAge_++);
            return i;
        }
    }

    // 2. Smart voice stealing (INV-LTG-09): steal highest priority enum value (CymbalTail > Perc > SnareBass),
    //    protecting KickSub unless incoming trigger is also KickSub and no lower-priority voices exist.
    int victim = -1;
    for (int i = 0; i < kPoolVoices; ++i)
    {
        const auto& v = voices_[static_cast<std::size_t>(i)];
        if (v.priority() == VoicePriority::KickSub && t.priority != VoicePriority::KickSub)
            continue; // Protect Kick/Sub from lower-priority percussion/cymbals
        if (victim < 0)
        {
            victim = i;
            continue;
        }
        const auto& cur = voices_[static_cast<std::size_t>(victim)];
        const int vPrio = static_cast<int>(v.priority());
        const int cPrio = static_cast<int>(cur.priority());
        if (vPrio > cPrio || (vPrio == cPrio && v.envelopeLevel() < cur.envelopeLevel()) ||
            (vPrio == cPrio && v.envelopeLevel() == cur.envelopeLevel() && v.ageOrder() < cur.ageOrder()))
            victim = i;
    }

    if (victim < 0)
        return -1;

    ++steals_;
    voices_[static_cast<std::size_t>(victim)].trigger(t, nextAge_++);
    return victim;
}

bool VoicePool48::renderVoice(int index, float* dstL, float* dstR, int frames) noexcept
{
    if (index < 0 || index >= kPoolVoices)
        return false;
    auto& v = voices_[static_cast<std::size_t>(index)];
    const bool wasActive = v.active();
    const bool rendered = v.render(dstL, dstR, frames);
    if (wasActive && ! v.active())
        ++idleSleeps_;
    return rendered;
}

int VoicePool48::activeCount() const noexcept
{
    int n = 0;
    for (const auto& v : voices_)
        if (v.active())
            ++n;
    return n;
}
} // namespace engine::rack
