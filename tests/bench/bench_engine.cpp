// Engine block benches (plan §7.3: audio ≤ 60 % of a period on core 1, fork-join overhead < 30 µs per block;
// v1's "empty engine (16 silent tracks) ≤ 15 k cycles per block", a voice ≤ 6 k). Budgets in A9 cycles per 64-frame
// block; the unit measures them (HIL), host / qemu runs rank and guard regressions only.
//
//   engine_empty               16 silent tracks, every FX slot Off, transport stopped
//   engine_16_voices           16 sample tracks looping a 1 s stereo sample (RESAMPLE, pitch +3 st), transport running
//   engine_16_voices_forkjoin  the same with the dsp helper rendering tracks 9–16 (the parallel gain, or the overhead)
//   engine_16_master_tempo     16 MASTER TEMPO voices (the stretcher's worst case; the governor holds new notes)
//   bridge_drain_512           512 parameter messages through the bridge in one block (a burst, e.g. a scene load)
//   engine_afs_master_loop     engine_empty with the analog filter ACTIVE on MASTER through the loop (FILTER SEND
//                              and the return present, DRIVE up): the slot's copies, drive and OVER meter (+3 k)
//   engine_16x16_64voices_single    16 racks x 4 tracks (64 active looping RESAMPLE/+3st voices + active insert FX),
//                                   single-threaded at the kGlobalVoices ceiling
//   engine_16x16_64voices_forkjoin  identical 16x16 64-voice + FX workload with the ForkJoin DSP helper worker active
#include "bench/harness/Bench.h"

#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "fx/EffectRegistryOrder.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

using engine::Engine;
using params::ParamId;

namespace
{
constexpr int N = engine::kBlockFrames;

struct Io
{
    std::vector<float> inL = std::vector<float>(N), inR = std::vector<float>(N);
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(Engine::kOutputs, std::vector<float>(N));
    std::array<float*, Engine::kOutputs> out{};
    std::array<const float*, 2> in{};
    engine::AudioIO io{};
    Io()
    {
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        in = {inL.data(), inR.data()};
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = N;
    }
};

base::Scope trackScope(int t)
{
    return base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{t});
}

dsp::SampleBuffer* stereoSine()
{
    auto* b = dsp::allocateSampleBuffer(44100, 2, 44100.0);
    for (int c = 0; c < 2; ++c)
    {
        float* x = dsp::writableChannel(b, c);
        for (int i = 0; i < 44100; ++i)
            x[i] = 0.3f * std::sin(0.031f * static_cast<float>(i) + static_cast<float>(c));
    }
    return b;
}

// 16 looping voices, started from the pads, the transport running.
void voices(Engine& e, engine::bridge::EngineBridge& b, const dsp::SampleBuffer* buf, int stretch, Io& io)
{
    for (int t = 0; t < base::kTracks; ++t)
    {
        b.installSample(0, t, buf);
        b.setParam(ParamId::PlaybackLoop, trackScope(t), 1.0f);
        b.setParam(ParamId::PlaybackPitch, trackScope(t), 3.0f);
        b.setParam(ParamId::PlaybackStretch, trackScope(t), static_cast<float>(stretch));
        e.stretchBank().setSampleTempo(0, t, 120.0f);
    }
    b.setParam(ParamId::ProjectTempo, base::Scope::project(), 100.0f);
    b.transport(engine::TransportCmd::Play);
    e.process(io.io);
    for (int t = 0; t < base::kTracks; ++t)
    {
        engine::notes::LiveNote n;
        n.pad = static_cast<std::int8_t>(t);
        n.track = static_cast<std::uint8_t>(t);
        n.velocity = 100;
        b.postNote(n);
    }
    for (int i = 0; i < 64; ++i) // every voice started (the priming budget is 2 per block)
        e.process(io.io);
}

