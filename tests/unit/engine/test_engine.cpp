// The engine skeleton (engine/Engine, plan §5.1): the period adapter (any period, inputs exactly one block late),
// a THRU track end to end (input stage → source → strip → master → output router → the logical MAIN port), the
// transport advancing through the block, the real-time contract, and dsp_threads = 1 ≡ dsp_threads = 0 on the
// whole engine.
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/scene/SceneImage.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Project.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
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
    CHECK((e->mixer().audibleMask() & 1u) != 0u);
    CHECK(renderLinePeak(6) > 0.1f);

    // Switch to Scene 1 via EngineBridge -> activateScene(1) -> mixer_.setScene(1, 0) mutes Scene 1 audio.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 1, 0}));
    const float scene1MutedPeak = renderLinePeak(6);
    REQUIRE(e->currentScene() == 1);
    CHECK((e->mixer().audibleMask() & 1u) == 0u);
    CHECK(scene1MutedPeak == 0.0f);

    // Switch back to Scene 0 -> audio resumes; then unmute Scene 1 and switch to Scene 1 -> audio plays.
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 0, 0}));
    CHECK(renderLinePeak(6) > 0.1f);
    REQUIRE(e->currentScene() == 0);

    proj.scenes[1].tracks[0].mute = false;
    {
        const auto im1 = engine::scene::buildSceneImage(proj, 1, e->fx());
        base::rt::ScopedRealtimeThread rt;
        e->installScene(*im1);
    }
    REQUIRE(bridge.post(engine::bridge::SwitchMsg {engine::bridge::SwitchOp::Request, 1, 0}));
    const float scene1UnmutedPeak = renderLinePeak(6);
    REQUIRE(e->currentScene() == 1);
    CHECK((e->mixer().audibleMask() & 1u) != 0u);
    CHECK(scene1UnmutedPeak > 0.1f);
}
