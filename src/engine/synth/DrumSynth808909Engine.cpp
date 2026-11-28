#include "engine/synth/DrumSynth808909Engine.h"

#include <algorithm>
#include <cmath>

namespace engine::synth
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kIdleThreshold = 1.0e-5f;
} // namespace

float DrumSynth808909Engine::fastTanh(float x) noexcept
{
    if (x < -3.0f)
        return -1.0f;
    if (x > 3.0f)
        return 1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

float DrumSynth808909Engine::nextNoise(std::uint32_t& state) noexcept
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(static_cast<std::int32_t>(state)) * 4.65661287e-10f;
}

void DrumSynth808909Engine::prepare(double sampleRate) noexcept
{
    sampleRate_ = (sampleRate > 8000.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
    invSampleRate_ = static_cast<float>(1.0 / sampleRate_);
    reset();
}

void DrumSynth808909Engine::reset() noexcept
{
    for (std::size_t i = 0; i < voices_.size(); ++i)
    {
        voices_[i] = DrumVoice{};
        voices_[i].rng = 0x2468ACE1u + static_cast<std::uint32_t>(i * 65537u);
    }
    ageCounter_ = 0;
}

void DrumSynth808909Engine::setParams(const DrumSynthParams& params) noexcept
{
    params_.kickTone = clamp01(params.kickTone);
    params_.kickDecay = clamp01(params.kickDecay);
    params_.snareTone = clamp01(params.snareTone);
    params_.snareDecay = clamp01(params.snareDecay);
    params_.hatDecay = clamp01(params.hatDecay);
    params_.drive = clamp01(params.drive);
    params_.level = clamp01(params.level);
}

void DrumSynth808909Engine::setParam(int index, float value) noexcept
{
    DrumSynthParams next = params_;
    switch (index)
    {
    case 0:
        next.kickTone = value;
        break;
    case 1:
        next.kickDecay = value;
        break;
    case 2:
        next.snareTone = value;
        break;
    case 3:
        next.snareDecay = value;
        break;
    case 4:
        next.hatDecay = value;
        break;
    case 5:
        next.drive = value;
        break;
    case 6:
        next.level = value;
        break;
    default:
        return;
    }
    setParams(next);
}

int DrumSynth808909Engine::allocateVoice() noexcept
{
    for (int i = 0; i < kMaxVoices; ++i)
    {
        if (! voices_[static_cast<std::size_t>(i)].busy)
            return i;
    }
    int oldest = 0;
    std::uint32_t minAge = voices_[0].age;
    for (int i = 1; i < kMaxVoices; ++i)
    {
        if (voices_[static_cast<std::size_t>(i)].age < minAge)
        {
            oldest = i;
            minAge = voices_[static_cast<std::size_t>(i)].age;
        }
    }
    return oldest;
}

void DrumSynth808909Engine::chokeVoices(std::uint8_t group) noexcept
{
    if (group == 0)
        return;
    for (auto& v : voices_)
    {
        if (v.busy && v.chokeGroup == group)
            v.decayScale = std::min(v.decayScale, 0.04f); // fast 3-5 ms choke fade
    }
}

void DrumSynth808909Engine::triggerModel(DrumModel model, float velocity, float pitchSemitones, float decayScale,
                                         int frameOffset, std::uint8_t chokeGroup) noexcept
{
    if (chokeGroup != 0)
        chokeVoices(chokeGroup);

    const int idx = allocateVoice();
    auto& v = voices_[static_cast<std::size_t>(idx)];
    const std::uint32_t savedRng = v.rng;
    v = DrumVoice{};
    v.rng = savedRng;
    v.busy = true;
    v.model = model;
    v.pendingStart = frameOffset > 0 ? frameOffset : 0;
    v.chokeGroup = chokeGroup;
    v.age = ++ageCounter_;
    v.velocity = clamp01(velocity);
    v.pitchScale = std::exp2(std::clamp(pitchSemitones, -24.0f, 24.0f) * (1.0f / 12.0f));
    v.decayScale = std::clamp(decayScale, 0.05f, 4.0f);
    v.ampEnv = 1.0f;
    v.pitchEnv = 1.0f;
    v.noiseEnv = 1.0f;
}

void DrumSynth808909Engine::noteOn(int frameOffset, int midiNote, float velocity) noexcept
{
    DrumModel model = DrumModel::PercFm;
    float pitchSt = 0.0f;
    float decay = 1.0f;
    std::uint8_t choke = 0;

    switch (midiNote)
    {
    case 35:
    case 36:
        model = DrumModel::Kick808909;
        pitchSt = (midiNote == 35) ? -2.0f : 0.0f;
        break;
    case 37:
        model = DrumModel::Rim;
        break;
    case 38:
    case 40:
        model = DrumModel::Snare;
        pitchSt = (midiNote == 40) ? 2.0f : 0.0f;
        break;
    case 39:
        model = DrumModel::Clap;
        break;
    case 41:
    case 43:
    case 45:
    case 47:
    case 48:
    case 50:
        model = DrumModel::Tom;
        pitchSt = static_cast<float>(midiNote - 45) * 1.5f;
        break;
    case 42:
    case 44:
        model = DrumModel::Hat;
        decay = (midiNote == 42) ? 0.35f : 0.50f;
        choke = 1;
        break;
    case 46:
        model = DrumModel::Hat;
        decay = 1.85f;
        choke = 1;
        break;
    default:
        model = DrumModel::PercFm;
        pitchSt = static_cast<float>(midiNote - 60);
        break;
    }
    triggerModel(model, velocity, pitchSt, decay, frameOffset, choke);
    for (auto& v : voices_)
    {
        if (v.busy && v.age == ageCounter_)
        {
            v.midiNote = midiNote;
            break;
        }
    }
}

void DrumSynth808909Engine::noteOff(int, int) noexcept
{
    // Percussive one-shot voices follow natural decay / choke groups.
}

void DrumSynth808909Engine::allNotesOff(int) noexcept
{
    for (auto& v : voices_)
    {
        v.busy = false;
        v.ampEnv = 0.0f;
    }
}

bool DrumSynth808909Engine::active() const noexcept
{
    for (const auto& v : voices_)
        if (v.busy)
            return true;
    return false;
}

int DrumSynth808909Engine::activeVoiceCount() const noexcept
{
    int count = 0;
    for (const auto& v : voices_)
        if (v.busy)
            ++count;
    return count;
}

float DrumSynth808909Engine::renderVoiceSample(DrumVoice& v) noexcept
{
    v.timeSec += invSampleRate_;
    float out = 0.0f;

    switch (v.model)
    {
    case DrumModel::Kick808909:
    {
        const float baseHz = (46.0f + params_.kickTone * 10.0f) * v.pitchScale;
        const float sweepHz = (140.0f + params_.kickTone * 140.0f) * v.pitchScale;
        const float freq = baseHz + sweepHz * v.pitchEnv;
        v.phase += freq * invSampleRate_;
        if (v.phase >= 1.0f)
            v.phase -= 1.0f;

        const float body = std::sin(kTwoPi * v.phase);
        const float click =
            (v.timeSec < 0.0025f) ? (1.0f - v.timeSec * 400.0f) * (0.25f + 0.65f * params_.kickTone) : 0.0f;
        const float subGain = 1.0f + 0.45f * params_.kickTone;
        out = fastTanh((body * subGain + click) * v.ampEnv);

        const float decSec = (0.14f + params_.kickDecay * 0.68f) * v.decayScale;
        v.ampEnv *= std::exp(-invSampleRate_ / decSec);
        v.pitchEnv *= std::exp(-invSampleRate_ / (0.012f + (1.0f - params_.kickTone) * 0.022f));
        break;
    }
    case DrumModel::Snare:
    {
        const float f1 = 185.0f * v.pitchScale;
        const float f2 = 330.0f * v.pitchScale;
        v.phase += (f1 * (1.0f + 0.5f * v.pitchEnv)) * invSampleRate_;
        if (v.phase >= 1.0f)
            v.phase -= 1.0f;
        v.phase2 += f2 * invSampleRate_;
        if (v.phase2 >= 1.0f)
            v.phase2 -= 1.0f;

        const float body = (std::sin(kTwoPi * v.phase) + 0.55f * std::sin(kTwoPi * v.phase2)) * v.ampEnv;
        const float rawNoise = nextNoise(v.rng);
        const float hpNoise = rawNoise - v.hpPrev + 0.88f * v.hpState;
        v.hpPrev = rawNoise;
        v.hpState = flushDenormal(hpNoise);

        const float wires = hpNoise * v.noiseEnv;
        out = body * (1.0f - 0.5f * params_.snareTone) + wires * (0.45f + 0.55f * params_.snareTone);

        const float decSec = (0.07f + params_.snareDecay * 0.25f) * v.decayScale;
        v.ampEnv *= std::exp(-invSampleRate_ / (decSec * 0.55f));
        v.noiseEnv *= std::exp(-invSampleRate_ / decSec);
        v.pitchEnv *= std::exp(-invSampleRate_ / 0.010f);
        break;
    }
    case DrumModel::Clap:
    {
        const float rawNoise = nextNoise(v.rng);
        // Simple 1.2 kHz bandpass via TPT SVF
        const float g = 0.09f * v.pitchScale;
        const float k = 0.85f;
        const float a1 = 1.0f / (1.0f + g * (g + k));
        const float a2 = g * a1;
        const float v3 = rawNoise - v.bpIc2;
        const float v1 = a1 * v.bpIc1 + a2 * v3;
        const float v2 = v.bpIc2 + a2 * v.bpIc1 + g * a2 * v3;
        v.bpIc1 = flushDenormal(2.0f * v1 - v.bpIc1);
        v.bpIc2 = flushDenormal(2.0f * v2 - v.bpIc2);

        // 4 rapid bursts at 0, 10, 20, 30 ms followed by tail
        float burst = 0.0f;
        if (v.timeSec < 0.036f)
        {
            const float slot = v.timeSec * 100.0f; // 10 ms per unit
            const float frac = slot - std::floor(slot);
            burst = std::exp(-frac * 6.5f);
        }
        const float env = std::max(burst, v.ampEnv * 0.55f);
        out = v1 * env * 1.8f;
        v.ampEnv *= std::exp(-invSampleRate_ / ((0.11f + params_.snareDecay * 0.18f) * v.decayScale));
        break;
    }
    case DrumModel::Rim:
    {
        const float f1 = 490.0f * v.pitchScale;
        const float f2 = 1660.0f * v.pitchScale;
        v.phase += f1 * invSampleRate_;
        if (v.phase >= 1.0f)
            v.phase -= 1.0f;
        v.phase2 += f2 * invSampleRate_;
        if (v.phase2 >= 1.0f)
            v.phase2 -= 1.0f;
        const float tri = 1.0f - 4.0f * std::fabs(v.phase - 0.5f);
        const float click = std::sin(kTwoPi * v.phase2);
        out = (tri * 0.65f + click * 0.55f) * v.ampEnv;
        v.ampEnv *= std::exp(-invSampleRate_ / (0.016f * v.decayScale));
        break;
    }
    case DrumModel::Tom:
    {
        const float baseHz = 110.0f * v.pitchScale;
        const float freq = baseHz * (1.0f + 0.75f * v.pitchEnv);
        v.phase += freq * invSampleRate_;
        if (v.phase >= 1.0f)
            v.phase -= 1.0f;
        out = std::sin(kTwoPi * v.phase) * v.ampEnv;
        v.ampEnv *= std::exp(-invSampleRate_ / ((0.16f + params_.kickDecay * 0.25f) * v.decayScale));
        v.pitchEnv *= std::exp(-invSampleRate_ / 0.025f);
        break;
    }
    case DrumModel::Hat:
    {
        // Classic 6-oscillator inharmonic metallic bank
        static constexpr float kHatFreqs[6] = {205.3f, 304.4f, 369.6f, 522.7f, 540.0f, 800.0f};
        float sum = 0.0f;
        for (int k = 0; k < 6; ++k)
        {
            v.hatPhases[k] += (kHatFreqs[k] * v.pitchScale) * invSampleRate_;
            if (v.hatPhases[k] >= 1.0f)
                v.hatPhases[k] -= 1.0f;
            sum += (v.hatPhases[k] < 0.5f) ? 1.0f : -1.0f;
        }
        const float metallic = sum * (1.0f / 6.0f) + 0.20f * nextNoise(v.rng);
        const float hp = metallic - v.hpPrev + 0.65f * v.hpState;
        v.hpPrev = metallic;
        v.hpState = flushDenormal(hp);
        out = hp * v.ampEnv * 0.75f;
        const float decSec = (0.032f + params_.hatDecay * 0.22f) * v.decayScale;
        v.ampEnv *= std::exp(-invSampleRate_ / decSec);
        break;
    }
    case DrumModel::PercFm:
    default:
    {
        const float carHz = 320.0f * v.pitchScale;
        const float modHz = carHz * 1.4142f;
        v.phase2 += modHz * invSampleRate_;
        if (v.phase2 >= 1.0f)
            v.phase2 -= 1.0f;
        v.phase += carHz * invSampleRate_;
        if (v.phase >= 1.0f)
            v.phase -= 1.0f;
        const float mod = std::sin(kTwoPi * v.phase2) * (2.2f * v.pitchEnv);
        out = std::sin(kTwoPi * v.phase + mod) * v.ampEnv;
        v.ampEnv *= std::exp(-invSampleRate_ / (0.11f * v.decayScale));
        v.pitchEnv *= std::exp(-invSampleRate_ / 0.030f);
        break;
    }
    }

    const float driveGain = 1.0f + params_.drive * 2.5f;
    const float shaped = params_.drive > 0.01f ? fastTanh(out * driveGain) : out;
    const float finalSample = shaped * v.velocity * params_.level * 0.80f;
    if (v.ampEnv < kIdleThreshold && v.noiseEnv < kIdleThreshold && v.timeSec > 0.040f)
        v.busy = false;
    return flushDenormal(finalSample);
}

bool DrumSynth808909Engine::process(float* outL, float* outR, int frames) noexcept
{
    if (outL == nullptr || outR == nullptr || frames <= 0 || ! active())
        return false;

    std::fill(outL, outL + frames, 0.0f);
    std::fill(outR, outR + frames, 0.0f);

    for (auto& v : voices_)
    {
        if (! v.busy)
            continue;
        const int start = v.pendingStart > 0 ? v.pendingStart : 0;
        for (int i = start; i < frames; ++i)
        {
            if (! v.busy)
                break;
            const float s = renderVoiceSample(v);
            outL[i] += s;
            outR[i] += s;
        }
        v.pendingStart = v.pendingStart >= frames ? (v.pendingStart - frames) : 0;
    }
    return true;
}

namespace detail
{
DrumSynth808909Engine* createDrumSynth(double sampleRate)
{
    auto* engine = new DrumSynth808909Engine(); // rt-ok: message-thread PluginAudioNode factory
    engine->prepare(sampleRate);
    return engine;
}

void destroyDrumSynth(DrumSynth808909Engine* engine) noexcept
{
    delete engine; // rt-ok: message-thread PluginAudioNode destruction
}

void resetDrumSynth(DrumSynth808909Engine* engine) noexcept
{
    if (engine != nullptr)
        engine->reset();
}

void drumSynthNoteOn(DrumSynth808909Engine* engine, int frame, int note, float velocity) noexcept
{
    if (engine != nullptr)
        engine->noteOn(frame, note, velocity);
}

void drumSynthNoteOff(DrumSynth808909Engine* engine, int frame, int note) noexcept
{
    if (engine != nullptr)
        engine->noteOff(frame, note);
}

void drumSynthAllNotesOff(DrumSynth808909Engine* engine, int frame) noexcept
{
    if (engine != nullptr)
        engine->allNotesOff(frame);
}

void drumSynthSetParam(DrumSynth808909Engine* engine, int index, float value) noexcept
{
    if (engine != nullptr)
        engine->setParam(index, value);
}

bool drumSynthProcess(DrumSynth808909Engine* engine, double, int frames, float* outL, float* outR) noexcept
{
    return engine != nullptr ? engine->process(outL, outR, frames) : false;
}

bool drumSynthActive(const DrumSynth808909Engine* engine) noexcept
{
    return engine != nullptr ? engine->active() : false;
}
} // namespace detail
} // namespace engine::synth
