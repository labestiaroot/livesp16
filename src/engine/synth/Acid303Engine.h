// Native Tier S monophonic acid bass synthesizer (zero RT allocations, rt-lint = 0).
//
// DSP architecture:
//   - Band-limited PolyBLEP sawtooth / square oscillator with exponential glide (slide).
//   - 4-pole Zero-Delay Feedback (ZDF) diode-ladder low-pass filter with nonlinear soft saturation.
//   - Exponential filter & amp envelopes with classic accent sweep and overdrive waveshaper.
//   - Idle-sleep below -100 dBFS (0% CPU when silent).
#pragma once

#include <cstdint>

namespace engine::synth
{
struct Acid303Params
{
    int waveform = 0;         // 0 = saw, 1 = square
    float cutoff = 0.35f;     // 0..1 mapped logarithmically 25 Hz .. 16 kHz
    float resonance = 0.55f;  // 0..1
    float envMod = 0.65f;     // 0..1
    float decay = 0.45f;      // 0..1 (40 ms .. 2200 ms)
    float accent = 0.50f;     // 0..1
    float slideTime = 0.060f; // seconds (0.005 .. 0.250)
    float overdrive = 0.20f;  // 0..1
    float level = 0.80f;      // 0..1
};

class Acid303Engine
{
public:
    Acid303Engine() noexcept = default;

    void prepare(double sampleRate) noexcept;
    void reset() noexcept;

    void setParams(const Acid303Params& params) noexcept;
    void setParam(int index, float value) noexcept; // 0..8 matching Acid303Params fields
    const Acid303Params& params() const noexcept { return params_; }

    void noteOn(int frameOffset, int midiNote, float velocity, bool slide = false) noexcept;
    void noteOff(int frameOffset, int midiNote) noexcept;
    void allNotesOff(int frameOffset = 0) noexcept;

    // Renders `frames` stereo samples (overwriting outL / outR). Returns false if idle.
    bool process(float* outL, float* outR, int frames) noexcept;
    bool active() const noexcept;

private:
    static float fastTanh(float x) noexcept;
    static float polyBlep(float t, float dt) noexcept;
    static float clamp01(float v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
    static float flushDenormal(float v) noexcept { return (v > -1.0e-18f && v < 1.0e-18f) ? 0.0f : v; }

    void triggerNote(int midiNote, float velocity, bool slide) noexcept;
    float renderSample() noexcept;

    double sampleRate_ = 44100.0;
    float invSampleRate_ = 1.0f / 44100.0f;
    Acid303Params params_{};

    // Oscillator & pitch glide state
    float phase_ = 0.0f;
    float currentFreq_ = 110.0f;
    float targetFreq_ = 110.0f;
    float slideCoeff_ = 0.001f;
    bool slideActive_ = false;

    // Gate & note state
    int currentNote_ = -1;
    int pendingNote_ = -1;
    int pendingNoteOffset_ = -1;
    float pendingVelocity_ = 0.0f;
    bool pendingSlide_ = false;
    int pendingOffOffset_ = -1;
    int pendingOffNote_ = -1;
    int pendingAllOffOffset_ = -1;
    bool gate_ = false;
    float noteAccent_ = 0.0f;

    // Envelopes
    float ampEnv_ = 0.0f;
    float filterEnv_ = 0.0f;
    float accentEnv_ = 0.0f;
    float accentSweep_ = 0.0f;

    // 4-pole ZDF diode-ladder filter state + DC blocker
    float s1_ = 0.0f;
    float s2_ = 0.0f;
    float s3_ = 0.0f;
    float s4_ = 0.0f;
    float dcX1_ = 0.0f;
    float dcY1_ = 0.0f;
};
} // namespace engine::synth
