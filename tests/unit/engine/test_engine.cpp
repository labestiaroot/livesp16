// The engine skeleton (engine/Engine, plan §5.1): the period adapter (any period, inputs exactly one block late),
// a THRU track end to end (input stage → source → strip → master → output router → the logical MAIN port), the
// transport advancing through the block, the real-time contract, and dsp_threads = 1 ≡ dsp_threads = 0 on the
// whole engine.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"

#include <catch_amalgamated.hpp>

#include <cmath>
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
