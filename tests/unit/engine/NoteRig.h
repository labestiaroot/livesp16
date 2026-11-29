// Test rig of the note router (tests only): the SourceBank's 16 tracks on one AmpEnvelopeBank, a Mixer for the lock /
// mute state, and a block driver that runs the router and the sources the way the engine's steps 6 and 9 do, on a
// thread marked real-time (any allocation aborts under APP_RT_CHECKS).
#pragma once

#include "VoiceHarness.h"

#include "base/rt/RealtimeContract.h"
#include "engine/Block.h"
#include "engine/mix/Mixer.h"
#include "engine/notes/NoteRouter.h"
#include "engine/sources/SourceBank.h"

#include <array>
#include <memory>
#include <vector>

namespace notetest
{
using namespace engine::notes;
using engine::kBlockFrames;
using engine::kTracks;
using voicetest::TestBuffer;

inline std::vector<float> dc(int frames, float v = 0.5f) { return std::vector<float>(static_cast<std::size_t>(frames), v); }

// v1's TriggerNow {track, velocity, note, pad} as a LiveNote.
inline LiveNote live(int track, int velocity, int key, int pad)
{
    LiveNote n;
    n.pad = static_cast<std::int8_t>(pad);
    n.track = static_cast<std::uint8_t>(track);
    n.velocity = static_cast<std::uint8_t>(velocity);
    n.key = static_cast<std::uint8_t>(key);
    return n;
}

struct Rig
{
    engine::sources::SourceBank sources;
    engine::mix::Mixer mixer;
    NoteRouter router;
    std::array<engine::StereoBlock, kTracks> out {};
    std::uint32_t active = 0;
    // Per track: every rendered frame of the left channel (0 for silent blocks), for frame-exact checks.
    std::array<std::vector<float>, kTracks> history;

    Rig()
    {
        sources.prepare(voicetest::kRate, kBlockFrames);
        mixer.prepare(voicetest::kRate, kBlockFrames);
        router.attach(&sources, &mixer);
        router.prepare();
    }

    engine::sources::SampleInstrument& src(int t) { return sources.sample(t); }
    engine::mod::AmpEnvelopeBank& bank() { return sources.envelopes(); }
    void param(int track, TrackField f, float v, int scene = 0) { router.setTrackParam(scene, track, f, v); }
    void env(int track, const engine::mod::AmpEnvParams& p) { bank().setParams(track, p, 120.0); }

    // One block: the router applies its events, then every source renders (inL/inR: the LINE IN channels).
    std::uint32_t block(const float* inL = nullptr, const float* inR = nullptr)
    {
        {
            base::rt::ScopedRealtimeThread realtime;
            router.process();
            active = 0;
            const float* in[2] = {inL, inR != nullptr ? inR : inL};
            for (int t = 0; t < kTracks; ++t)
            {
                auto& b = out[static_cast<std::size_t>(t)];
                if (sources.render(t, in, 2, b.l, b.r))
                    active |= 1u << t;
            }
        }
        for (int t = 0; t < kTracks; ++t) // not real-time: the history grows
        {
            const bool on = (active >> t & 1u) != 0;
            auto& h = history[static_cast<std::size_t>(t)];
            for (int i = 0; i < kBlockFrames; ++i)
                h.push_back(on ? out[static_cast<std::size_t>(t)].l[i] : 0.0f);
        }
        return active;
    }
    void blocks(int n)
    {
        for (int i = 0; i < n; ++i)
            block();
    }

    static NoteEvent event(int track, NoteKind kind, int frame, NoteSource source = NoteSource::Sequencer,
                           int velocity = 127)
    {
        NoteEvent e {};
        e.track = static_cast<std::uint8_t>(track);
        e.velocity = static_cast<std::uint8_t>(velocity);
        e.kind = kind;
        e.source = source;
        e.frame = static_cast<std::uint8_t>(frame);
        e.locks = nullptr;
        return e;
    }
};

inline std::unique_ptr<Rig> makeRig() { return std::make_unique<Rig>(); }
} // namespace notetest
