// The engine skeleton (engine/Engine, plan §5.1): the period adapter (any period, inputs exactly one block late),
// a THRU track end to end (input stage → source → strip → master → output router → the logical MAIN port), the
// transport advancing through the block, the real-time contract, and dsp_threads = 1 ≡ dsp_threads = 0 on the
// whole engine.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/midi_rt/ClockOut.h"
#include "engine/midi_rt/OutScheduler.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Pattern.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

using engine::AudioIO;
using engine::Engine;
using engine::kBlockFrames;

namespace
{
float inputAt(std::int64_t f) { return 0.25f * std::sin(0.01f * static_cast<float>(f)) + 0.001f; }

std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig cfg;
    e->prepare(cfg);
    return e;
}

void thru(Engine& e, int track, int code = model::input::kCodeLine)
{
    e.router().setTrackParam(0, track, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e.router().setTrackParam(0, track, engine::notes::TrackField::Input, static_cast<float>(code));
}

// Runs `frames` device frames in periods of `period` with the LINE IN ramp; returns MAIN L.
std::vector<float> run(Engine& e, std::int64_t frames, int period, std::int64_t& pos)
{
    std::vector<float> outMain;
    std::vector<float> inL(static_cast<std::size_t>(period)), inR(static_cast<std::size_t>(period));
    std::vector<float> oL(static_cast<std::size_t>(period)), oR(static_cast<std::size_t>(period));
    std::vector<float> oPh(static_cast<std::size_t>(period));
    std::array<const float*, 2> in {inL.data(), inR.data()};
    std::array<float*, Engine::kOutputs> out {};
    out[0] = oL.data();
    out[1] = oR.data();
    while (frames > 0)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frames, period));
        for (int i = 0; i < n; ++i)
            inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = inputAt(pos + i);
        AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = n;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        outMain.insert(outMain.end(), oL.begin(), oL.begin() + n);
        pos += n;
        frames -= n;
    }
    return outMain;
}
} // namespace

TEST_CASE("engine.silence: a prepared engine is silent and real-time safe for every period", "[engine][skeleton]")
{
    auto e = makeEngine();
    for (int period : {1, 32, 64, 100, 256, 1000, Engine::kMaxPeriod})
    {
        std::vector<float> out(static_cast<std::size_t>(period), 1.0f);
        std::array<float*, Engine::kOutputs> outs {};
        outs[0] = out.data();
        AudioIO io;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = period;
        {
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
        }
        INFO("period " << period);
        for (float v : out)
            REQUIRE(v == 0.0f);
    }
    CHECK(e->blocks() > 0);
}

TEST_CASE("engine.thru: LINE IN through a THRU track reaches MAIN exactly one block late, for any period",
          "[engine][skeleton]")
{
    for (int period : {64, 256, 100, 37, 2048})
    {
        INFO("period " << period);
        auto e = makeEngine();
        thru(*e, 0);
        std::int64_t pos = 0;
        const auto main = run(*e, 20000, period, pos);
        // After the THRU fade-in (88 samples) and the input latency: output frame f = input frame f − 64.
        for (std::int64_t f = 4096; f < 20000; ++f)
            REQUIRE(main[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
        CHECK((e->buffers().activeTracks & 1u) != 0);
    }
}

TEST_CASE("engine.transport: PLAY advances the block PPQ at the tempo", "[engine][skeleton]")
{
    auto e = makeEngine();
    e->transport().setTempo(120.0);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    for (int i = 0; i < 100; ++i)
        e->processBlock();
    CHECK(e->context().playing);
    const double expect = 99.0 * kBlockFrames * 120.0 / 60.0 / 44100.0;
    CHECK(e->context().ppqStart == Catch::Approx(expect).margin(1e-9));
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 0.0});
    e->processBlock();
    e->processBlock();
    CHECK_FALSE(e->context().playing);
}

TEST_CASE("engine.forkjoin: the whole engine renders bit-identically with a dsp helper", "[engine][skeleton][forkjoin]")
{
    auto a = makeEngine();
    auto b = makeEngine();
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    b->setForkJoin(&fj);
    for (auto* e : {a.get(), b.get()})
        for (int t = 0; t < engine::kTracks; t += 3)
        {
            thru(*e, t, t % 2 == 0 ? model::input::kCodeLine : model::input::kCodeLineL);
            engine::mix::StripParams p;
            p.volume = static_cast<std::uint8_t>(50 + 4 * t);
            p.pan = static_cast<std::int8_t>(7 * t - 50);
            e->mixer().setStrip(0, t, p, 0);
        }
    std::int64_t pa = 0, pb = 0;
    const auto oa = run(*a, 30000, 256, pa);
    const auto ob = run(*b, 30000, 256, pb);
    fj.stop();
    helper.join();
    REQUIRE(oa.size() == ob.size());
    CHECK(std::memcmp(oa.data(), ob.data(), sizeof(float) * oa.size()) == 0);
    CHECK(fj.forks() > 0);
    float peak = 0.0f;
    for (float v : oa)
        peak = std::max(peak, std::fabs(v));
    CHECK(peak > 0.1f);
}

