#include "engine/synth/MacroOscEngine.h"

#include <algorithm>
#include <cmath>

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

float MacroOscEngine::fastTanh(float x) noexcept
{
    if (x < -3.0f)
        return -1.0f;
    if (x > 3.0f)
        return 1.0f;
    const float x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

float MacroOscEngine::polyBlep(float t, float dt) noexcept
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

float MacroOscEngine::nextNoise(std::uint32_t& state) noexcept
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<float>(static_cast<std::int32_t>(state)) * 4.65661287e-10f;
}

void MacroOscEngine::prepare(double sampleRate) noexcept
{
    sampleRate_ = (sampleRate > 8000.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
    invSampleRate_ = static_cast<float>(1.0 / sampleRate_);
    reset();
}

void MacroOscEngine::reset() noexcept
{
    for (std::size_t i = 0; i < voices_.size(); ++i)
    {
        voices_[i] = Voice{};
        voices_[i].rng = 0x13579BDFu + static_cast<std::uint32_t>(i * 7919u);
    }
    ageCounter_ = 0;
}

void MacroOscEngine::setParams(const MacroOscParams& params) noexcept
{
    const auto m = static_cast<std::uint8_t>(params.engineModel);
    params_.engineModel =
        m < static_cast<std::uint8_t>(MacroOscModel::Count) ? params.engineModel : MacroOscModel::VaDetune;
    params_.harmonics = clamp01(params.harmonics);
    params_.timbre = clamp01(params.timbre);
    params_.morph = clamp01(params.morph);
    params_.cutoff = clamp01(params.cutoff);
    params_.resonance = clamp01(params.resonance);
    params_.attack = clamp01(params.attack);
    params_.decay = clamp01(params.decay);
    params_.level = clamp01(params.level);
}

void MacroOscEngine::setParam(int index, float value) noexcept
{
    MacroOscParams next = params_;
    switch (index)
    {
    case 0:
    {
        const int m = static_cast<int>(clamp01(value) * 4.99f);
        next.engineModel = static_cast<MacroOscModel>(m);
        break;
    }
    case 1:
        next.harmonics = value;
        break;
    case 2:
        next.timbre = value;
        break;
    case 3:
        next.morph = value;
        break;
    case 4:
        next.cutoff = value;
        break;
    case 5:
        next.resonance = value;
        break;
    case 6:
        next.attack = value;
        break;
    case 7:
        next.decay = value;
        break;
    case 8:
        next.level = value;
        break;
    default:
        return;
    }
    setParams(next);
}

int MacroOscEngine::allocateVoice(int midiNote) noexcept
{
    for (int i = 0; i < kMaxVoices; ++i)
    {
        if (voices_[static_cast<std::size_t>(i)].busy && voices_[static_cast<std::size_t>(i)].note == midiNote)
            return i;
    }
    for (int i = 0; i < kMaxVoices; ++i)
    {
        if (! voices_[static_cast<std::size_t>(i)].busy)
            return i;
    }
    int oldest = 0;
    std::uint32_t minAge = voices_[0].age;
    for (int i = 1; i < kMaxVoices; ++i)
    {
        const auto& v = voices_[static_cast<std::size_t>(i)];
        if (! v.gate || v.age < minAge)
        {
            oldest = i;
            minAge = v.age;
            if (! v.gate)
                break;
        }
    }
    return oldest;
}

void MacroOscEngine::noteOn(int frameOffset, int midiNote, float velocity) noexcept
{
    const int idx = allocateVoice(midiNote);
    auto& v = voices_[static_cast<std::size_t>(idx)];
    v.busy = true;
    v.gate = true;
    v.note = midiNote;
    v.pendingStart = frameOffset > 0 ? frameOffset : 0;
    v.velocity = clamp01(velocity);
    v.age = ++ageCounter_;
    v.grainEnv = 1.0f;
    v.grainCounter = 0.0f;
    if (v.env <= kIdleThreshold)
    {
        v.phase[0] = v.phase[1] = v.phase[2] = v.phase[3] = 0.0f;
        v.modPhase = 0.0f;
        v.modPrev = 0.0f;
        v.svfIc1 = v.svfIc2 = 0.0f;
    }
}

void MacroOscEngine::noteOff(int, int midiNote) noexcept
{
    for (auto& v : voices_)
    {
        if (v.busy && v.note == midiNote)
            v.gate = false;
    }
}

void MacroOscEngine::allNotesOff(int) noexcept
{
    for (auto& v : voices_)
    {
        v.gate = false;
        v.pendingStart = -1;
    }
}

bool MacroOscEngine::active() const noexcept
{
    for (const auto& v : voices_)
        if (v.busy)
            return true;
    return false;
}

int MacroOscEngine::activeVoiceCount() const noexcept
{
    int count = 0;
    for (const auto& v : voices_)
        if (v.busy)
            ++count;
    return count;
}

float MacroOscEngine::renderVoiceSample(Voice& v) noexcept
{
    const float baseHz = midiToHz(v.note);
    const float dt = std::min(0.45f, baseHz * invSampleRate_);
    float raw = 0.0f;

    switch (params_.engineModel)
    {
    case MacroOscModel::VaDetune:
    {
        const float detuneRatio = 1.0f + 0.035f * params_.harmonics * params_.harmonics;
        const float dt1 = dt;
        const float dt2 = std::min(0.45f, dt * detuneRatio);
        const float dtSub = dt * 0.5f;
        v.phase[0] += dt1;
        if (v.phase[0] >= 1.0f)
            v.phase[0] -= 1.0f;
        v.phase[1] += dt2;
        if (v.phase[1] >= 1.0f)
            v.phase[1] -= 1.0f;
        v.phase[2] += dtSub;
        if (v.phase[2] >= 1.0f)
            v.phase[2] -= 1.0f;

        const float pw = 0.12f + 0.38f * params_.timbre;
        auto pulse = [&](float ph, float step) noexcept
        {
            float s = (ph < pw) ? 1.0f : -1.0f;
            s += polyBlep(ph, step);
            float sp = ph - pw;
            if (sp < 0.0f)
                sp += 1.0f;
            s -= polyBlep(sp, step);
            return s;
        };
        float saw1 = 2.0f * v.phase[0] - 1.0f - polyBlep(v.phase[0], dt1);
        float saw2 = 2.0f * v.phase[1] - 1.0f - polyBlep(v.phase[1], dt2);
        const float p1 = pulse(v.phase[0], dt1);
        const float p2 = pulse(v.phase[1], dt2);
        const float mix1 = saw1 * (1.0f - params_.timbre) + p1 * params_.timbre;
        const float mix2 = saw2 * (1.0f - params_.timbre) + p2 * params_.timbre;
        const float sub = (v.phase[2] < 0.5f ? 1.0f : -1.0f) * params_.morph * 0.5f;
        raw = 0.45f * (mix1 + mix2) + sub;
        break;
    }
    case MacroOscModel::Fm2Op:
    {
        static constexpr float kRatios[8] = {0.5f, 1.0f, 1.5f, 2.0f, 3.0f, 4.0f, 5.0f, 7.0f};
        const int rIdx = std::min(7, static_cast<int>(params_.harmonics * 7.99f));
        const float modDt = std::min(0.45f, dt * kRatios[rIdx]);
        v.modPhase += modDt;
        if (v.modPhase >= 1.0f)
            v.modPhase -= 1.0f;
        const float fb = params_.morph * 1.4f * v.modPrev;
        const float mod = std::sin(kTwoPi * v.modPhase + fb);
        v.modPrev = 0.5f * (v.modPrev + mod);

        const float index = params_.timbre * params_.timbre * 4.5f;
        v.phase[0] += dt;
        if (v.phase[0] >= 1.0f)
            v.phase[0] -= 1.0f;
        raw = std::sin(kTwoPi * v.phase[0] + index * mod);
        break;
    }
    case MacroOscModel::Waveshaper:
    {
        v.phase[0] += dt;
        if (v.phase[0] >= 1.0f)
            v.phase[0] -= 1.0f;
        const float tri = 1.0f - 4.0f * std::fabs(v.phase[0] - 0.5f);
        const float drive = 1.0f + params_.timbre * 6.0f;
        const float bias = (params_.harmonics - 0.5f) * 1.2f;
        const float folded = std::sin(kPi * (tri * drive + bias));
        const float shaped = fastTanh(tri * (1.0f + 3.0f * params_.timbre));
        raw = folded * (1.0f - params_.morph) + shaped * params_.morph;
        break;
    }
    case MacroOscModel::Chord:
    {
        static constexpr float kChords[6][4] = {
            {0.0f, 3.0f, 7.0f, 12.0f},  // minor
            {0.0f, 4.0f, 7.0f, 12.0f},  // major
            {0.0f, 5.0f, 7.0f, 12.0f},  // sus4
            {0.0f, 3.0f, 7.0f, 10.0f},  // m7
            {0.0f, 4.0f, 7.0f, 11.0f},  // M7
            {0.0f, 7.0f, 12.0f, 19.0f}, // 5th stack
        };
        const int cIdx = std::min(5, static_cast<int>(params_.harmonics * 5.99f));
        float sum = 0.0f;
        for (int k = 0; k < 4; ++k)
        {
            const float det = (static_cast<float>(k) - 1.5f) * 0.0025f * params_.timbre;
            const float ratio = std::exp2(kChords[cIdx][k] * (1.0f / 12.0f)) * (1.0f + det);
            const float step = std::min(0.45f, dt * ratio);
            v.phase[k] += step;
            if (v.phase[k] >= 1.0f)
                v.phase[k] -= 1.0f;
            const float saw = 2.0f * v.phase[k] - 1.0f - polyBlep(v.phase[k], step);
            const float sine = std::sin(kTwoPi * v.phase[k]);
            sum += sine * (1.0f - params_.morph) + saw * params_.morph;
        }
        raw = sum * 0.28f;
        break;
    }
    case MacroOscModel::GrainNoisePerc:
    default:
    {
        const float grainRateHz = 8.0f + params_.morph * 90.0f;
        v.grainCounter += grainRateHz * invSampleRate_;
        if (v.grainCounter >= 1.0f)
        {
            v.grainCounter -= 1.0f;
            v.grainEnv = 1.0f;
        }
        v.grainEnv *= std::exp(-invSampleRate_ / (0.008f + (1.0f - params_.morph) * 0.060f));
        v.phase[0] += dt;
        if (v.phase[0] >= 1.0f)
            v.phase[0] -= 1.0f;
        const float modal =
            std::sin(kTwoPi * v.phase[0] + params_.harmonics * 2.0f * std::sin(kTwoPi * v.phase[0] * 1.414f));
        const float n = nextNoise(v.rng) * v.grainEnv;
        raw = (modal * (1.0f - params_.timbre) + n * params_.timbre) * (0.4f + 0.6f * v.grainEnv);
        break;
    }
    }

    // AR envelope
    const float atkSec = 0.0005f + params_.attack * params_.attack * 0.400f;
    const float decSec = 0.020f + params_.decay * params_.decay * 2.980f;
    const float atkCoeff = 1.0f - std::exp(-invSampleRate_ / atkSec);
    const float relCoeff = 1.0f - std::exp(-invSampleRate_ / decSec);
    if (v.gate)
        v.env += (1.0f - v.env) * atkCoeff;
    else
        v.env += (0.0f - v.env) * relCoeff;

    // Built-in LPG/SVF low-pass filter
    float fc = 40.0f * std::exp2(params_.cutoff * 8.9f);
    fc *= (0.35f + 0.65f * v.env);
    const float maxFc = static_cast<float>(sampleRate_) * 0.44f;
    fc = std::clamp(fc, 30.0f, maxFc);

    const float g = std::tan(kPi * fc * invSampleRate_);
    const float k = 2.0f - 1.85f * params_.resonance;
    const float a1 = 1.0f / (1.0f + g * (g + k));
    const float a2 = g * a1;
    const float a3 = g * a2;
    const float v3 = raw - v.svfIc2;
    const float v1 = a1 * v.svfIc1 + a2 * v3;
    const float v2 = v.svfIc2 + a2 * v.svfIc1 + a3 * v3;
    v.svfIc1 = flushDenormal(2.0f * v1 - v.svfIc1);
    v.svfIc2 = flushDenormal(2.0f * v2 - v.svfIc2);

    const float out = v2 * v.env * v.velocity * params_.level * 0.55f;
    if (! v.gate && v.env < kIdleThreshold && std::fabs(v.svfIc2) < kIdleThreshold)
        v.busy = false;
    return flushDenormal(out);
}

bool MacroOscEngine::process(float* outL, float* outR, int frames) noexcept
{
    if (outL == nullptr || outR == nullptr || frames <= 0 || ! active())
        return false;

    std::fill(outL, outL + frames, 0.0f);
    std::fill(outR, outR + frames, 0.0f);

    for (std::size_t vi = 0; vi < voices_.size(); ++vi)
    {
        auto& v = voices_[vi];
        if (! v.busy)
            continue;
        const float pan = 0.5f + (static_cast<float>(vi % 3) - 1.0f) * 0.12f;
        const float gL = 1.0f - pan * 0.35f;
        const float gR = 0.65f + pan * 0.35f;
        const int start = v.pendingStart > 0 ? v.pendingStart : 0;
        for (int i = start; i < frames; ++i)
        {
            if (! v.busy)
                break;
            const float s = renderVoiceSample(v);
            outL[i] += s * gL;
            outR[i] += s * gR;
        }
        v.pendingStart = v.pendingStart >= frames ? (v.pendingStart - frames) : 0;
    }
    return true;
}

namespace detail
{
MacroOscEngine* createMacroOsc(double sampleRate)
{
    auto* engine = new MacroOscEngine(); // rt-ok: message-thread PluginAudioNode factory
    engine->prepare(sampleRate);
    return engine;
}

void destroyMacroOsc(MacroOscEngine* engine) noexcept
{
    delete engine; // rt-ok: message-thread PluginAudioNode destruction
}

void resetMacroOsc(MacroOscEngine* engine) noexcept
{
    if (engine != nullptr)
        engine->reset();
}

void macroOscNoteOn(MacroOscEngine* engine, int frame, int note, float velocity) noexcept
{
    if (engine != nullptr)
        engine->noteOn(frame, note, velocity);
}

void macroOscNoteOff(MacroOscEngine* engine, int frame, int note) noexcept
{
    if (engine != nullptr)
        engine->noteOff(frame, note);
}

void macroOscAllNotesOff(MacroOscEngine* engine, int frame) noexcept
{
    if (engine != nullptr)
        engine->allNotesOff(frame);
}

void macroOscSetParam(MacroOscEngine* engine, int index, float value) noexcept
{
    if (engine != nullptr)
        engine->setParam(index, value);
}

bool macroOscProcess(MacroOscEngine* engine, double, int frames, float* outL, float* outR) noexcept
{
    return engine != nullptr ? engine->process(outL, outR, frames) : false;
}

bool macroOscActive(const MacroOscEngine* engine) noexcept
{
    return engine != nullptr ? engine->active() : false;
}
} // namespace detail
} // namespace engine::synth
