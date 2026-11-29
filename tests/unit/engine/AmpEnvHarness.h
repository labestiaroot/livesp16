// Helpers of the amp-envelope tests: events, block rendering into a gain trace, closed-form references.
#pragma once

#include "engine/mod/AmpEnvelope.h"

#include <cstdint>
#include <vector>

namespace ampenv_test
{
constexpr double kRate = 44100.0;
constexpr int kBlock = engine::kBlockFrames;

inline engine::notes::NoteEvent hit(int frame, int velocity = 127,
                                    engine::notes::NoteKind kind = engine::notes::NoteKind::On,
                                         engine::notes::NoteSource source = engine::notes::NoteSource::Pad,
                                         int track = 0, const engine::notes::LockSet* locks = nullptr,
                                         std::int32_t noteId = 1)
{
    engine::notes::NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track);
    e.velocity = static_cast<std::uint8_t>(velocity);
    e.semitones = 0;
    e.kind = kind;
    e.source = source;
    e.frame = static_cast<std::uint8_t>(frame);
    e.ducks = false;
    e.locks = locks;
    e.noteId = noteId;
    return e;
}

// Appends `blocks` blocks of gains to `out`.
inline void render(engine::mod::AmpEnvelope& env, std::vector<float>& out, int blocks)
{
    alignas(16) float g[kBlock];
    for (int b = 0; b < blocks; ++b)
    {
        env.renderGain(g);
        for (const float x : g) // not insert(): GCC 13 (armel) reports a false stringop-overflow after clear()
            out.push_back(x);
    }
}

inline engine::mod::AmpEnvParams envParams(int attack, int hold, int release, bool curveA = false,
                                               bool curveR = false)
{
    engine::mod::AmpEnvParams p;
    p.attack = static_cast<std::uint8_t>(attack);
    p.hold = static_cast<std::uint8_t>(hold);
    p.release = static_cast<std::uint8_t>(release);
    p.velocitySensitive = false;
    p.attackCurve = curveA ? engine::mod::EnvCurve::Curve : engine::mod::EnvCurve::Linear;
    p.releaseCurve = curveR ? engine::mod::EnvCurve::Curve : engine::mod::EnvCurve::Linear;
    return p;
}

inline std::int64_t framesOf(double seconds)
{
    return static_cast<std::int64_t>(seconds * kRate + 0.5);
}
} // namespace ampenv_test