TEST_CASE("engine.heard: a pad hit's heard frame is the device clock's frame less the output latency",
          "[engine][skeleton]")
{
    auto e = makeEngine();
    CHECK(e->heardOffset(123456789) == 0); // no device clock yet (synthetic time): no compensation
    constexpr int kPeriod = 256, kLatency = 1024;
    constexpr std::int64_t kStart = 5'000'000'000;
    const double nsPerFrame = 1e9 / 44100.0;
    std::vector<float> l(kPeriod), r(kPeriod);
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = l.data();
    outs[1] = r.data();
    std::int64_t lastWake = 0;
    for (int p = 0; p < 64; ++p)
    {
        AudioIO io;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kPeriod;
        io.timeNs = lastWake = kStart + std::llround(p * kPeriod * nsPerFrame);
        io.outputLatencyFrames = kLatency;
        e->process(io);
    }
    // Now (the next block starts the next period): the frame heard is the latency back.
    CHECK(e->heardOffset(0) == -kLatency);
    // A hit at the last callback's wake-up: one period earlier still.
    CHECK(std::abs(e->heardOffset(lastWake) - (-kLatency - kPeriod)) <= 1);
    CHECK(e->heardOffset(lastWake - 2'000'000'000) == -Engine::kMaxHeardLag); // 2 s back: clamped
}

TEST_CASE("engine.stop: 1st STOP stops voices/repeats with FX tail kept; 2nd STOP (HardStop) silences FX, repeats and preview",
          "[engine][stop]")
{
    auto peakOf = [](const std::vector<float>& xs) {
        float p = 0.0f;
        for (float v : xs)
            p = std::max(p, std::fabs(v));
        return p;
    };

    voicetest::TestBuffer trackBuf(voicetest::sine(44100, 440.0, voicetest::kRate, 0.5f));
    dsp::SampleBuffer* previewBuf = dsp::allocateSampleBuffer(44100, 1, 44100.0);
    REQUIRE(previewBuf != nullptr);
    {
        float* ch = dsp::writableChannel(previewBuf, 0);
        for (int i = 0; i < 44100; ++i)
            ch[i] = 0.25f * static_cast<float>(std::sin(static_cast<double>(i) * 0.05));
    }

    {
        auto e = makeEngine();
        engine::bridge::EngineBridge bridge(*e);

        const int reverbType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "reverb");
        REQUIRE(reverbType >= 0);
        const int fxSlot = engine::fxbank::insertSlot(0, 0);
        e->setFxType(0, fxSlot, reverbType);
        e->setFxKnob(0, fxSlot, reverbType, 0, 0.0f);  // pre-delay 0
        e->setFxKnob(0, fxSlot, reverbType, 2, 0.85f); // long reverb time
        e->setFxKnob(0, fxSlot, reverbType, 5, 0.85f); // high mix

        REQUIRE(bridge.installSample(0, 0, trackBuf.get()));
        REQUIRE(bridge.setParam(params::ParamId::PlaybackLoop,
                                base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 1.0f));
        REQUIRE(bridge.installPreview(previewBuf));

        e->ribbon().setMode(engine::mod::RibbonMode::Repeat);
        e->ribbon().setApplyTo(engine::mod::RibbonApplyTo::SelectedTrack);
        e->ribbon().onStrip(40, true);

        e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        engine::notes::LiveNote hit {};
        hit.pad = 0;
        hit.track = 0;
        hit.velocity = 127;
        REQUIRE(bridge.postNote(hit));

        std::int64_t pos = 0;
        const auto playingOut = run(*e, 8192, 256, pos);
        CHECK(peakOf(playingOut) > 0.05f);
        CHECK(e->context().playing);
        CHECK(e->sources().sounding(0));
        CHECK_FALSE(e->fx().insertIdle(0));
        CHECK(e->ribbon().repeating());
        CHECK(e->preview().active());

        // 1st STOP: Stop(1.0) cuts voice playback and ribbon repeats quickly while preserving FX tails & preview.
        e->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
        run(*e, 1024, 256, pos);
        CHECK_FALSE(e->context().playing);
        CHECK_FALSE(e->sources().sounding(0));
        CHECK_FALSE(e->ribbon().repeating());
        CHECK(e->preview().active());

        // Silence preview separately to verify the FX tail alone remains audible after Stop(1.0).
        REQUIRE(bridge.installPreview(nullptr));
        run(*e, 512, 256, pos);
        CHECK_FALSE(e->preview().active());
        const auto tailOut = run(*e, 2048, 256, pos);
        CHECK(peakOf(tailOut) > 0.005f);
        CHECK_FALSE(e->fx().insertIdle(0));

        // Re-arm preview & ribbon repeats, then issue 2nd STOP (HardStop): silences FX tail, repeats, and preview.
        REQUIRE(bridge.installPreview(previewBuf));
        e->ribbon().onStrip(40, false);
        e->ribbon().onStrip(40, true);
        run(*e, 256, 256, pos);
        CHECK(e->preview().active());
        CHECK(e->ribbon().repeating());

        e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
        run(*e, 4096, 256, pos);
        CHECK_FALSE(e->ribbon().repeating());
        CHECK_FALSE(e->preview().active());

        const auto silencedOut = run(*e, 512, 256, pos);
        CHECK(peakOf(silencedOut) < 1e-5f);

        REQUIRE(bridge.installPreview(nullptr));
        run(*e, 256, 256, pos);
        bridge.collect();
    }

    CHECK(previewBuf->refs.load() == 0);
    dsp::freeSampleBuffer(previewBuf);
}

TEST_CASE("engine.process: aligned directBlock path and unaligned outBlock_ path produce bit-exact outputs across all "
          "output buses",
          "[engine][skeleton][direct]")
{
    auto makeConfigured = [] {
        auto e = std::make_unique<Engine>();
        engine::EngineConfig cfg;
        // Main, Out34, Out56, Phones present; Out78 & FilterSend absent (null bus pointers in BlockBuffers::port).
        // Nothing is routed to Out56 so it tests a present-but-silent bus alongside absent/null buses.
        cfg.topology.outputs = engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::Out34) |
                               engine::bit(engine::OutPort::Out56) | engine::bit(engine::OutPort::Phones);
        cfg.topology.inputs = 0x3u;
        e->prepare(cfg);

        // Track 0: LINE IN THRU -> Main (outAssign=1).
        thru(*e, 0, model::input::kCodeLine);
        e->outputs().set(engine::mix::RoutingParam::OutAssign,
                         base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0}), 1.0f);

        // Track 1: LINE IN L THRU -> Out34 (outAssign=2) with distinct pan/volume.
        thru(*e, 1, model::input::kCodeLineL);
        e->outputs().set(engine::mix::RoutingParam::OutAssign,
                         base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {1}), 2.0f);
        engine::mix::StripParams strip1;
        strip1.volume = 90;
        strip1.pan = 30;
        e->mixer().setStrip(0, 1, strip1, 0);

        // Cue Phones to Master so Phones (channels 8,9) is active too.
        e->outputs().set(engine::mix::RoutingParam::HeadphoneCue, base::Scope::ofScene(base::SceneIndex {0}), 0.0f);
        return e;
    };

    auto driveSequence = [](Engine& e, const std::vector<int>& chunkSizes) {
        std::array<std::vector<float>, Engine::kOutputs> busOut;
        int totalFrames = 0;
        for (int n : chunkSizes)
            totalFrames += n;
        for (auto& ch : busOut)
            ch.reserve(static_cast<std::size_t>(totalFrames));

        const int maxChunk = *std::max_element(chunkSizes.begin(), chunkSizes.end());
        std::vector<float> inL(static_cast<std::size_t>(maxChunk));
        std::vector<float> inR(static_cast<std::size_t>(maxChunk));
        std::array<std::vector<float>, Engine::kOutputs> scratch;
        std::array<float*, Engine::kOutputs> outPtrs {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            scratch[static_cast<std::size_t>(c)].resize(static_cast<std::size_t>(maxChunk));

        std::int64_t pos = 0;
        for (const int n : chunkSizes)
        {
            for (int i = 0; i < n; ++i)
            {
                inL[static_cast<std::size_t>(i)] = inputAt(pos + i);
                inR[static_cast<std::size_t>(i)] = -0.5f * inputAt(pos + i + 17);
            }
            // Pre-fill caller output buffers with non-zero sentinel to prove both paths overwrite/zero silent & null buses.
            for (int c = 0; c < Engine::kOutputs; ++c)
            {
                std::fill(scratch[static_cast<std::size_t>(c)].begin(),
                          scratch[static_cast<std::size_t>(c)].begin() + n, -7.5f);
                outPtrs[static_cast<std::size_t>(c)] = scratch[static_cast<std::size_t>(c)].data();
            }

            std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
            AudioIO io;
            io.in = inPtrs.data();
            io.numIn = 2;
            io.out = outPtrs.data();
            io.numOut = Engine::kOutputs;
            io.frames = n;
            {
                base::rt::ScopedRealtimeThread rt;
                e.process(io);
            }

            for (int c = 0; c < Engine::kOutputs; ++c)
            {
                auto& dst = busOut[static_cast<std::size_t>(c)];
                const auto& src = scratch[static_cast<std::size_t>(c)];
                dst.insert(dst.end(), src.begin(), src.begin() + n);
            }
            pos += n;
        }
        return busOut;
    };

    auto alignedEngine = makeConfigured();
    auto unalignedEngine = makeConfigured();

    // Aligned full blocks (64 & 128 frames -> directBlock path) vs unaligned small chunks (1, 17, 46 -> outBlock_ path).
    const std::vector<int> alignedChunks {64, 128, 64, 128, 128}; // sum = 512
    std::vector<int> unalignedChunks;
    for (int block = 0; block < 8; ++block)
    {
        unalignedChunks.push_back(1);
        unalignedChunks.push_back(17);
        unalignedChunks.push_back(46); // 1 + 17 + 46 = 64 -> sum = 512
    }

    const auto outAligned = driveSequence(*alignedEngine, alignedChunks);
    const auto outUnaligned = driveSequence(*unalignedEngine, unalignedChunks);

    for (int c = 0; c < Engine::kOutputs; ++c)
    {
        INFO("outputChannel=" << c);
        REQUIRE(outAligned[static_cast<std::size_t>(c)].size() == 512u);
        REQUIRE(outUnaligned[static_cast<std::size_t>(c)].size() == 512u);
        CHECK(std::memcmp(outAligned[static_cast<std::size_t>(c)].data(),
                          outUnaligned[static_cast<std::size_t>(c)].data(), 512u * sizeof(float)) == 0);
    }

    auto busPeak = [](const std::vector<float>& xs) {
        float p = 0.0f;
        for (float v : xs)
            p = std::max(p, std::fabs(v));
        return p;
    };

    // Active buses (Main=0/1, Out34=2/3, Phones=8/9) carry non-trivial signal.
    CHECK(busPeak(outAligned[0]) > 0.01f);
    CHECK(busPeak(outAligned[1]) > 0.01f);
    CHECK(busPeak(outAligned[2]) > 0.01f);
    CHECK(busPeak(outAligned[3]) > 0.01f);
    CHECK(busPeak(outAligned[8]) > 0.01f);
    CHECK(busPeak(outAligned[9]) > 0.01f);

    // Silent present bus (Out56=4/5) and absent/null buses (Out78=6/7, FilterSend=10/11) are strictly 0.0f.
    for (int c : {4, 5, 6, 7, 10, 11})
    {
        INFO("silentChannel=" << c);
        CHECK(busPeak(outAligned[static_cast<std::size_t>(c)]) == 0.0f);
        CHECK(busPeak(outUnaligned[static_cast<std::size_t>(c)]) == 0.0f);
    }
}

