#include "engine/synth/Acid303Engine.h"

#include <cmath>
#include <cstring>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace engine::synth
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kIdleThreshold = 1.0e-5f;

float midiToHz(int note) noexcept
{
    const float clamped = note < 0 ? 0.0f : (note > 127 ? 127.0f : static_cast<float>(note));
    return 440.0f * std::exp2((clamped - 69.0f) * (1.0f / 12.0f));
}
} // namespace

float Acid303Engine::fastTanh(float x) noexcept
{
    if (x < -3.0f)
        return -1.0f;
    if (x > 3.0f)
        return 1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

float Acid303Engine::polyBlep(float t, float dt) noexcept
{
    if (dt <= 0.0f)
        return 0.0f;
    if (t < dt)
    {
        const float n = t / dt;
        return n + n - n * n - 1.0f;
    }
    if (t > 1.0f - dt)
    {
        const float n = (t - 1.0f) / dt;
        return n * n + n + n + 1.0f;
    }
    return 0.0f;
}

void Acid303Engine::prepare(double sampleRate) noexcept
{
    sampleRate_ = (sampleRate > 8000.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
    invSampleRate_ = static_cast<float>(1.0 / sampleRate_);
    setParams(params_);
    reset();
}

void Acid303Engine::reset() noexcept
{
    phase_ = 0.0f;
    currentFreq_ = 110.0f;
    targetFreq_ = 110.0f;
    slideActive_ = false;
    currentNote_ = -1;
    pendingNote_ = -1;
    pendingNoteOffset_ = -1;
    pendingOffOffset_ = -1;
    pendingOffNote_ = -1;
    pendingAllOffOffset_ = -1;
    gate_ = false;
    noteAccent_ = 0.0f;
    ampEnv_ = 0.0f;
    filterEnv_ = 0.0f;
    accentEnv_ = 0.0f;
    accentSweep_ = 0.0f;
    s1_ = s2_ = s3_ = s4_ = 0.0f;
    dcX1_ = dcY1_ = 0.0f;
}

void Acid303Engine::setParams(const Acid303Params& params) noexcept
{
    params_.waveform = params.waveform != 0 ? 1 : 0;
    params_.cutoff = clamp01(params.cutoff);
    params_.resonance = clamp01(params.resonance);
    params_.envMod = clamp01(params.envMod);
    params_.decay = clamp01(params.decay);
    params_.accent = clamp01(params.accent);
    params_.slideTime = params.slideTime < 0.005f ? 0.005f : (params.slideTime > 0.250f ? 0.250f : params.slideTime);
    params_.overdrive = clamp01(params.overdrive);
    params_.level = clamp01(params.level);
    slideCoeff_ = 1.0f - std::exp(-invSampleRate_ / params_.slideTime);
}

void Acid303Engine::setParam(int index, float value) noexcept
{
    Acid303Params next = params_;
    switch (index)
    {
    case 0:
        next.waveform = value >= 0.5f ? 1 : 0;
        break;
    case 1:
        next.cutoff = value;
        break;
    case 2:
        next.resonance = value;
        break;
    case 3:
        next.envMod = value;
        break;
    case 4:
        next.decay = value;
        break;
    case 5:
        next.accent = value;
        break;
    case 6:
        next.slideTime = 0.005f + clamp01(value) * 0.245f;
        break;
    case 7:
        next.overdrive = value;
        break;
    case 8:
        next.level = value;
        break;
    default:
        return;
    }
    setParams(next);
}

void Acid303Engine::triggerNote(int midiNote, float velocity, bool slide) noexcept
{
    const float hz = midiToHz(midiNote);
    const bool legato = gate_ && currentNote_ >= 0;
    targetFreq_ = hz;
    if (! slide && ! legato)
        currentFreq_ = hz;
    slideActive_ = slide || legato;
    currentNote_ = midiNote;

    const float vel = clamp01(velocity);
    noteAccent_ = (vel >= 0.78f) ? params_.accent * (0.5f + 0.5f * vel) : 0.0f;

    if (! legato)
    {
        gate_ = true;
        filterEnv_ = 1.0f;
        accentEnv_ = noteAccent_;
        if (noteAccent_ > 0.01f)
            accentSweep_ = std::min(1.0f, accentSweep_ + noteAccent_ * 0.85f);
    }
    else
    {
        gate_ = true;
        if (noteAccent_ > 0.01f)
            accentEnv_ = std::max(accentEnv_, noteAccent_);
    }
}

void Acid303Engine::noteOn(int frameOffset, int midiNote, float velocity, bool slide) noexcept
{
    if (frameOffset <= 0)
    {
        triggerNote(midiNote, velocity, slide);
        return;
    }
    pendingNoteOffset_ = frameOffset;
    pendingNote_ = midiNote;
    pendingVelocity_ = velocity;
    pendingSlide_ = slide;
}

void Acid303Engine::noteOff(int frameOffset, int midiNote) noexcept
{
    if (frameOffset <= 0)
    {
        if (currentNote_ == midiNote || midiNote < 0)
        {
            gate_ = false;
            currentNote_ = -1;
        }
        return;
    }
    pendingOffOffset_ = frameOffset;
    pendingOffNote_ = midiNote;
}

void Acid303Engine::allNotesOff(int frameOffset) noexcept
{
    if (frameOffset <= 0)
    {
        gate_ = false;
        currentNote_ = -1;
        pendingNoteOffset_ = -1;
        pendingOffOffset_ = -1;
        return;
    }
    pendingAllOffOffset_ = frameOffset;
}

bool Acid303Engine::active() const noexcept
{
    return gate_ || pendingNoteOffset_ >= 0 || ampEnv_ > kIdleThreshold || std::fabs(s4_) > kIdleThreshold;
}

float Acid303Engine::renderSample() noexcept
{
    // Exponential frequency glide on slide
    if (slideActive_)
        currentFreq_ += (targetFreq_ - currentFreq_) * slideCoeff_;
    else
        currentFreq_ = targetFreq_;

    const float dt = std::min(0.45f, currentFreq_ * invSampleRate_);
    phase_ += dt;
    if (phase_ >= 1.0f)
        phase_ -= 1.0f;

    // Band-limited oscillator (PolyBLEP)
    float osc = 0.0f;
    if (params_.waveform == 0)
    {
        osc = 2.0f * phase_ - 1.0f;
        osc -= polyBlep(phase_, dt);
    }
    else
    {
        const float pw = 0.5f;
        osc = (phase_ < pw) ? 1.0f : -1.0f;
        osc += polyBlep(phase_, dt);
        float shifted = phase_ - pw;
        if (shifted < 0.0f)
            shifted += 1.0f;
        osc -= polyBlep(shifted, dt);
    }

    // Envelopes
    const float ampAttack = 1.0f - std::exp(-invSampleRate_ / 0.0015f);
    const float ampRelease = 1.0f - std::exp(-invSampleRate_ / 0.012f);
    const float ampTarget = gate_ ? (1.0f + 0.45f * accentEnv_) : 0.0f;
    ampEnv_ += (ampTarget - ampEnv_) * (gate_ ? ampAttack : ampRelease);

    const float decaySec = 0.040f * std::exp2(params_.decay * 5.78f); // ~40 ms .. 2.2 s
    const float effectiveDecay = noteAccent_ > 0.01f ? std::min(decaySec, 0.22f) : decaySec;
    const float filterDecayCoeff = std::exp(-invSampleRate_ / effectiveDecay);
    filterEnv_ *= filterDecayCoeff;
    accentEnv_ *= std::exp(-invSampleRate_ / 0.140f);
    accentSweep_ *= std::exp(-invSampleRate_ / 0.240f);

    // Cutoff mapping (logarithmic) + envelope modulation + accent sweep
    const float baseHz = 25.0f * std::exp2(params_.cutoff * 9.3f); // 25 Hz .. 15.8 kHz
    const float envOctaves = (params_.envMod * 4.5f + accentSweep_ * 2.2f) * filterEnv_;
    float fc = baseHz * std::exp2(envOctaves);
    const float maxFc = static_cast<float>(sampleRate_) * 0.44f;
    if (fc < 20.0f)
        fc = 20.0f;
    if (fc > maxFc)
        fc = maxFc;

    // 4-pole ZDF diode-ladder approximation (TPT topology with nonlinear diode feedback)
    const float g = std::tan(kPi * fc * invSampleRate_);
    const float G = g / (1.0f + g);
    const float G2 = G * G;
    const float G3 = G2 * G;
    const float G4 = G2 * G2;

    // Diode ladder feedback coefficient: self-oscillates around k ~ 16..17 in diode ladder;
    // scaled safely to avoid blow-up and boosted gently on accent.
    const float resBoost = std::min(1.0f, params_.resonance + accentEnv_ * 0.20f);
    const float k = 15.6f * resBoost * resBoost;

    const float S = G3 * s1_ + G2 * s2_ + G * s3_ + s4_;
    const float denom = 1.0f + k * G4;
    const float u = fastTanh((osc - k * S) / denom);

    const float v1 = (u - s1_) * G;
    const float y1 = v1 + s1_;
    s1_ = flushDenormal(y1 + v1);

    const float v2 = (fastTanh(y1) - s2_) * G;
    const float y2 = v2 + s2_;
    s2_ = flushDenormal(y2 + v2);

    const float v3 = (y2 - s3_) * G;
    const float y3 = v3 + s3_;
    s3_ = flushDenormal(y3 + v3);

    const float v4 = (y3 - s4_) * G;
    const float y4 = v4 + s4_;
    s4_ = flushDenormal(y4 + v4);

    // DC blocker (~15 Hz)
    const float hp = y4 - dcX1_ + 0.9978f * dcY1_;
    dcX1_ = y4;
    dcY1_ = flushDenormal(hp);

    // Overdrive + VCA
    const float driveGain = 1.0f + params_.overdrive * 6.0f;
    const float driven = fastTanh(hp * driveGain + 0.05f * params_.overdrive * hp * hp);
    const float out = driven * ampEnv_ * params_.level * 0.65f;
    return flushDenormal(out);
}

bool Acid303Engine::process(float* outL, float* outR, int frames) noexcept
{
    if (outL == nullptr || outR == nullptr || frames <= 0)
        return false;

    if (! active())
    {
        pendingNoteOffset_ = -1;
        pendingOffOffset_ = -1;
        pendingAllOffOffset_ = -1;
        return false;
    }

    for (int i = 0; i < frames; ++i)
    {
        if (pendingAllOffOffset_ == i)
        {
            gate_ = false;
            currentNote_ = -1;
            pendingAllOffOffset_ = -1;
        }
        if (pendingOffOffset_ == i)
        {
            if (currentNote_ == pendingOffNote_ || pendingOffNote_ < 0)
            {
                gate_ = false;
                currentNote_ = -1;
            }
            pendingOffOffset_ = -1;
        }
        if (pendingNoteOffset_ == i)
        {
            triggerNote(pendingNote_, pendingVelocity_, pendingSlide_);
            pendingNoteOffset_ = -1;
        }
        const float sample = renderSample();
        outL[i] = sample;
        outR[i] = sample;
    }

    if (pendingAllOffOffset_ >= frames)
        pendingAllOffOffset_ -= frames;
    if (pendingOffOffset_ >= frames)
        pendingOffOffset_ -= frames;
    if (pendingNoteOffset_ >= frames)
        pendingNoteOffset_ -= frames;

    ampEnv_ = flushDenormal(ampEnv_);
    filterEnv_ = flushDenormal(filterEnv_);
    accentEnv_ = flushDenormal(accentEnv_);
    accentSweep_ = flushDenormal(accentSweep_);
    return true;
}

namespace detail
{
Acid303Engine* createAcid303(double sampleRate)
{
    auto* engine = new Acid303Engine(); // rt-ok: message-thread PluginAudioNode factory
    engine->prepare(sampleRate);
    return engine;
}

void destroyAcid303(Acid303Engine* engine) noexcept
{
    delete engine; // rt-ok: message-thread PluginAudioNode destruction
}

void resetAcid303(Acid303Engine* engine) noexcept
{
    if (engine != nullptr)
        engine->reset();
}

void acid303NoteOn(Acid303Engine* engine, int frame, int note, float velocity) noexcept
{
    if (engine != nullptr)
        engine->noteOn(frame, note, velocity, false);
}

void acid303NoteOff(Acid303Engine* engine, int frame, int note) noexcept
{
    if (engine != nullptr)
        engine->noteOff(frame, note);
}

void acid303AllNotesOff(Acid303Engine* engine, int frame) noexcept
{
    if (engine != nullptr)
        engine->allNotesOff(frame);
}

void acid303SetParam(Acid303Engine* engine, int index, float value) noexcept
{
    if (engine != nullptr)
        engine->setParam(index, value);
}

bool acid303Process(Acid303Engine* engine, double, int frames, float* outL, float* outR) noexcept
{
    return engine != nullptr ? engine->process(outL, outR, frames) : false;
}

bool acid303Active(const Acid303Engine* engine) noexcept
{
    return engine != nullptr ? engine->active() : false;
}
} // namespace detail
} // namespace engine::synth
