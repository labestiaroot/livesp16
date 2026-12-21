// SPDX-License-Identifier: MIT
//
// The example synth's sound (sdk/sp16-clap/example): 8 voices of two detuned oscillators (saw, square or
// triangle), a linear attack / release envelope and a one-pole low-pass, in plain C++ with no CLAP types, so the
// host's tests can render the same notes directly and compare the hosted output bit for bit.
//
// Deterministic: float maths only through <cmath> calls whose results depend on the arguments alone; voices are
// allocated in a fixed order (a free voice, else the oldest).
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace sp16example
{
enum Param : std::uint32_t { Wave, Cutoff, Attack, Release, Detune, Volume, Width, Octave, kParamCount };

struct ParamSpec
{
    const char* name;
    double min, max, def;
    bool stepped;
};

inline constexpr std::array<ParamSpec, kParamCount> kParams {{
    {"Wave", 0.0, 2.0, 0.0, true},            // saw, square, triangle
    {"Cutoff", 100.0, 16000.0, 4000.0, false}, // Hz
    {"Attack", 0.0, 2000.0, 5.0, false},       // ms
    {"Release", 1.0, 4000.0, 200.0, false},    // ms
    {"Detune", 0.0, 50.0, 7.0, false},         // cents between the two oscillators
    {"Volume", 0.0, 1.0, 0.5, false},
    {"Width", 0.0, 1.0, 0.5, false},           // stereo spread of the two oscillators
    {"Octave", -2.0, 2.0, 0.0, true},
}};

class SynthCore
{
public:
    static constexpr int kVoices = 8;

    void reset(double sampleRate)
    {
        sr_ = static_cast<float>(sampleRate);
        for (auto& v : voices_)
            v = Voice {};
        lpL_ = lpR_ = 0.0f;
        for (std::uint32_t p = 0; p < kParamCount; ++p)
            values_[p] = kParams[p].def;
    }
    double value(std::uint32_t p) const { return p < kParamCount ? values_[p] : 0.0; }
    void set(std::uint32_t p, double v)
    {
        if (p >= kParamCount || ! std::isfinite(v))
            return;
        v = std::clamp(v, kParams[p].min, kParams[p].max);
        values_[p] = kParams[p].stepped ? std::round(v) : v;
    }

    // noteId < 0: none (MIDI dialect). A note off with an id releases that note, otherwise the key's notes; key < 0
    // too (a CLAP wildcard, MIDI All Notes Off): every note. choke() stops notes at once the same way.
    void noteOn(std::int32_t noteId, int key, float velocity)
    {
        Voice* pick = nullptr;
        for (auto& v : voices_)
            if (v.stage == Stage::Off)
            {
                pick = &v;
                break;
            }
        if (pick == nullptr)
        {
            pick = &voices_[0];
            for (auto& v : voices_)
                if (v.age < pick->age)
                    pick = &v;
        }
        *pick = Voice {};
        pick->stage = Stage::Attack;
        pick->id = noteId;
        pick->key = key;
        pick->velocity = velocity;
        pick->age = ++clock_;
        const float semis = static_cast<float>(key - 69) + 12.0f * static_cast<float>(values_[Octave]);
        const float hz = 440.0f * std::pow(2.0f, semis / 12.0f);
        const float det = static_cast<float>(values_[Detune]) / 1200.0f;
        pick->inc[0] = hz * std::pow(2.0f, -0.5f * det) / sr_;
        pick->inc[1] = hz * std::pow(2.0f, 0.5f * det) / sr_;
    }
    void noteOff(std::int32_t noteId, int key)
    {
        for (auto& v : voices_)
            if (v.stage != Stage::Off && v.stage != Stage::Release && matches(v, noteId, key))
                v.stage = Stage::Release;
    }
    void choke(std::int32_t noteId, int key)
    {
        for (auto& v : voices_)
            if (v.stage != Stage::Off && matches(v, noteId, key))
            {
                v.stage = Stage::Off;
                v.ended = true;
            }
    }
    void allOff() { choke(-1, -1); }
    bool active() const
    {
        for (const auto& v : voices_)
            if (v.stage != Stage::Off)
                return true;
        return false;
    }
    // Ended voices since the last call (for NOTE_END), as ids/keys; returns the count.
    template <typename Fn>
    void takeEnded(Fn&& fn)
    {
        for (auto& v : voices_)
            if (v.ended)
            {
                v.ended = false;
                fn(v.id, v.key);
            }
    }

    // Renders [from, to) into l/r (added).
    void render(float* l, float* r, int from, int to)
    {
        const float attackStep = 1.0f / std::max(1.0f, static_cast<float>(values_[Attack]) * 0.001f * sr_);
        const float releaseStep = 1.0f / std::max(1.0f, static_cast<float>(values_[Release]) * 0.001f * sr_);
        const float a = 1.0f - std::exp(-6.2831853f * static_cast<float>(values_[Cutoff]) / sr_);
        const float vol = static_cast<float>(values_[Volume]);
        const float width = static_cast<float>(values_[Width]);
        const int wave = static_cast<int>(values_[Wave]);
        for (int i = from; i < to; ++i)
        {
            float sL = 0.0f, sR = 0.0f;
            for (auto& v : voices_)
            {
                if (v.stage == Stage::Off)
                    continue;
                if (v.stage == Stage::Attack)
                {
                    v.env += attackStep;
                    if (v.env >= 1.0f)
                    {
                        v.env = 1.0f;
                        v.stage = Stage::Sustain;
                    }
                }
                else if (v.stage == Stage::Release)
                {
                    v.env -= releaseStep;
                    if (v.env <= 0.0f)
                    {
                        v.env = 0.0f;
                        v.stage = Stage::Off;
                        v.ended = true;
                        continue;
                    }
                }
                const float o0 = osc(wave, v.phase[0]), o1 = osc(wave, v.phase[1]);
                v.phase[0] += v.inc[0];
                v.phase[1] += v.inc[1];
                v.phase[0] -= std::floor(v.phase[0]);
                v.phase[1] -= std::floor(v.phase[1]);
                const float g = v.env * v.velocity * 0.25f;
                sL += g * ((1.0f - 0.5f * width) * o0 + 0.5f * width * o1);
                sR += g * (0.5f * width * o0 + (1.0f - 0.5f * width) * o1);
            }
            lpL_ += a * (sL - lpL_);
            lpR_ += a * (sR - lpR_);
            l[i] += vol * lpL_;
            r[i] += vol * lpR_;
        }
    }

private:
    enum class Stage : std::uint8_t { Off, Attack, Sustain, Release };
    struct Voice
    {
        Stage stage = Stage::Off;
        bool ended = false;
        std::int32_t id = -1;
        int key = 0;
        float velocity = 0.0f, env = 0.0f;
        float phase[2] {0.0f, 0.25f};
        float inc[2] {0.0f, 0.0f};
        std::uint32_t age = 0;
    };
    static bool matches(const Voice& v, std::int32_t noteId, int key)
    {
        return noteId >= 0 ? v.id == noteId : key < 0 || v.key == key;
    }
    static float osc(int wave, float ph)
    {
        switch (wave)
        {
            case 1: return ph < 0.5f ? 1.0f : -1.0f;
            case 2: return 4.0f * std::fabs(ph - 0.5f) - 1.0f;
            default: return 2.0f * ph - 1.0f;
        }
    }

    float sr_ = 44100.0f;
    std::array<Voice, kVoices> voices_ {};
    std::array<double, kParamCount> values_ {};
    float lpL_ = 0.0f, lpR_ = 0.0f;
    std::uint32_t clock_ = 0;
};
} // namespace sp16example