TEST_CASE("engine.idle_sleep: -89.9 dBFS stays awake, -90.1 dBFS sleeps with ForkJoin skip, FX tail stays awake, "
          "denormals/NaN sanitize, and -60 dBFS wakes in <= 64 frames",
          "[engine][idle]")
{
    auto e = makeEngine();
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    e->setForkJoin(&fj);

    thru(*e, 0, model::input::kCodeLine);

    auto runOneBlock = [&](const std::array<float, kBlockFrames>& inL, const std::array<float, kBlockFrames>& inR,
                           std::array<float, kBlockFrames>& outL, std::array<float, kBlockFrames>& outR) {
        std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
        std::array<float*, Engine::kOutputs> outPtrs {};
        outPtrs[0] = outL.data();
        outPtrs[1] = outR.data();
        AudioIO io;
        io.in = inPtrs.data();
        io.numIn = 2;
        io.out = outPtrs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    std::array<float, kBlockFrames> inL {}, inR {}, outL {}, outR {};

    // 1. -89.9 dBFS stays awake indefinitely (> kIdleSleepHoldBlocks).
    const float amp899 = std::pow(10.0f, -89.9f / 20.0f);
    inL.fill(amp899);
    inR.fill(amp899);
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 12; ++blk)
    {
        runOneBlock(inL, inR, outL, outR);
        if (blk >= 3)
        {
            INFO("awake block " << blk);
            CHECK((e->buffers().activeTracks & 1u) != 0u);
            CHECK((e->buffers().activeTracksMask[0] & 1u) != 0u);
            CHECK((e->buffers().activeScenesMask & 1u) != 0u);
        }
    }

    // 2. -90.1 dBFS drops below threshold and enters idle-sleep after kIdleSleepHoldBlocks, skipping ForkJoin worker.
    const float amp901 = std::pow(10.0f, -90.1f / 20.0f);
    inL.fill(amp901);
    inR.fill(amp901);
    // Flush the 1-block input pipe so stepInputs sees -90.1 dBFS.
    runOneBlock(inL, inR, outL, outR);
    // During the holdout window (< kIdleSleepHoldBlocks), the track remains awake; on block kIdleSleepHoldBlocks it sleeps.
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks - 1; ++blk)
    {
        runOneBlock(inL, inR, outL, outR);
        CHECK((e->buffers().activeTracksMask[0] & 1u) != 0u);
    }
    runOneBlock(inL, inR, outL, outR);
    CHECK((e->buffers().activeTracksMask[0] & 1u) == 0u);
    CHECK(e->buffers().activeScenesMask == 0u);

    const std::uint64_t skipsBefore = fj.skippedWorkers();
    const std::uint64_t forksBefore = fj.forks();
    for (int blk = 0; blk < 5; ++blk)
        runOneBlock(inL, inR, outL, outR);
    CHECK(e->buffers().activeScenesMask == 0u);
    CHECK(fj.skippedWorkers() == skipsBefore + 5u);
    CHECK(fj.forks() == forksBefore);

    // 3. Active FX tail prevents premature idle-sleep until the FX slot returns to idle.
    voicetest::TestBuffer shortSample(voicetest::sine(128, 440.0, voicetest::kRate, 0.25f));
    dsp::retain(shortSample.get());
    e->setSample(0, 1, shortSample.get());
    const int reverbType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "reverb");
    REQUIRE(reverbType >= 0);
    const int fxSlot = engine::fxbank::insertSlot(1, 0);
    e->setFxType(0, fxSlot, reverbType);
    e->setFxKnob(0, fxSlot, reverbType, 0, 0.0f);
    e->setFxKnob(0, fxSlot, reverbType, 2, 0.80f);
    e->setFxKnob(0, fxSlot, reverbType, 5, 0.80f);

    inL.fill(0.0f);
    inR.fill(0.0f);
    {
        engine::notes::NoteEvent ev {};
        ev.track = 1;
        ev.velocity = 127;
        ev.kind = engine::notes::NoteKind::On;
        ev.source = engine::notes::NoteSource::Sequencer;
        ev.frame = 0;
        e->router().push(ev);
    }
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 16; ++blk)
    {
        runOneBlock(inL, inR, outL, outR);
        if (blk >= 3)
        {
            REQUIRE_FALSE(e->fx().insertIdle(1));
            CHECK((e->buffers().activeTracksMask[0] & (1u << 1)) != 0u);
            CHECK((e->buffers().activeScenesMask & 1u) != 0u);
        }
    }
    e->setFxType(0, fxSlot, -1);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 8; ++blk)
        runOneBlock(inL, inR, outL, outR);
    CHECK(e->fx().insertIdle(1));
    CHECK(e->buffers().activeScenesMask == 0u);

    // 4. Denormals (1e-35f), NaN, +Inf, -Inf sanitize cleanly to 0.0f and do not keep sleeping track awake.
    inL.fill(1e-35f);
    inR.fill(-1e-35f);
    inL[1] = std::numeric_limits<float>::quiet_NaN();
    inL[2] = std::numeric_limits<float>::infinity();
    inR[3] = -std::numeric_limits<float>::infinity();
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 4; ++blk)
    {
        runOneBlock(inL, inR, outL, outR);
        for (int f = 0; f < kBlockFrames; ++f)
        {
            CHECK(std::isfinite(outL[static_cast<std::size_t>(f)]));
            CHECK(std::isfinite(outR[static_cast<std::size_t>(f)]));
            CHECK(outL[static_cast<std::size_t>(f)] == 0.0f);
            CHECK(outR[static_cast<std::size_t>(f)] == 0.0f);
        }
        CHECK(e->buffers().activeScenesMask == 0u);
    }

    // Wake Track 0 with -60 dBFS, then inject NaN/Inf/denormal while awake to verify live sanitization + return to sleep.
    const float amp60 = std::pow(10.0f, -60.0f / 20.0f);
    inL.fill(amp60);
    inR.fill(amp60);
    runOneBlock(inL, inR, outL, outR); // fills input pipe
    runOneBlock(inL, inR, outL, outR); // arrives at stepInputs -> wakes immediately in this block
    CHECK((e->buffers().activeTracksMask[0] & 1u) != 0u);
    CHECK((e->buffers().activeScenesMask & 1u) != 0u);

    inL.fill(1e-35f);
    inR.fill(-1e-35f);
    inL[4] = std::numeric_limits<float>::quiet_NaN();
    inL[5] = std::numeric_limits<float>::infinity();
    inR[6] = -std::numeric_limits<float>::infinity();
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 4; ++blk)
    {
        runOneBlock(inL, inR, outL, outR);
        for (int f = 0; f < kBlockFrames; ++f)
        {
            CHECK(std::isfinite(outL[static_cast<std::size_t>(f)]));
            CHECK(std::isfinite(outR[static_cast<std::size_t>(f)]));
            CHECK(std::isfinite(e->buffers().master.l[f]));
            CHECK(std::isfinite(e->buffers().master.r[f]));
        }
    }
    CHECK(e->buffers().activeScenesMask == 0u);

    // 5. Instantaneous wake-up from idle-sleep within <= 64 frames on a -60 dBFS sample trigger.
    voicetest::TestBuffer quietTrig(std::vector<float>(512, amp60));
    dsp::retain(quietTrig.get());
    e->setSample(0, 2, quietTrig.get());
    inL.fill(0.0f);
    inR.fill(0.0f);
    {
        engine::notes::NoteEvent ev {};
        ev.track = 2;
        ev.velocity = 127;
        ev.kind = engine::notes::NoteKind::On;
        ev.source = engine::notes::NoteSource::Sequencer;
        ev.frame = 0;
        e->router().push(ev);
    }
    runOneBlock(inL, inR, outL, outR);
    CHECK((e->buffers().activeTracksMask[0] & (1u << 2)) != 0u);
    CHECK((e->buffers().activeScenesMask & 1u) != 0u);
    float wakePeak = 0.0f;
    for (float v : outL)
        wakePeak = std::max(wakePeak, std::fabs(v));
    CHECK(wakePeak > amp60 * 0.5f);

    // Clear sample references before local TestBuffers go out of scope.
    e->setSample(0, 1, nullptr);
    e->setSample(0, 2, nullptr);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    runOneBlock(inL, inR, outL, outR);

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    fj.stop();
    helper.join();
}