// 16 racks x 4 tracks = 64 active voices (kGlobalVoices ceiling) with resampling/pitch + active insert FX.
void voices16x16(Engine& e, engine::bridge::EngineBridge& b, const dsp::SampleBuffer* buf, Io& io)
{
    constexpr int kTracksPerRack = base::kGlobalVoices / base::kRacks; // 4 tracks per rack -> 64 voices
    const auto insertTypes = e.fx().types(::fx::SlotKind::Insert);
    int fxType = ::fx::typeIndexOf(insertTypes, "filter");
    if (fxType < 0)
        fxType = ::fx::typeIndexOf(insertTypes, "distortion");

    for (int r = 0; r < base::kRacks; ++r)
    {
        for (int t = 0; t < kTracksPerRack; ++t)
        {
            const auto scope = base::Scope::ofTrack(base::SceneIndex{r}, base::TrackIndex{t});
            b.installSample(r, t, buf);
            b.setParam(ParamId::PlaybackLoop, scope, 1.0f);
            b.setParam(ParamId::PlaybackPitch, scope, 3.0f);
            b.setParam(ParamId::PlaybackStretch, scope, 1.0f);
            if (fxType >= 0)
            {
                (void)e.fx().allocateTrackChain(r, t);
                (void)e.fx().setTrackType(r, t, 0, fxType);
            }
        }
    }
    b.setParam(ParamId::ProjectTempo, base::Scope::project(), 120.0f);
    b.transport(engine::TransportCmd::Play);
    for (int i = 0; i < 4; ++i)
        e.process(io.io);

    for (int r = 0; r < base::kRacks; ++r)
    {
        for (int t = 0; t < kTracksPerRack; ++t)
        {
            engine::notes::LiveNote n;
            n.pad = static_cast<std::int8_t>(t);
            n.rack = static_cast<std::int8_t>(r);
            n.track = static_cast<std::uint8_t>(t);
            n.velocity = 100;
            n.kind = engine::notes::NoteKind::On;
            b.postNote(n);
        }
    }
    for (int i = 0; i < 16; ++i) // drain all 64 live notes (kMaxLiveEvents = 48/block) and settle ramps
        e.process(io.io);
}
} // namespace

BENCH(engine_empty, 15000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    Io io;
    state.run(
        [&]
        {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
}

BENCH(engine_16_voices, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run(
            [&]
            {
                e->process(io.io);
                bench::doNotOptimize(io.bufs[0][3]);
            });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_voices_forkjoin, 111000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    e->setForkJoin(&fj);
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 1, io);
        state.run(
            [&]
            {
                e->process(io.io);
                bench::doNotOptimize(io.bufs[0][3]);
            });
        std::printf("BENCH engine_16_voices_forkjoin: forks=%llu sleeps=%llu\n",
                    static_cast<unsigned long long>(fj.forks()), static_cast<unsigned long long>(fj.sleeps()));
    }
    e->setForkJoin(nullptr);
    fj.stop();
    helper.join();
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16_master_tempo, 400000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices(*e, b, buf, 2, io);
        state.run(
            [&]
            {
                e->process(io.io);
                bench::doNotOptimize(io.bufs[0][3]);
            });
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(bridge_drain_512, 60000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    engine::bridge::EngineBridge b(*e);
    Io io;
    int v = 0;
    state.run(
        [&]
        {
            for (int i = 0; i < engine::bridge::EngineBridge::kMaxPerBlock; ++i)
                b.setParam(ParamId::TrackVolume, trackScope(i & (base::kTracks - 1)),
                           static_cast<float>((v + i) & 127));
            ++v;
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
}

BENCH(engine_afs_master_loop, 18000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    e->analogFilter().setConfig({.active = true, .track = -1});
    e->analogFilter().setDrive(600);
    Io io;
    std::vector<float> ret(N, 0.1f);
    std::array<const float*, 4> in{io.inL.data(), io.inR.data(), ret.data(), ret.data()};
    io.io.in = in.data();
    io.io.numIn = 4;
    for (int i = 0; i < 8; ++i) // past the switch's dip and the send's fade-in
        e->process(io.io);
    state.run(
        [&]
        {
            e->process(io.io);
            bench::doNotOptimize(io.bufs[0][3]);
        });
}

BENCH(engine_16x16_64voices_single, 450000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices16x16(*e, b, buf, io);
        state.run(
            [&]
            {
                e->process(io.io);
                bench::doNotOptimize(io.bufs[0][3]);
            });
        std::printf("BENCH engine_16x16_64voices_single: activeVoices=%d activeChains=%d\n",
                    e->voicePool().activeCount(), e->fx().allocatedChainCount());
    }
    e.reset();
    dsp::freeSampleBuffer(buf);
}

BENCH(engine_16x16_64voices_forkjoin, 450000)
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig{});
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    e->setForkJoin(&fj);
    auto* buf = stereoSine();
    Io io;
    {
        engine::bridge::EngineBridge b(*e);
        voices16x16(*e, b, buf, io);
        state.run(
            [&]
            {
                e->process(io.io);
                bench::doNotOptimize(io.bufs[0][3]);
            });
        std::printf("BENCH engine_16x16_64voices_forkjoin: forks=%llu sleeps=%llu activeVoices=%d activeChains=%d\n",
                    static_cast<unsigned long long>(fj.forks()), static_cast<unsigned long long>(fj.sleeps()),
                    e->voicePool().activeCount(), e->fx().allocatedChainCount());
    }
    e->setForkJoin(nullptr);
    fj.stop();
    helper.join();
    e.reset();
    dsp::freeSampleBuffer(buf);
}
