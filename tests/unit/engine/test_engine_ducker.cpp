// The Ducker's trigger path through the whole engine (ported from v1 test_fx_ducker "ducker_trigger_path"): the
// router's block events become the FX context's trigger mask and offsets (FX-1240…1242) — unmuted On / Half hits
// only, the later one in frame order wins, LockOnly never ducks — and a MIDI-track Source never ducks (FX-1241).
// Six Duckers on that context duck exactly at block start + offset.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "fx/effects/Ducker.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

using engine::Engine;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
using fx::effects::Ducker;

namespace
{
constexpr int N = engine::kBlockFrames;

void runBlock(Engine& e)
{
    static std::vector<float> l(N), r(N);
    static std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(N));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in {l.data(), r.data()};
    engine::AudioIO io;
    io.in = in.data();
    io.numIn = 2;
    io.out = out.data();
    io.numOut = Engine::kOutputs;
    io.frames = N;
    base::rt::ScopedRealtimeThread rt;
    e.process(io);
}

engine::notes::NoteEvent event(int track, NoteKind kind, int frame, NoteSource src)
{
    engine::notes::NoteEvent e;
    e.track = static_cast<std::uint8_t>(track);
    e.kind = kind;
    e.frame = static_cast<std::uint8_t>(frame);
    e.source = src;
    e.velocity = kind == NoteKind::LockOnly ? 0 : 100;
    return e;
}
} // namespace

TEST_CASE("engine.ducker: 16-track schedule, 6 Duckers, duck start = block start + offset", "[engine][ducker]")
{
    auto eng = std::make_unique<Engine>();
    eng->prepare(engine::EngineConfig {});
    engine::mix::StripParams muted;
    muted.mute = true;
    eng->mixer().setStrip(0, 7, muted, 0); // track 8 muted: its hits never duck (FX-1241)
    eng->router().setTrackParam(0, 9, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Midi));

    struct Unit
    {
        int source;
        std::unique_ptr<Ducker> d;
        std::vector<float> out;
    };
    std::vector<Unit> units;
    for (int s : {0, 0, 3, 7, 9, 15})
    {
        Unit u {s, std::make_unique<Ducker>(), {}};
        u.d->prepare(44100.0, N);
        u.d->setOption(Ducker::kOptSource, s);
        u.d->setParam(0, 0.0f); // one-sample attack: the gain is 0 exactly at the trigger sample
        u.d->setParam(1, 0.5f);
        u.d->setParam(2, 9.0f / 79999.0f); // 1 ms release
        u.d->setParam(3, 0.5f);
        u.d->setParam(5, 1.0f);
        u.d->reset();
        units.push_back(std::move(u));
    }
    struct Ev
    {
        int block, track;
        NoteKind kind;
        int frame;
        NoteSource src = NoteSource::Sequencer;
    };
    const std::vector<Ev> schedule = {
        {1, 0, NoteKind::On, 0},        {1, 3, NoteKind::Half, 17},     {1, 7, NoteKind::On, 5},
        {1, 9, NoteKind::On, 5},        {1, 15, NoteKind::LockOnly, 9}, {2, 4, NoteKind::On, 30},
        {4, 0, NoteKind::On, 12},       {4, 0, NoteKind::Half, 40},     {4, 15, NoteKind::On, 63},
        {5, 3, NoteKind::LockOnly, 2},  {7, 3, NoteKind::On, 62},       {7, 0, NoteKind::LockOnly, 50},
        {8, 15, NoteKind::Half, 1},     {10, 0, NoteKind::On, 33, NoteSource::Pad},
        {10, 7, NoteKind::Half, 0},     {11, 15, NoteKind::On, 0, NoteSource::Retrigger},
        {13, 3, NoteKind::On, 8},       {13, 3, NoteKind::On, 4},       {13, 9, NoteKind::Half, 60},
        {16, 0, NoteKind::On, 63},      {16, 15, NoteKind::On, 20},     {17, 11, NoteKind::On, 0},
    };
    const int blocks = 20;
    for (int b = 0; b < blocks; ++b)
    {
        for (const auto& e : schedule)
            if (e.block == b)
                REQUIRE(eng->router().push(event(e.track, e.kind, e.frame, e.src)));
        runBlock(*eng);
        const ::fx::ProcessContext ctx = eng->fx().context();
        for (auto& u : units)
        {
            alignas(16) float l[N], r[N];
            for (int i = 0; i < N; ++i)
                l[i] = r[i] = 1.0f;
            {
                base::rt::ScopedRealtimeThread rt;
                u.d->process(l, r, ctx);
            }
            u.out.insert(u.out.end(), l, l + N);
        }
    }
    for (auto& u : units)
    {
        INFO("source track " << u.source + 1);
        std::vector<int> want;
        if (u.source != 7 && u.source != 9) // muted / MIDI sources never duck
            for (int b = 0; b < blocks; ++b)
            {
                int last = -1;
                for (const auto& e : schedule)
                    if (e.block == b && e.track == u.source && (e.kind == NoteKind::On || e.kind == NoteKind::Half))
                        last = std::max(last, e.frame);
                if (last >= 0)
                    want.push_back(b * N + last);
            }
        std::vector<int> got;
        for (std::size_t i = 0; i < u.out.size(); ++i)
            if (u.out[i] == 0.0f && (i == 0 || u.out[i - 1] != 0.0f))
                got.push_back(static_cast<int>(i));
        CHECK(got == want);
        if (u.source == 7 || u.source == 9)
            CHECK(*std::min_element(u.out.begin(), u.out.end()) == 1.0f);
    }
}