TEST_CASE("engine.forkjoin.two_layer_1000_blocks: full Engine 16-track and 16-rack asymmetric ForkJoin is bit-exact "
          "with single-thread",
          "[engine][forkjoin][rack]")
{
    voicetest::TestBuffer sampleBuf(voicetest::sine(8192, 330.0, voicetest::kRate, 0.3f),
                                    voicetest::sine(8192, 440.0, voicetest::kRate, 0.3f));

    auto setupEngine = [&](engine::parallel::ForkJoin* fj) {
        auto e = makeEngine();
        if (fj != nullptr)
            e->setForkJoin(fj);

        const int delayType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "delay");
        const int reverbType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "reverb");
        REQUIRE(delayType >= 0);
        REQUIRE(reverbType >= 0);

        for (int t = 0; t < engine::kTracks; ++t)
        {
            if (t % 4 == 3)
            {
                thru(*e, t, t % 2 == 0 ? model::input::kCodeLine : model::input::kCodeLineL);
            }
            else
            {
                dsp::retain(sampleBuf.get());
                e->setSample(0, t, sampleBuf.get());
            }

            engine::mix::StripParams sp;
            sp.volume = static_cast<std::uint8_t>(80 + (t * 2) % 40);
            sp.pan = static_cast<std::int8_t>((t * 7) % 121 - 60);
            sp.send = static_cast<std::uint8_t>(t % 3 == 0 ? 45 : 0);
            e->mixer().setStrip(0, t, sp, 0);
            e->mixer().setTrackRackBus(0, t, t);

            engine::mix::RackBusParams rp;
            rp.volume = static_cast<std::uint8_t>(85 + (t * 3) % 30);
            rp.pan = static_cast<std::int8_t>(t % 2 == 0 ? -12 : 12);
            rp.send = static_cast<std::uint8_t>(t % 5 == 0 ? 50 : 0);
            e->mixer().setRackBus(0, t, rp, 0);
        }
        e->setFxType(0, engine::fxbank::insertSlot(0, 0), delayType);
        e->setFxType(0, engine::fxbank::insertSlot(4, 0), reverbType);
        e->setFxType(0, engine::fxbank::insertSlot(9, 1), delayType);
        e->mixer().prepare(voicetest::kRate, kBlockFrames);
        return e;
    };

    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    auto single = setupEngine(nullptr);
    auto dual = setupEngine(&fj);

    std::array<float, kBlockFrames> inL {}, inR {}, outAL {}, outAR {}, outBL {}, outBR {};
    for (int blk = 0; blk < 1000; ++blk)
    {
        for (int i = 0; i < kBlockFrames; ++i)
            inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = inputAt(blk * kBlockFrames + i);

        for (int t = 0; t < engine::kTracks; ++t)
        {
            if (t % 4 != 3 && (blk + t) % 8 == 0)
            {
                engine::notes::NoteEvent ev {};
                ev.track = static_cast<std::uint8_t>(t);
                ev.velocity = static_cast<std::uint8_t>(90 + (t % 30));
                ev.kind = engine::notes::NoteKind::On;
                ev.source = engine::notes::NoteSource::Sequencer;
                ev.frame = static_cast<std::uint8_t>((blk + t * 3) % kBlockFrames);
                single->router().push(ev);
                dual->router().push(ev);
            }
        }

        auto runStep = [&](Engine& e, std::array<float, kBlockFrames>& oL, std::array<float, kBlockFrames>& oR) {
            std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
            std::array<float*, Engine::kOutputs> outPtrs {};
            outPtrs[0] = oL.data();
            outPtrs[1] = oR.data();
            AudioIO io;
            io.in = inPtrs.data();
            io.numIn = 2;
            io.out = outPtrs.data();
            io.numOut = Engine::kOutputs;
            io.frames = kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        };

        runStep(*single, outAL, outAR);
        runStep(*dual, outBL, outBR);

        INFO("block " << blk);
        REQUIRE(std::memcmp(outAL.data(), outBL.data(), sizeof(float) * kBlockFrames) == 0);
        REQUIRE(std::memcmp(outAR.data(), outBR.data(), sizeof(float) * kBlockFrames) == 0);
        REQUIRE(single->buffers().activeTracks == dual->buffers().activeTracks);
        REQUIRE(single->buffers().activeRacksMask == dual->buffers().activeRacksMask);
        REQUIRE(single->buffers().activeScenesMask == dual->buffers().activeScenesMask);
    }

    CHECK(fj.forks() >= 500u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    for (int t = 0; t < engine::kTracks; ++t)
    {
        single->setSample(0, t, nullptr);
        dual->setSample(0, t, nullptr);
    }
    fj.stop();
    helper.join();
}

