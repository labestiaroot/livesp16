// Native Tier S lightweight polyphonic drum synthesizer for Track #5 & NestedRack64 (zero RT allocations, rt-lint = 0).
//
// Constraints:
//   - allowInRack64 = true (INV-LTG-09): lightweight fixed 16-voice pool, <= 12% peak CPU on Cortex-A9 @ 1 GHz.
//   - Models: Kick808909, Snare, Clap, Rim, Tom, Hat (metallic 6-osc), PercFm.
//   - Idle-sleep <= -100 dBFS (0% CPU when silent) and choke support for hi-hats.
#pragma once

#include <array>
#include <cstdint>

namespace engine::synth
{
enum class DrumModel : std::uint8_t
{
    Kick808909 = 0,
    Snare = 1,
    Clap = 2,
    Rim = 3,
    Tom = 4,
    Hat = 5,
    PercFm = 6,
    Count = 7
};

struct DrumSynthParams
{
    float kickTone = 0.35f;   // 0 = 808 sub, 1 = 909 punchy click
    float kickDecay = 0.45f;  // 0..1
    float snareTone = 0.50f;  // 0..1 body/wires balance
    float snareDecay = 0.40f; // 0..1
    float hatDecay = 0.30f;   // 0..1 closed/open scaling
    float drive = 0.15f;      // 0..1 soft saturation
    float level = 0.85f;      // 0..1
};

class DrumSynth808909Engine
{
public:
    static constexpr int kMaxVoices = 16;
    static constexpr bool kAllowInRack64 = true;
    static constexpr double kMaxPeakCpuPercentA9 = 12.0;

    DrumSynth808909Engine() noexcept = default;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    void setParams(const DrumSynthParams& params) noexcept;
    void setParam(int index, float value) noexcept; // 0..6
    const DrumSynthParams& params() const noexcept { return params_; }

    // Triggers via GM MIDI drum map (35/36 Kick, 38/40 Snare, 39 Clap, 37 Rim, 41..50 Tom, 42/44/46 Hat, else PercFm).
    void noteOn(int frameOffset, int midiNote, float velocity) noexcept;
    void noteOff(int frameOffset, int midiNote) noexcept;
    void allNotesOff(int frameOffset = 0) noexcept;

    // Direct model trigger for NestedRack64 sub-cells.
    void triggerModel(DrumModel model, float velocity, float pitchSemitones = 0.0f, float decayScale = 1.0f,
                      int frameOffset = 0, std::uint8_t chokeGroup = 0) noexcept;

    bool process(float* outL, float* outR, int frames) noexcept;
    bool active() const noexcept;
    int activeVoiceCount() const noexcept;

private:
    struct DrumVoice
    {
        bool busy = false;
        DrumModel model = DrumModel::Kick808909;
        int midiNote = -1;
        int pendingStart = 0;
        std::uint8_t chokeGroup = 0;
        std::uint32_t age = 0;

        float velocity = 0.0f;
        float pitchScale = 1.0f;
        float decayScale = 1.0f;

        float phase = 0.0f;
        float phase2 = 0.0f;
        float hatPhases[6]{};
        float ampEnv = 0.0f;
        float pitchEnv = 0.0f;
        float noiseEnv = 0.0f;
        float timeSec = 0.0f;

        float hpState = 0.0f;
        float hpPrev = 0.0f;
        float bpIc1 = 0.0f;
        float bpIc2 = 0.0f;
        std::uint32_t rng = 0x2468ACE1u;
    };

    static float clamp01(float v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
    static float flushDenormal(float v) noexcept { return (v > -1.0e-18f && v < 1.0e-18f) ? 0.0f : v; }
    static float fastTanh(float x) noexcept;
    static float nextNoise(std::uint32_t& state) noexcept;

    int allocateVoice() noexcept;
    void chokeVoices(std::uint8_t group) noexcept;
    float renderVoiceSample(DrumVoice& v) noexcept;

    double sampleRate_ = 44100.0;
    float invSampleRate_ = 1.0f / 44100.0f;
    DrumSynthParams params_{};
    std::array<DrumVoice, kMaxVoices> voices_{};
    std::uint32_t ageCounter_ = 0;
};
} // namespace engine::synth
