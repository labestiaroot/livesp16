// Native Tier S Plaits-inspired multi-mode macro synthesizer (zero RT allocations, rt-lint = 0).
//
// Models (MacroOscModel):
//   0: VaDetune       — detuned PolyBLEP saw/pulse pair + sub-oscillator
//   1: Fm2Op          — 2-operator linear/through-zero FM with feedback
//   2: Waveshaper     — West-coast multi-stage wavefolder with symmetry bias
//   3: Chord          — 4-voice paraphonic chord stack (minor, major, sus4, m7, M7, 5th)
//   4: GrainNoisePerc — resonant modal + bandpass noise percussive texture
#pragma once

#include <array>
#include <cstdint>

namespace engine::synth
{
enum class MacroOscModel : std::uint8_t
{
    VaDetune = 0,
    Fm2Op = 1,
    Waveshaper = 2,
    Chord = 3,
    GrainNoisePerc = 4,
    Count = 5
};

struct MacroOscParams
{
    MacroOscModel engineModel = MacroOscModel::VaDetune;
    float harmonics = 0.35f; // 0..1 (detune / FM ratio / fold symmetry / chord quality / modal Q)
    float timbre = 0.50f;    // 0..1 (PW / FM index / fold drive / inversion / noise-tone mix)
    float morph = 0.40f;     // 0..1 (sub-osc / feedback / odd-even bias / shape / grain decay)
    float cutoff = 0.85f;    // 0..1 LPG/SVF cutoff
    float resonance = 0.20f; // 0..1 SVF resonance
    float attack = 0.02f;    // 0..1 (0.5 ms .. 400 ms)
    float decay = 0.45f;     // 0..1 (20 ms .. 3000 ms)
    float level = 0.75f;     // 0..1
};

class MacroOscEngine
{
public:
    static constexpr int kMaxVoices = 8;

    MacroOscEngine() noexcept = default;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    void setParams(const MacroOscParams& params) noexcept;
    void setParam(int index, float value) noexcept; // 0..8 matching MacroOscParams
    const MacroOscParams& params() const noexcept { return params_; }

    void noteOn(int frameOffset, int midiNote, float velocity) noexcept;
    void noteOff(int frameOffset, int midiNote) noexcept;
    void allNotesOff(int frameOffset = 0) noexcept;

    bool process(float* outL, float* outR, int frames) noexcept;
    bool active() const noexcept;
    int activeVoiceCount() const noexcept;

private:
    struct Voice
    {
        bool busy = false;
        bool gate = false;
        int note = -1;
        int pendingStart = -1;
        float velocity = 0.0f;
        std::uint32_t age = 0;

        float phase[4]{};
        float modPhase = 0.0f;
        float modPrev = 0.0f;
        float grainEnv = 0.0f;
        float grainCounter = 0.0f;
        float env = 0.0f;
        float svfIc1 = 0.0f;
        float svfIc2 = 0.0f;
        std::uint32_t rng = 0x13579BDFu;
    };

    static float clamp01(float v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
    static float flushDenormal(float v) noexcept { return (v > -1.0e-18f && v < 1.0e-18f) ? 0.0f : v; }
    static float fastTanh(float x) noexcept;
    static float polyBlep(float t, float dt) noexcept;
    static float nextNoise(std::uint32_t& state) noexcept;

    int allocateVoice(int midiNote) noexcept;
    float renderVoiceSample(Voice& v) noexcept;

    double sampleRate_ = 44100.0;
    float invSampleRate_ = 1.0f / 44100.0f;
    MacroOscParams params_{};
    std::array<Voice, kMaxVoices> voices_{};
    std::uint32_t ageCounter_ = 0;
};
} // namespace engine::synth