TEST_CASE("engine.s0_fast_idle: stopped empty engine sleeps cleanly for 128 blocks and wakes on block 1 for every "
          "audio/control trigger",
          "[engine][idle][s0]")
{
    auto runOneBlock = [](Engine& e, const std::array<float, kBlockFrames>& inL,
                          const std::array<float, kBlockFrames>& inR, std::array<float, kBlockFrames>& outL,
                          std::array<float, kBlockFrames>& outR) {
        std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
        std::array<float*, Engine::kOutputs> outPtrs {};
        outPtrs[0] = outL.data();
        outPtrs[1] = outR.data();
        AudioIO io;
        io.in = inPtrs.data();
        io.numIn = 2;
        io.out = outPtrs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    };

    const auto blockPeak = [](const std::array<float, kBlockFrames>& buf) {
        float pk = 0.0f;
        for (float v : buf)
            pk = std::max(pk, std::fabs(v));
        return pk;
    };

    const auto settleFastIdle = [&](Engine& e, engine::parallel::ForkJoin* fj, std::array<float, kBlockFrames>& outL,
                                    std::array<float, kBlockFrames>& outR) {
        std::array<float, kBlockFrames> zero {};
        for (int blk = 0; blk < 128; ++blk)
        {
            runOneBlock(e, zero, zero, outL, outR);
            if (blk >= base::kIdleSleepHoldBlocks)
            {
                REQUIRE(blockPeak(outL) == 0.0f);
                REQUIRE(blockPeak(outR) == 0.0f);
            }
        }
        const auto feed = e.uiFeed();
        REQUIRE(feed.activeScenesMask == 0u);
        REQUIRE(feed.activeRacksMask == 0u);
        REQUIRE(feed.activeVoices == 0u);
        REQUIRE(e.buffers().activeScenesMask == 0u);
        REQUIRE(e.buffers().activeRacksMask == 0u);
        if (fj != nullptr)
        {
            const auto sBefore = fj->skippedWorkers();
            const auto fBefore = fj->forks();
            runOneBlock(e, zero, zero, outL, outR);
            CHECK(fj->skippedWorkers() == sBefore + 1u);
            CHECK(fj->forks() == fBefore);
        }
    };

    std::array<float, kBlockFrames> zero {}, outL {}, outR {};

    // 1. S0 idle fast-path (128 blocks) + immediate wake on Pad trigger (zero dropped first-block audio)
    {
        auto e = makeEngine();
        engine::parallel::ForkJoin fj;
        std::thread helper([&] { fj.workerLoop(); });
        while (! fj.hasWorker())
            std::this_thread::yield();
        e->setForkJoin(&fj);

        voicetest::TestBuffer dcSample(std::vector<float>(512, 0.5f));
        dsp::retain(dcSample.get());
        e->setSample(0, 0, dcSample.get());

        settleFastIdle(*e, &fj, outL, outR);

        engine::notes::NoteEvent trig {};
        trig.track = 0;
        trig.velocity = 127;
        trig.kind = engine::notes::NoteKind::On;
        trig.source = engine::notes::NoteSource::Pad;
        trig.frame = 0;
        e->router().push(trig);

        runOneBlock(*e, zero, zero, outL, outR);
        CHECK((e->buffers().activeTracksMask[0] & 1u) != 0u);
        CHECK(e->buffers().activeScenesMask == 1u);
        CHECK(std::fabs(outL[0]) > 0.1f); // zero dropped first-block audio
        CHECK(blockPeak(outL) > 0.1f);

        e->setSample(0, 0, nullptr);
        fj.stop();
        helper.join();
    }

    // 2. Immediate first-block wake on Play transport command with a step at step 0
    {
        auto e = makeEngine();
        voicetest::TestBuffer dcSample(std::vector<float>(512, 0.5f));
        dsp::retain(dcSample.get());
        e->setSample(0, 1, dcSample.get());

        model::Pattern pat;
        pat.cells[1][0].trig = model::Trig::Full; // cells[track][step]
        pat.cells[1][0].velocity = 127;
        const auto* patData = engine::seq::buildPattern(pat);
        REQUIRE(patData != nullptr);
        e->sequencer().install(0, 0, patData);

        settleFastIdle(*e, nullptr, outL, outR);

        e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
        runOneBlock(*e, zero, zero, outL, outR);
        CHECK((e->buffers().activeTracksMask[0] & (1u << 1)) != 0u);
        CHECK(e->buffers().activeScenesMask == 1u);
        CHECK(blockPeak(outL) > 0.1f);

        e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
        e->sequencer().install(0, 0, nullptr);
        engine::seq::destroyPattern(patData);
        e->setSample(0, 1, nullptr);
    }

    // 3. Immediate wake on Thru track when live input audio arrives
    {
        auto e = makeEngine();
        thru(*e, 2, model::input::kCodeLine);
        settleFastIdle(*e, nullptr, outL, outR);

        std::array<float, kBlockFrames> liveIn {};
        liveIn.fill(0.25f);
        // Process(io) stages inputs 1 block late: block 1 feeds inReady_, block 2 delivers liveIn to stepInputs/stepTracks.
        runOneBlock(*e, liveIn, liveIn, outL, outR);
        runOneBlock(*e, liveIn, liveIn, outL, outR);
        CHECK((e->buffers().activeTracksMask[0] & (1u << 2)) != 0u);
        CHECK(e->buffers().activeScenesMask == 1u);
        CHECK(blockPeak(outL) > 0.1f);
        CHECK(blockPeak(outR) > 0.1f);
    }

    // 4. Immediate first-block wake when an Insert FX is added to a track
    {
        auto e = makeEngine();
        settleFastIdle(*e, nullptr, outL, outR);

        const int delayType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "delay");
        REQUIRE(delayType >= 0);
        e->setFxType(0, engine::fxbank::insertSlot(3, 0), delayType);

        runOneBlock(*e, zero, zero, outL, outR);
        CHECK((e->buffers().activeTracksMask[0] & (1u << 3)) != 0u);
        CHECK(e->buffers().activeScenesMask == 1u);

        e->setFxType(0, engine::fxbank::insertSlot(3, 0), -1);
    }

    // 5. Immediate first-block wake on Analog Filter (afs_.active()) and mixer mute transition (mixerSettleBlocks_)
    {
        auto e = makeEngine();
        engine::parallel::ForkJoin fj;
        std::thread helper([&] { fj.workerLoop(); });
        while (! fj.hasWorker())
            std::this_thread::yield();
        e->setForkJoin(&fj);

        settleFastIdle(*e, &fj, outL, outR);

        // 5a. Mute transition sets mixerSettleBlocks_ = 3 (ramps settle over 3 blocks, then fast-idle resumes)
        auto sp = e->mixer().strip(0, 0);
        sp.mute = true;
        e->mixer().setStrip(0, 0, sp, 0);
        CHECK(e->mixer().audibleMask() == 0xFFFEu);
        for (int b = 0; b < 4; ++b)
        {
            runOneBlock(*e, zero, zero, outL, outR);
            CHECK(blockPeak(outL) == 0.0f);
        }
        // Unmute with a live Thru signal on track 0 after settling: unmute ramp opens on block 1.
        thru(*e, 0, model::input::kCodeLine);
        std::array<float, kBlockFrames> liveIn {};
        liveIn.fill(0.25f);
        runOneBlock(*e, liveIn, liveIn, outL, outR);
        runOneBlock(*e, liveIn, liveIn, outL, outR);
        CHECK(blockPeak(outL) == 0.0f); // still muted
        sp.mute = false;
        e->mixer().setStrip(0, 0, sp, 0);
        runOneBlock(*e, liveIn, liveIn, outL, outR);
        CHECK((e->buffers().activeTracksMask[0] & 1u) != 0u);
        CHECK(blockPeak(outL) > 0.01f); // unmute ramp opens immediately on block 1

        // 5b. AnalogFilterSlot with analog loop enabled: settles in fast-idle while OFF, then wakes immediately
        //     when enabled (dipping -> active + keepAliveMask != 0) and passes return audio through track 0.
        auto afsEng = std::make_unique<Engine>();
        engine::EngineConfig afsCfg;
        afsCfg.topology.outputs = 0x3Fu; // MAIN .. FilterSend (12 channels)
        afsCfg.topology.inputs = 0x0Fu;  // LINE IN L/R + AFS RETURN L/R
        afsCfg.topology.analogLoop = true;
        afsEng->prepare(afsCfg);

        std::array<std::array<float, kBlockFrames>, 4> afsIn {};
        std::array<std::array<float, kBlockFrames>, Engine::kOutputs> afsOut {};
        std::array<const float*, 4> afsInPtrs {afsIn[0].data(), afsIn[1].data(), afsIn[2].data(), afsIn[3].data()};
        std::array<float*, Engine::kOutputs> afsOutPtrs {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            afsOutPtrs[static_cast<std::size_t>(c)] = afsOut[static_cast<std::size_t>(c)].data();
        auto runAfsBlock = [&]() {
            AudioIO io;
            io.in = afsInPtrs.data();
            io.numIn = 4;
            io.out = afsOutPtrs.data();
            io.numOut = Engine::kOutputs;
            io.frames = kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            afsEng->process(io);
        };

        for (int b = 0; b < 128; ++b)
        {
            runAfsBlock();
            if (b >= base::kIdleSleepHoldBlocks)
                REQUIRE(blockPeak(afsOut[0]) == 0.0f);
        }
        REQUIRE(afsEng->buffers().activeScenesMask == 0u);

        afsEng->analogFilter().setConfig(engine::afs::AfsConfig {true, 0, false});
        runAfsBlock();
        CHECK(afsEng->analogFilter().dipping()); // wakes immediately on block 1

        // Complete the 128-sample AFS-006 dip and feed return signal; keepAliveMask wakes track 0 immediately.
        afsIn[2].fill(0.25f);
        afsIn[3].fill(0.25f);
        runAfsBlock();
        runAfsBlock();
        runAfsBlock();
        REQUIRE(afsEng->analogFilter().active());
        CHECK(afsEng->analogFilter().looping());
        CHECK((afsEng->buffers().activeTracksMask[0] & 1u) != 0u);
        CHECK(afsEng->buffers().activeScenesMask == 1u);
        CHECK(blockPeak(afsOut[0]) > 0.1f);

        afsIn[2].fill(0.0f);
        afsIn[3].fill(0.0f);
        afsEng->analogFilter().setConfig(engine::afs::AfsConfig {false, -1, false});
        for (int b = 0; b < base::kIdleSleepHoldBlocks + 8; ++b)
            runAfsBlock();
        CHECK_FALSE(afsEng->analogFilter().active());
        CHECK(afsEng->buffers().activeScenesMask == 0u);
        fj.stop();
        helper.join();
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}

TEST_CASE("BUG1+A1: Engine::activateScene(1) runs mixer_.setScene(1, 0) so muting Scene 1 silences Scene 1 audio",
          "[engine][scene][bug1][a1]")
{
    auto e = makeEngine();
    engine::bridge::EngineBridge bridge(*e);

    auto renderLinePeak = [&](int blocks) {
        std::array<float, kBlockFrames> inL {}, inR {};
        inL.fill(0.25f);
        inR.fill(0.25f);
        std::array<const float*, 2> in {inL.data(), inR.data()};
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        float lastPeak = 0.0f;
        for (int b = 0; b < blocks; ++b)
        {
            AudioIO io;
            io.in = in.data();
            io.numIn = 2;
            io.out = out.data();
            io.numOut = Engine::kOutputs;
            io.frames = kBlockFrames;
            base::rt::ScopedRealtimeThread rt;
            e->process(io);
            lastPeak = 0.0f;
            for (float v : bufs[0])
                lastPeak = std::max(lastPeak, std::abs(v));
        }
        return lastPeak;
    };

    model::Project proj {};
    proj.scenes[0].tracks[0].type = model::TrackType::Thru;
    proj.scenes[0].tracks[0].inputSource = model::input::kCodeLine;
    proj.scenes[0].tracks[0].mute = false;

    proj.scenes[1].tracks[0].type = model::TrackType::Thru;
    proj.scenes[1].tracks[0].inputSource = model::input::kCodeLine;
    proj.scenes[1].tracks[0].mute = true; // Scene 1 Track 0 muted while Scene 0 Track 0 is unmuted

    for (int s : {0, 1})
    {
        const auto im = engine::scene::buildSceneImage(proj, s, e->fx());
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im);
    }

    // Scene 0 active: unmuted audio passes.
    REQUIRE(e->currentScene() == 0);
    CHECK((e->mixer().audibleMask(0) & 1u) != 0u);
    CHECK((e->mixer().audibleMask(1) & 1u) == 0u);
    CHECK(renderLinePeak(6) > 0.1f);

    // Switch focus to Scene 1 via EngineBridge -> non-destructive focus keeps concurrent Rack 0 audio alive.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 1, 0}));
    const float focusSwitchPeak = renderLinePeak(6);
    REQUIRE(e->currentScene() == 1);
    CHECK((e->mixer().audibleMask(1) & 1u) == 0u);
    CHECK((e->mixer().audibleMask(0) & 1u) != 0u);
    CHECK(focusSwitchPeak > 0.1f);

    // Muting Rack 0 silences Rack 0's contribution while Scene 1 Track 0 is muted -> 0.0f.
    engine::mix::RackBusParams rack0Muted {};
    rack0Muted.mute = true;
    REQUIRE(bridge.setRackBus(0, 0, rack0Muted));
    CHECK(renderLinePeak(8) == 0.0f);

    // Unmuting Rack 0 restores Rack 0 audio cleanly.
    rack0Muted.mute = false;
    REQUIRE(bridge.setRackBus(0, 0, rack0Muted));
    CHECK(renderLinePeak(8) > 0.1f);

    // With Rack 0 muted, unmuting Scene 1 Track 0 makes Rack 1 render on its own.
    rack0Muted.mute = true;
    REQUIRE(bridge.setRackBus(0, 0, rack0Muted));
    CHECK(renderLinePeak(8) == 0.0f);

    proj.scenes[1].tracks[0].mute = false;
    {
        const auto im1 = engine::scene::buildSceneImage(proj, 1, e->fx());
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im1);
    }
    const float scene1UnmutedPeak = renderLinePeak(8);
    CHECK((e->mixer().audibleMask(1) & 1u) != 0u);
    CHECK(scene1UnmutedPeak > 0.1f);
}

TEST_CASE("engine.sceneTriggeredMask: sets bit (1u << scene) on pad/step trigger and resets to 0 on silent S0 blocks",
          "[engine][scene][feed]")
{
    auto e = makeEngine();
    engine::bridge::EngineBridge bridge(*e);

    auto runPeriod = [&]() {
        std::array<float, Engine::kOutputs * kBlockFrames> flat {};
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = flat.data() + static_cast<std::size_t>(c) * kBlockFrames;
        AudioIO io;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    // Baseline silent block has sceneTriggeredMask == 0.
    runPeriod();
    CHECK(e->uiFeed().sceneTriggeredMask == 0u);

    // 1. Pad trigger in Scene 0 sets bit (1u << 0), then resets to 0 on the very next silent block.
    {
        engine::notes::LiveNote hit {};
        hit.pad = 0;
        hit.track = 0;
        hit.velocity = 127;
        REQUIRE(bridge.postNote(hit));
    }
    runPeriod();
    CHECK(e->uiFeed().sceneTriggeredMask == (1u << 0));

    runPeriod();
    CHECK(e->uiFeed().sceneTriggeredMask == 0u);

    // 2. Step trigger in Scene 5 sets bit (1u << 5), then resets to 0 on subsequent silent S0 blocks.
    model::Pattern pat {};
    pat.cells[1][0].trig = model::Trig::Full;
    pat.cells[1][0].velocity = 127;
    const auto* patData = engine::seq::buildPattern(pat);
    REQUIRE(patData != nullptr);
    e->sequencer().install(5, 0, patData);

    REQUIRE(bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 5, 0}));
    runPeriod();
    REQUIRE(e->currentScene() == 5);
    CHECK(e->uiFeed().sceneTriggeredMask == 0u);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    runPeriod();
    CHECK(e->uiFeed().sceneTriggeredMask == (1u << 5));

    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    e->sequencer().install(5, 0, nullptr);
    engine::seq::destroyPattern(patData);

    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 8; ++blk)
        runPeriod();
    CHECK(e->uiFeed().sceneTriggeredMask == 0u);
    CHECK(e->uiFeed().activeScenesMask == 0u);
}

TEST_CASE("engine.idle_sleep_2d_wakeup_and_denormals: 16-rack 2D idle sleep, <=1 block M-MR-07 wakeup & 1e-40f denormals",
          "[engine][idle][multirack][MR-03.3][MR-03.4][M-MR-07]")
{
    auto e = makeEngine();
    engine::parallel::ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    e->setForkJoin(&fj);

    auto runOneBlock = [&](const std::array<float, kBlockFrames>& inL, const std::array<float, kBlockFrames>& inR,
                           std::array<float, kBlockFrames>& outL, std::array<float, kBlockFrames>& outR) {
        std::array<const float*, 2> inPtrs {inL.data(), inR.data()};
        std::array<float*, Engine::kOutputs> outPtrs {};
        outPtrs[0] = outL.data();
        outPtrs[1] = outR.data();
        AudioIO io;
        io.in = inPtrs.data();
        io.numIn = 2;
        io.out = outPtrs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    std::array<float, kBlockFrames> inL {}, inR {}, outL {}, outR {};

    // 1. All 16 Racks quiet -> sleepingRacksMask() == 0xFFFFu and canFastIdleMultiRack() skips ForkJoin workers.
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 4; ++blk)
        runOneBlock(inL, inR, outL, outR);
    REQUIRE(e->sleepingRacksMask() == 0xFFFFu);
    CHECK(e->buffers().activeScenesMask == 0u);
    const std::uint64_t skipsBefore = fj.skippedWorkers();
    for (int blk = 0; blk < 4; ++blk)
        runOneBlock(inL, inR, outL, outR);
    CHECK(fj.skippedWorkers() >= skipsBefore + 4u);

    // 2. Kills M-MR-07: wake (rack = 5, track = 11) from sleepingRacksMask == 0xFFFFu in <= 1 block with frame 0 intact.
    voicetest::TestBuffer trigSample(std::vector<float>(256, 0.35f));
    dsp::retain(trigSample.get());
    e->setSample(5, 11, trigSample.get());
    {
        engine::notes::NoteEvent ev {};
        ev.rack = 5;
        ev.track = 11;
        ev.velocity = 127;
        ev.kind = engine::notes::NoteKind::On;
        ev.source = engine::notes::NoteSource::Sequencer;
        ev.frame = 0;
        REQUIRE(e->router().push(ev));
    }
    runOneBlock(inL, inR, outL, outR);
    CHECK((e->sleepingRacksMask() & (1u << 5)) == 0u);
    CHECK((e->sleepingTracksMask(5) & (1u << 11)) == 0u);
    CHECK((e->buffers().activeTracksMask[5] & (1u << 11)) != 0u);
    CHECK(std::fabs(outL[0]) > 0.05f); // frame 0 delivered intact without transient drop

    // Settle sample back to full 16-rack sleep.
    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    e->setSample(5, 11, nullptr);
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 6; ++blk)
        runOneBlock(inL, inR, outL, outR);
    REQUIRE(e->sleepingRacksMask() == 0xFFFFu);

    // 3. -89.9 dBFS stays awake on Rack 5 Track 11 while -90.1 dBFS sleeps Rack 5 again.
    e->router().setTrackParam(5, 11, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e->router().setTrackParam(5, 11, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    e->sources().setRackType(5, 11, model::TrackType::Thru);
    e->sources().setRackInput(5, 11, model::input::kCodeLine);
    const float amp899 = std::pow(10.0f, -89.9f / 20.0f);
    inL.fill(amp899);
    inR.fill(amp899);
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 6; ++blk)
        runOneBlock(inL, inR, outL, outR);
    CHECK((e->sleepingRacksMask() & (1u << 5)) == 0u);
    CHECK((e->sleepingTracksMask(5) & (1u << 11)) == 0u);

    const float amp901 = std::pow(10.0f, -90.1f / 20.0f);
    inL.fill(amp901);
    inR.fill(amp901);
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 6; ++blk)
        runOneBlock(inL, inR, outL, outR);
    CHECK((e->sleepingTracksMask(5) & (1u << 11)) != 0u);
    CHECK(e->sleepingRacksMask() == 0xFFFFu);

    // 4. Denormals (1e-40f) across multiple simultaneous Racks (0, 5, 11, 15) sanitize cleanly with 0 RT allocs.
    for (int r : {0, 11, 15})
    {
        e->router().setTrackParam(r, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
        e->router().setTrackParam(r, 0, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
        e->sources().setRackType(r, 0, model::TrackType::Thru);
        e->sources().setRackInput(r, 0, model::input::kCodeLine);
    }
    inL.fill(1e-40f);
    inR.fill(-1e-40f);
    for (int blk = 0; blk < base::kIdleSleepHoldBlocks + 4; ++blk)
    {
        runOneBlock(inL, inR, outL, outR);
        for (int f = 0; f < kBlockFrames; ++f)
        {
            CHECK(std::isfinite(outL[static_cast<std::size_t>(f)]));
            CHECK(std::isfinite(outR[static_cast<std::size_t>(f)]));
            CHECK(outL[static_cast<std::size_t>(f)] == 0.0f);
            CHECK(outR[static_cast<std::size_t>(f)] == 0.0f);
        }
    }
    CHECK(e->sleepingRacksMask() == 0xFFFFu);

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    fj.stop();
    helper.join();
}

TEST_CASE("engine.clockout: multi-tick playing and free-running integer loop precision", "[engine][midi_rt]")
{
    engine::midi_rt::OutScheduler sched;
    engine::midi_rt::ClockOut clk;
    clk.prepare(44100.0);

    engine::midi_rt::ClockOutSettings s {};
    s.clock = true;
    engine::midi_rt::ClockOutEdges edges {};
    engine::BlockContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    ctx.playing = true;
    constexpr double kPpqPerFrame = 0.01; // 0.64 PPQ per 64-frame block => 15.36 ticks/block
    ctx.bpm = 44100.0 * 60.0 * kPpqPerFrame;

    double prevAt = -1.0;
    for (int b = 0; b < 10; ++b)
    {
        ctx.startedThisBlock = (b == 0);
        ctx.ppqStart = static_cast<double>(b) * 0.64;
        ctx.ppqEnd = static_cast<double>(b + 1) * 0.64;
        sched.reset();
        const auto blockStart = static_cast<std::int64_t>(b) * engine::kBlockFrames;
        sched.beginBlock(blockStart);
        clk.process(ctx, s, 1u, blockStart, kPpqPerFrame, edges, 0, sched);

        REQUIRE(sched.pendingCount() >= 15);
        for (int i = 0; i < sched.pendingCount(); ++i)
        {
            const auto& ev = sched.pendingBegin()[i];
            const double exactAt = static_cast<double>(ev.frame) + static_cast<double>(ev.frac) / 65536.0;
            CHECK(ev.bytes[0] == 0xF8);
            CHECK(exactAt >= static_cast<double>(blockStart) - 0.5);
            CHECK(exactAt < static_cast<double>(blockStart + engine::kBlockFrames));
            CHECK(exactAt >= prevAt);
            prevAt = exactAt;
        }
    }
    CHECK(clk.ticksSent() == 154u); // ceil(6.4 * 24) = 154 exact ticks, zero doubled/lost

    // Free-running whileStopped path with multiple ticks per block
    clk.prepare(44100.0);
    s.whileStopped = true;
    ctx.playing = false;
    ctx.startedThisBlock = false;
    ctx.bpm = 10000.0; // ~5.805 ticks per 64-frame block
    for (int b = 0; b < 5; ++b)
    {
        sched.reset();
        const auto blockStart = static_cast<std::int64_t>(b) * engine::kBlockFrames;
        sched.beginBlock(blockStart);
        clk.process(ctx, s, 1u, blockStart, 0.0, edges, 0, sched);
        CHECK(sched.pendingCount() == 6);
    }
    CHECK(clk.ticksSent() == 30u);
}

TEST_CASE("engine.vol_zero_culling: settled vol==0 culls track cleanly and respects sidechain, send, and insert FX",
          "[engine][culling][mixer]")
{
    auto e = makeEngine();
    voicetest::TestBuffer dcSample(std::vector<float>(8192, 0.5f));
    const auto loopParams = voicetest::playback(0, engine::voice::kWholeSample, true);

    const auto mainPeak = [&]()
    {
        float p = 0.0f;
        for (float v : e->buffers().mainBus.l)
            p = std::max(p, std::fabs(v));
        return p;
    };

    const auto triggerTrack = [&](int track)
    {
        engine::notes::NoteEvent ev {};
        ev.rack = 0;
        ev.track = static_cast<std::uint8_t>(track);
        ev.velocity = 127;
        ev.kind = engine::notes::NoteKind::On;
        ev.source = engine::notes::NoteSource::Pad;
        ev.frame = 0;
        REQUIRE(e->router().push(ev));
    };

    // 1. Track 0: vol == 0 settled (no sidechain/AFS/send/insert FX) is culled cleanly and recovers on vol > 0.
    dsp::retain(dcSample.get());
    e->setSample(0, 0, dcSample.get());
    e->setPlayback(0, 0, loopParams);
    triggerTrack(0);
    e->processBlock();
    e->processBlock();
    REQUIRE(e->voicePool().activeCount() == 1);
    CHECK((e->buffers().activeTracksMask[0] & 1u) != 0u);
    CHECK(mainPeak() > 0.2f);

    auto sp0 = e->mixer().strip(0, 0);
    sp0.volume = 0;
    sp0.send = 0;
    sp0.sendB = 0;
    e->mixer().setStrip(0, 0, sp0, 0);
    for (int b = 0; b < 16; ++b)
        e->processBlock();
    REQUIRE(e->mixer().trackVolumeSettledZeroNoSend(0, 0));
    CHECK(e->voicePool().activeCount() == 0);
    CHECK((e->buffers().activeTracksMask[0] & 1u) == 0u);
    CHECK(e->mixer().trackPeak(0, 0) == 0.0f);

    // Triggering while settled at vol == 0 leaves zero hung voices.
    triggerTrack(0);
    e->processBlock();
    e->processBlock();
    CHECK(e->voicePool().activeCount() == 0);

    // Raising volume back > 0 allows new notes to sound cleanly.
    sp0.volume = 100;
    e->mixer().setStrip(0, 0, sp0, 0);
    triggerTrack(0);
    e->processBlock();
    e->processBlock();
    CHECK(e->voicePool().activeCount() == 1);
    CHECK((e->buffers().activeTracksMask[0] & 1u) != 0u);
    CHECK(mainPeak() > 0.2f);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    e->processBlock();
    e->setSample(0, 0, nullptr);
    REQUIRE(e->voicePool().activeCount() == 0);

    // 2. Exception A: Track 1 at vol == 0 WITH subscribed sidechain ghost tap is NOT culled.
    dsp::retain(dcSample.get());
    e->setSample(0, 1, dcSample.get());
    e->setPlayback(0, 1, loopParams);
    e->setFxSidechain(0, engine::fxbank::insertSlot(2, 0),
                      model::SidechainSource {model::BusKind::Track, 1, model::SidechainTap::PreFader});
    auto sp1 = e->mixer().strip(0, 1);
    sp1.volume = 0;
    sp1.send = 0;
    sp1.sendB = 0;
    e->mixer().setStrip(0, 1, sp1, 0);
    for (int b = 0; b < 16; ++b)
        e->processBlock();
    REQUIRE(e->mixer().trackVolumeSettledZeroNoSend(0, 1));
    REQUIRE(e->sidechainGraph().hasSubscribedTrackTap(0, 1));
    triggerTrack(1);
    for (int b = 0; b < 4; ++b)
        e->processBlock();
    CHECK(e->voicePool().activeCount() == 1);
    CHECK((e->buffers().activeTracksMask[0] & (1u << 1)) != 0u);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    e->processBlock();
    e->setFxSidechain(0, engine::fxbank::insertSlot(2, 0), model::SidechainSource {});
    e->setSample(0, 1, nullptr);

    // 3. Exception B: Track 3 at vol == 0 WITH active pre-fader send is NOT culled.
    dsp::retain(dcSample.get());
    e->setSample(0, 3, dcSample.get());
    e->setPlayback(0, 3, loopParams);
    auto sp3 = e->mixer().strip(0, 3);
    sp3.volume = 0;
    sp3.send = 100;
    sp3.sendB = 0;
    e->mixer().setStrip(0, 3, sp3, 0);
    for (int b = 0; b < 16; ++b)
        e->processBlock();
    CHECK_FALSE(e->mixer().trackVolumeSettledZeroNoSend(0, 3));
    triggerTrack(3);
    for (int b = 0; b < 4; ++b)
        e->processBlock();
    CHECK(e->voicePool().activeCount() == 1);
    CHECK((e->buffers().activeTracksMask[0] & (1u << 3)) != 0u);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    e->processBlock();
    e->setSample(0, 3, nullptr);

    // 4. Exception C: Track 4 at vol == 0 WITH active insert FX is NOT culled.
    const int delayType = fx::typeIndexOf(e->fx().types(fx::SlotKind::Insert), "delay");
    REQUIRE(delayType >= 0);
    dsp::retain(dcSample.get());
    e->setSample(0, 4, dcSample.get());
    e->setPlayback(0, 4, loopParams);
    e->setFxType(0, engine::fxbank::insertSlot(4, 0), delayType);
    auto sp4 = e->mixer().strip(0, 4);
    sp4.volume = 0;
    sp4.send = 0;
    sp4.sendB = 0;
    e->mixer().setStrip(0, 4, sp4, 0);
    for (int b = 0; b < 16; ++b)
        e->processBlock();
    REQUIRE(e->mixer().trackVolumeSettledZeroNoSend(0, 4));
    REQUIRE_FALSE(e->fx().insertIdle(0, 4));
    triggerTrack(4);
    for (int b = 0; b < 4; ++b)
        e->processBlock();
    CHECK(e->voicePool().activeCount() == 1);
    CHECK((e->buffers().activeTracksMask[0] & (1u << 4)) != 0u);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    e->processBlock();
    e->setFxType(0, engine::fxbank::insertSlot(4, 0), -1);
    e->setSample(0, 4, nullptr);
}

TEST_CASE("SSOT: UiFeed.transportSeq increments monotonically on transport commands, no double-bump on Pause/HardStop", "[engine][ssot]")
{
    auto e = makeEngine();

    auto step = [&](int blocks = 2) {
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        for (int i = 0; i < blocks; ++i)
        {
            engine::AudioIO io; io.in = in.data(); io.numIn = 2; io.out = out.data(); io.numOut = Engine::kOutputs; io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt; e->process(io);
        }
        return e->uiFeed();
    };

    auto f = step();
    CHECK(f.transportSeq == 0u);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    f = step();
    const auto s1 = f.transportSeq;
    CHECK(s1 > 0u);
    CHECK(f.playing);

    // Pause is Stop(0) internally but must bump only once.
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Pause, 0.0});
    f = step();
    const auto s2 = f.transportSeq;
    CHECK(s2 == s1 + 1u);
    CHECK_FALSE(f.playing);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::Continue, 0.0});
    f = step();
    const auto s3 = f.transportSeq;
    CHECK(s3 == s2 + 1u);
    CHECK(f.playing);

    e->transport().command(engine::TransportCmd {engine::TransportCmd::Locate, 4.0});
    f = step();
    const auto s4 = f.transportSeq;
    CHECK(s4 == s3 + 1u);

    // HardStop is Stop(2) internally but must bump only once.
    e->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    f = step();
    const auto s5 = f.transportSeq;
    CHECK(s5 == s4 + 1u);
    CHECK_FALSE(f.playing);

    // Monotonic overall.
    CHECK(s1 < s2);
    CHECK(s2 < s3);
    CHECK(s3 < s4);
    CHECK(s4 < s5);
}

TEST_CASE("SSOT: UiFeed.transportSeq increments on scene queue/request switches via bridge", "[engine][ssot]")
{
    auto e = makeEngine();
    engine::bridge::EngineBridge bridge(*e);

    auto step = [&](int blocks = 2) {
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        for (int i = 0; i < blocks; ++i)
        {
            engine::AudioIO io; io.in = in.data(); io.numIn = 2; io.out = out.data(); io.numOut = Engine::kOutputs; io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt; e->process(io);
        }
        bridge.collect();
        return e->uiFeed();
    };

    auto f = step();
    const auto s0 = f.transportSeq;

    REQUIRE(bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 1, 0}));
    f = step();
    const auto s1 = f.transportSeq;
    CHECK(s1 == s0 + 1u);

    REQUIRE(bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::RequestAtPassEnd, 2, 0}));
    f = step();
    const auto s2 = f.transportSeq;
    CHECK(s2 == s1 + 1u);

    {
        engine::bridge::SwitchMsg q {};
        q.op = engine::bridge::SwitchOp::Queue;
        q.scene = 3;
        q.value = 1.0f;
        REQUIRE(bridge.post(q));
    }
    f = step();
    const auto s3 = f.transportSeq;
    CHECK(s3 == s2 + 1u);

    {
        engine::bridge::SwitchMsg r {};
        r.op = engine::bridge::SwitchOp::RequestForScope;
        r.scene = 0;
        r.pattern = 1;
        r.track = 0;
        r.scope = model::PatternScope::Global;
        REQUIRE(bridge.post(r));
    }
    f = step();
    const auto s4 = f.transportSeq;
    CHECK(s4 == s3 + 1u);
}

TEST_CASE("SSOT: publishFeed heardPpq follows effective ppqPerFrame (nudge) not stored bpm", "[engine][ssot]")
{
    auto e = makeEngine();

    e->transport().setTempo(120.0);
    e->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    {
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        for (int i = 0; i < 8; ++i)
        {
            engine::AudioIO io; io.in = in.data(); io.numIn = 2; io.out = out.data(); io.numOut = Engine::kOutputs; io.frames = engine::kBlockFrames;
            base::rt::ScopedRealtimeThread rt; e->process(io);
        }
    }
    const auto before = e->uiFeed();
    REQUIRE(before.playing);
    REQUIRE(before.bpm == Catch::Approx(120.0f));

    // Apply +10% nudge: effective BPM becomes 132 but stored BPM stays 120.
    e->transport().transport().setNudge(+1, 0.10f);
    {
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        engine::AudioIO io; io.in = in.data(); io.numIn = 2; io.out = out.data(); io.numOut = Engine::kOutputs; io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt; e->process(io);
    }
    const auto nudged = e->uiFeed();

    // Stored BPM must remain 120.
    CHECK(nudged.bpm == Catch::Approx(120.0f));

    // heardPpq delta should reflect effective ppqPerFrame (nudge applied), not stored bpm.
    const double sr = e->transport().transport().sampleRate();
    const double effectivePpf = 120.0 * 1.10 / (60.0 * sr); // 132 BPM effective
    const double storedPpf = 120.0 / (60.0 * sr);           // 120 BPM stored
    const double heardDelta = nudged.heardPpq - before.heardPpq;
    const double ppqDelta = nudged.ppq - before.ppq;

    // ppq advanced by effective rate.
    CHECK(ppqDelta == Catch::Approx(effectivePpf * engine::kBlockFrames).margin(1e-9));
    // heardPpq also advanced by effective rate (same lead compensation, so delta matches).
    CHECK(heardDelta == Catch::Approx(effectivePpf * engine::kBlockFrames).margin(1e-9));
    // And it must NOT match the stored-bpm rate.
    CHECK(std::fabs(heardDelta - storedPpf * engine::kBlockFrames) > 1e-9);

    // M-S1-02: heardPpq lead must follow effective ppqPerFrame with explicit output latency.
    const double stepNs = static_cast<double>(engine::kBlockFrames) * 1e9 / sr;
    auto processLatencyBlock = [&](double timeNs) {
        std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, Engine::kOutputs> out {};
        for (int c = 0; c < Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
        std::array<const float*, 2> in {l.data(), r.data()};
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        io.timeNs = static_cast<uint64_t>(timeNs);
        io.outputLatencyFrames = 128;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };
    processLatencyBlock(stepNs);
    const auto leadA = e->uiFeed();
    processLatencyBlock(stepNs * 2.0);
    const auto leadB = e->uiFeed();

    CHECK((leadA.ppq - leadA.heardPpq) == Catch::Approx(128.0 * effectivePpf).margin(1e-6));
    CHECK(std::fabs((leadA.ppq - leadA.heardPpq) - 128.0 * storedPpf) > 1e-4);
    CHECK((leadB.heardPpq - leadA.heardPpq) == Catch::Approx(effectivePpf * engine::kBlockFrames).margin(1e-9));
}
