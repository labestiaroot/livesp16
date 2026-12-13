// The analog filter slot (engine/afs/AnalogFilterSlot) in the whole engine: MASTER through the loop (the send carries
// the master, the return replaces MAIN), the pass-through without a loop, a track point that renders while its source
// is silent, the latency measurement over a simulated loop, and the stock settings' mapping (scene image).
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "model/Scene.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

using engine::AudioIO;
using engine::Engine;
using engine::kBlockFrames;
using engine::afs::AfsConfig;

namespace
{
constexpr float kReturn = 0.125f; // a constant return: the loop's output
float inputAt(std::int64_t f) { return 0.25f * std::sin(0.01f * static_cast<float>(f)) + 0.001f; }

std::unique_ptr<Engine> makeEngine(const AfsConfig& afs, bool board = false)
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig config;
    config.topology.analogLoop = board;
    e->prepare(config);
    engine::scene::SceneImage im; // scene 1 with the analog filter's settings (the slot follows the current scene)
    im.afs = afs;
    e->installScene(im);
    return e;
}

void thru(Engine& e, int track)
{
    e.router().setTrackParam(0, track, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e.router().setTrackParam(0, track, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
}

struct Run
{
    std::vector<float> main, send;
};

// `frames` device frames in periods of `period`: LINE IN = inputAt, the return = kReturn when `loop` (with the FILTER
// SEND port), else no return input and no send port.
Run run(Engine& e, std::int64_t frames, int period, bool loop)
{
    Run out;
    std::vector<float> inL(static_cast<std::size_t>(period)), inR(inL), ret(inL.size(), kReturn);
    std::vector<float> oL(inL.size()), oR(inL.size()), sL(inL.size()), sR(inL.size());
    std::array<const float*, 4> in {inL.data(), inR.data(), ret.data(), ret.data()};
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = oL.data();
    outs[1] = oR.data();
    constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
    if (loop)
    {
        outs[fs] = sL.data();
        outs[fs + 1] = sR.data();
    }
    std::int64_t pos = 0;
    while (pos < frames)
    {
        const int n = static_cast<int>(std::min<std::int64_t>(frames - pos, period));
        for (int i = 0; i < n; ++i)
            inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = inputAt(pos + i);
        AudioIO io;
        io.in = in.data();
        io.numIn = loop ? 4 : 2;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = n;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        out.main.insert(out.main.end(), oL.begin(), oL.begin() + n);
        out.send.insert(out.send.end(), sL.begin(), sL.begin() + n);
        pos += n;
    }
    return out;
}
} // namespace

TEST_CASE("afs.engine: MASTER through the loop: the send carries the master, the return replaces MAIN", "[engine][afs]")
{
    for (int period : {64, 256, 100})
    {
        INFO("period " << period);
        auto e = makeEngine({.active = true, .track = -1});
        thru(*e, 0);
        const auto r = run(*e, 20000, period, true);
        for (std::int64_t f = 8192; f < 20000; ++f)
        {
            REQUIRE(r.main[static_cast<std::size_t>(f)] == kReturn);
            REQUIRE(r.send[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames)); // LINE IN, one block late
        }
        const auto feed = e->uiFeed();
        CHECK(feed.afsLoop);
        CHECK(feed.afsLooping);
        CHECK(e->analogFilter().route() == engine::afs::Route::Master);
    }
}

TEST_CASE("afs.engine: without a loop (no send port, no return) ACTIVE passes the master through", "[engine][afs]")
{
    auto e = makeEngine({.active = true, .track = -1});
    thru(*e, 0);
    const auto r = run(*e, 20000, 256, false);
    for (std::int64_t f = 8192; f < 20000; ++f)
        REQUIRE(r.main[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
    CHECK_FALSE(e->uiFeed().afsLoop);
    CHECK_FALSE(e->uiFeed().afsLooping);
    CHECK(e->analogFilter().active());
}

TEST_CASE("afs.engine: the unit's MASTER goes round the loop too, its inverted return turned back", "[engine][afs]")
{
    auto e = makeEngine({.active = true, .track = -1}, true);
    thru(*e, 0);
    const auto r = run(*e, 20000, 256, true);
    for (std::int64_t f = 8192; f < 20000; ++f)
    {
        REQUIRE(r.main[static_cast<std::size_t>(f)] == -kReturn);
        REQUIRE(r.send[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
    }
    CHECK(e->uiFeed().afsLooping);
    auto t = makeEngine({.active = true, .track = 2, .postFx = true}, true); // a track point the same
    (void) run(*t, 8192, 256, true);
    CHECK(t->uiFeed().afsLooping);
}

TEST_CASE("afs.engine: a track point (POST FX) renders the return while the track's source is silent", "[engine][afs]")
{
    auto e = makeEngine({.active = true, .track = 2, .postFx = true}); // TRACK 3: a sample track without a sample
    const auto r = run(*e, 20000, 256, true);
    for (std::int64_t f = 8192; f < 20000; ++f)
    {
        REQUIRE(r.main[static_cast<std::size_t>(f)] == kReturn); // the track's strip: centre, volume 100 (unity)
        REQUIRE(r.send[static_cast<std::size_t>(f)] == 0.0f);   // the track itself is silent
    }
    CHECK((e->buffers().activeTracks & (1u << 2)) != 0);
    CHECK(e->analogFilter().route() == engine::afs::Route::TrackPostFx);
}

TEST_CASE("afs.engine: a scene switch follows the scene's settings; ACTIVE off is bit-transparent", "[engine][afs]")
{
    auto e = makeEngine({});
    thru(*e, 0);
    const auto r = run(*e, 8192, 256, true);
    for (std::int64_t f = 4096; f < 8192; ++f)
    {
        REQUIRE(r.main[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
        REQUIRE(r.send[static_cast<std::size_t>(f)] == 0.0f);
    }
    CHECK_FALSE(e->uiFeed().afsLooping);
    engine::scene::SceneImage im; // the current scene's settings change: the slot dips to the loop
    im.afs = {.active = true, .track = -1};
    e->installScene(im);
    thru(*e, 0);
    const auto after = run(*e, 8192, 256, true);
    CHECK(after.main.back() == kReturn);
    CHECK(e->uiFeed().afsLooping);
}

TEST_CASE("afs.loop: MEASURE finds the loop's latency (its own plus the engine's input block)", "[engine][afs]")
{
    constexpr int kDelay = 300; // the loop's own latency in frames
    auto e = makeEngine({.active = true, .track = -1});
    std::vector<float> sentL, ret(kBlockFrames), sL(kBlockFrames), sR(kBlockFrames), oL(kBlockFrames), oR(kBlockFrames);
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = oL.data();
    outs[1] = oR.data();
    constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
    outs[fs] = sL.data();
    outs[fs + 1] = sR.data();
    std::array<const float*, 4> in {nullptr, nullptr, ret.data(), ret.data()};
    const auto block = [&] {
        const auto at = static_cast<std::int64_t>(sentL.size());
        for (int i = 0; i < kBlockFrames; ++i) // the return of device frame f is what was sent at f − kDelay
        {
            const std::int64_t src = at + i - kDelay;
            ret[static_cast<std::size_t>(i)] = src >= 0 ? sentL[static_cast<std::size_t>(src)] : 0.0f;
        }
        AudioIO io;
        io.in = in.data();
        io.numIn = 4;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        e->process(io);
        sentL.insert(sentL.end(), sL.begin(), sL.end());
    };
    for (int b = 0; b < 16; ++b)
        block();
    REQUIRE(e->uiFeed().afsLooping);
    e->analogFilter().ping();
    for (int b = 0; b < 400 && e->uiFeed().afsPings == 0; ++b)
        block();
    REQUIRE(e->uiFeed().afsPings == 1);
    CHECK(e->uiFeed().afsLatency == kDelay + kBlockFrames);

    // No return: the measurement fails.
    auto dry = makeEngine({.active = true, .track = -1});
    dry->processBlock();
    dry->analogFilter().ping();
    dry->processBlock();
    CHECK(dry->analogFilter().measuredLatency() == -1);
}

TEST_CASE("afs.scene: the stock DaveSmith settings resolve to the slot's point", "[engine][afs]")
{
    using model::AfsRouteMode;
    using model::AfsTargetKind;
    const auto of = [](bool on, AfsRouteMode route, int sendMode, int track,
                       AfsTargetKind kind = AfsTargetKind::Track, int rack = 0) {
        model::AfsSettings a;
        a.enabled = on;
        a.routeMode = route;
        a.sendMode = sendMode;
        a.sendTrack = track;
        a.targetRack = rack;
        a.targetKind = (route == AfsRouteMode::Master || (kind == AfsTargetKind::Track && track < 0))
                           ? AfsTargetKind::Master
                           : kind;
        return engine::scene::afsConfigOf(a);
    };
    CHECK(of(true, AfsRouteMode::Master, 1, 4) ==
          AfsConfig {.active = true, .track = -1, .postFx = false, .targetKind = AfsTargetKind::Master, .targetRack = 0});
    CHECK(of(true, AfsRouteMode::Off, 0, -1) ==
          AfsConfig {.active = true, .track = -1, .postFx = false, .targetKind = AfsTargetKind::Master, .targetRack = 0});
    CHECK(of(true, AfsRouteMode::Pre, 1, 4) ==
          AfsConfig {.active = true, .track = 4, .postFx = false, .targetKind = AfsTargetKind::Track, .targetRack = 0});
    CHECK(of(false, AfsRouteMode::Post, 0, 4) ==
          AfsConfig {.active = false, .track = 4, .postFx = true, .targetKind = AfsTargetKind::Track, .targetRack = 0});
    CHECK(of(true, AfsRouteMode::Off, 1, 15) ==
          AfsConfig {.active = true, .track = 15, .postFx = true, .targetKind = AfsTargetKind::Track, .targetRack = 0}); // send mode
    CHECK(of(true, AfsRouteMode::Pre, 0, 16) ==
          AfsConfig {.active = true, .track = -1, .postFx = false, .targetKind = AfsTargetKind::Master, .targetRack = 0}); // out of range
    CHECK(of(true, AfsRouteMode::Pre, 0, 4, AfsTargetKind::Rack) ==
          AfsConfig {.active = true, .track = -1, .postFx = false, .targetKind = AfsTargetKind::Rack, .targetRack = 0});
    CHECK(of(true, AfsRouteMode::Post, 0, 4, AfsTargetKind::Rack, 5) ==
          AfsConfig {.active = true, .track = -1, .postFx = true, .targetKind = AfsTargetKind::Rack, .targetRack = 5});
    CHECK(of(true, AfsRouteMode::Pre, 0, 7, AfsTargetKind::Track, 5) ==
          AfsConfig {.active = true, .track = 7, .postFx = false, .targetKind = AfsTargetKind::Track, .targetRack = 5});
    CHECK(of(true, AfsRouteMode::Post, 0, 7, AfsTargetKind::Track, 99) ==
          AfsConfig {.active = true, .track = 7, .postFx = true, .targetKind = AfsTargetKind::Track, .targetRack = 15});
    CHECK(of(true, AfsRouteMode::Pre, 0, 7, AfsTargetKind::Rack, -3) ==
          AfsConfig {.active = true, .track = -1, .postFx = false, .targetKind = AfsTargetKind::Rack, .targetRack = 0});
}

TEST_CASE("afs.loop: setInvertReturn phase-inverts both L and R return buffers (RED-01)", "[engine][afs]")
{
    constexpr float kRetL = 0.125f;
    constexpr float kRetR = -0.375f;
    auto e = makeEngine({.active = true, .track = -1});
    thru(*e, 0);

    std::vector<float> inL(kBlockFrames, 0.25f), inR(kBlockFrames, -0.25f);
    std::vector<float> retL(kBlockFrames, kRetL), retR(kBlockFrames, kRetR);
    std::vector<float> oL(kBlockFrames), oR(kBlockFrames), sL(kBlockFrames), sR(kBlockFrames);
    std::array<const float*, 4> in {inL.data(), inR.data(), retL.data(), retR.data()};
    std::array<float*, Engine::kOutputs> outs {};
    outs[0] = oL.data();
    outs[1] = oR.data();
    constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
    outs[fs] = sL.data();
    outs[fs + 1] = sR.data();

    const auto stepBlock = [&] {
        AudioIO io;
        io.in = in.data();
        io.numIn = 4;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    // Settle any initial loop ramp; default invertReturn is false (+return).
    for (int b = 0; b < 16; ++b)
        stepBlock();
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(oL[static_cast<std::size_t>(i)] == kRetL);
        REQUIRE(oR[static_cast<std::size_t>(i)] == kRetR);
    }

    // Enable 180-degree phase inversion on both return channels.
    e->analogFilter().setInvertReturn(true);
    stepBlock();
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(oL[static_cast<std::size_t>(i)] == -kRetL);
        REQUIRE(oR[static_cast<std::size_t>(i)] == -kRetR);
    }

    // Disabling inversion restores +return.
    e->analogFilter().setInvertReturn(false);
    stepBlock();
    for (int i = 0; i < kBlockFrames; ++i)
    {
        REQUIRE(oL[static_cast<std::size_t>(i)] == kRetL);
        REQUIRE(oR[static_cast<std::size_t>(i)] == kRetR);
    }
}

namespace
{
constexpr int kProphetLoopLatency = 804;
constexpr std::size_t kDelayRingFrames = 2048;

struct InvertingDelayLoopRig
{
    std::unique_ptr<Engine> engine;
    std::array<float, kDelayRingFrames> ringL {}, ringR {};
    std::size_t writeIdx = 0;
    std::int64_t framePos = 0;

    explicit InvertingDelayLoopRig(int latencyFrames = kProphetLoopLatency)
    {
        engine = std::make_unique<Engine>();
        engine::EngineConfig cfg;
        cfg.sampleRate = 44100.0;
        cfg.topology = engine::AudioTopology {
            .outputs = engine::bit(engine::OutPort::Main) | engine::bit(engine::OutPort::FilterSend),
            .inputs = 0x3u,
            .analogLoop = true,
            .invertAnalogReturn = true,
            .analogLoopLatencyFrames = latencyFrames,
        };
        engine->prepare(cfg);
        thru(*engine, 0);
    }

    template <class Gen>
    Run stepBlocks(int blocks, Gen&& gen)
    {
        Run out;
        out.main.reserve(static_cast<std::size_t>(blocks * kBlockFrames));
        out.send.reserve(static_cast<std::size_t>(blocks * kBlockFrames));
        std::array<float, kBlockFrames> inL {}, inR {}, retL {}, retR {}, oL {}, oR {}, sL {}, sR {};
        std::array<const float*, 4> in {inL.data(), inR.data(), retL.data(), retR.data()};
        std::array<float*, Engine::kOutputs> outs {};
        outs[0] = oL.data();
        outs[1] = oR.data();
        constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
        outs[fs] = sL.data();
        outs[fs + 1] = sR.data();

        for (int b = 0; b < blocks; ++b)
        {
            const std::size_t readBase =
                (writeIdx + kDelayRingFrames - static_cast<std::size_t>(kProphetLoopLatency)) % kDelayRingFrames;
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const float x = gen(framePos + i);
                inL[static_cast<std::size_t>(i)] = x;
                inR[static_cast<std::size_t>(i)] = x;
                // Simulated Prophet-6 loop: 804-frame round-trip delay + 180-degree phase inversion.
                const std::size_t idx = (readBase + static_cast<std::size_t>(i)) % kDelayRingFrames;
                retL[static_cast<std::size_t>(i)] = -ringL[idx];
                retR[static_cast<std::size_t>(i)] = -ringR[idx];
            }
            AudioIO io;
            io.in = in.data();
            io.numIn = 4;
            io.out = outs.data();
            io.numOut = Engine::kOutputs;
            io.frames = kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                engine->process(io);
            }
            for (int i = 0; i < kBlockFrames; ++i)
            {
                const std::size_t wIdx = (writeIdx + static_cast<std::size_t>(i)) % kDelayRingFrames;
                ringL[wIdx] = sL[static_cast<std::size_t>(i)];
                ringR[wIdx] = sR[static_cast<std::size_t>(i)];
            }
            writeIdx = (writeIdx + kBlockFrames) % kDelayRingFrames;
            framePos += kBlockFrames;
            out.main.insert(out.main.end(), oL.begin(), oL.end());
            out.send.insert(out.send.end(), sL.begin(), sL.end());
        }
        return out;
    }
};

float blockRms(const std::vector<float>& buf, int block)
{
    double sumSq = 0.0;
    const std::size_t base = static_cast<std::size_t>(block * kBlockFrames);
    for (int i = 0; i < kBlockFrames; ++i)
    {
        const double v = static_cast<double>(buf[base + static_cast<std::size_t>(i)]);
        sumSq += v * v;
    }
    return static_cast<float>(std::sqrt(sumSq / static_cast<double>(kBlockFrames)));
}

float maxSampleStep(const std::vector<float>& buf, float prevSample)
{
    float maxStep = 0.0f;
    float prev = prevSample;
    for (float y : buf)
    {
        maxStep = std::max(maxStep, std::fabs(y - prev));
        prev = y;
    }
    return maxStep;
}
} // namespace

TEST_CASE("afs.crossfade: primed ACTIVE OFF -> ON -> OFF with 804-frame inverting loop has no dropout or click",
          "[engine][afs]")
{
    constexpr float kTwoPi = 6.28318530717958647692f;
    const auto sine100 = [](std::int64_t f) {
        return 0.25f * std::sin(kTwoPi * 100.0f / 44100.0f * static_cast<float>(f));
    };

    InvertingDelayLoopRig rig;
    REQUIRE(rig.engine->analogFilter().loopLatencyFrames() == kProphetLoopLatency);

    // Warm up with ACTIVE off to establish steady-state dry signal and measure clean slope / RMS bounds.
    const auto warmup = rig.stepBlocks(20, sine100);
    float cleanMinRms = 1.0f;
    for (int b = 4; b < 20; ++b)
        cleanMinRms = std::min(cleanMinRms, blockRms(warmup.main, b));
    REQUIRE(cleanMinRms > 0.05f);
    const std::vector<float> cleanTail(warmup.main.begin() + 4 * kBlockFrames, warmup.main.end());
    const float cleanMaxStep = maxSampleStep(cleanTail, warmup.main[static_cast<std::size_t>(4 * kBlockFrames - 1)]);
    REQUIRE(cleanMaxStep > 0.0f);
    REQUIRE(cleanMaxStep < 0.005f);

    // 1. Toggle OFF -> ON: 16 Prime blocks + 4 CrossfadeIn blocks + 4 steady ON blocks.
    rig.engine->analogFilter().setConfig({.active = true, .track = -1});
    CHECK(rig.engine->analogFilter().crossfading());
    CHECK(rig.engine->analogFilter().priming());

    const auto engage = rig.stepBlocks(24, sine100);
    for (int b = 0; b < 24; ++b)
    {
        INFO("engage block " << b);
        CHECK(blockRms(engage.main, b) >= 0.5f * cleanMinRms);
    }
    const float engageMaxStep = maxSampleStep(engage.main, warmup.main.back());
    CHECK(engageMaxStep <= 1.5f * cleanMaxStep + 1e-4f);

    // FilterSend ramps smoothly in over the first 128 samples of Prime without an impulse jump.
    float prevGain = 0.0f;
    const std::int64_t engageStartFrame = 20 * kBlockFrames;
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float dry = sine100(engageStartFrame + i - kBlockFrames);
        if (std::fabs(dry) > 0.05f)
        {
            const float g = engage.send[static_cast<std::size_t>(i)] / dry;
            CHECK(g >= prevGain - 1e-4f);
            CHECK(g <= 1.0f + 1e-4f);
            prevGain = g;
        }
    }
    CHECK(prevGain > 0.85f);
    CHECK(rig.engine->analogFilter().active());
    CHECK(rig.engine->analogFilter().looping());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().dipping());

    // 2. Toggle ON -> OFF: 4 CrossfadeOut blocks + settle + steady OFF blocks.
    rig.engine->analogFilter().setConfig({.active = false, .track = -1});
    CHECK(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().priming());

    const auto bypass = rig.stepBlocks(10, sine100);
    for (int b = 0; b < 10; ++b)
    {
        INFO("bypass block " << b);
        CHECK(blockRms(bypass.main, b) >= 0.5f * cleanMinRms);
    }
    const float bypassMaxStep = maxSampleStep(bypass.main, engage.main.back());
    CHECK(bypassMaxStep <= 1.5f * cleanMaxStep + 1e-4f);

    // FilterSend ramps smoothly to 0 during the first 128 samples of CrossfadeOut and remains 0 afterwards.
    const std::int64_t bypassStartFrame = (20 + 24) * kBlockFrames;
    float prevOutGain = 1.0f;
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float dry = sine100(bypassStartFrame + i - kBlockFrames);
        if (std::fabs(dry) > 0.05f)
        {
            const float g = bypass.send[static_cast<std::size_t>(i)] / dry;
            CHECK(g <= prevOutGain + 1e-4f);
            CHECK(g >= -1e-4f);
            prevOutGain = g;
        }
    }
    for (std::size_t i = engine::afs::ExternalLoop::kSendFade; i < bypass.send.size(); ++i)
        CHECK(bypass.send[i] == 0.0f);

    CHECK_FALSE(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().dipping());
}

TEST_CASE("afs.crossfade: FilterSend exact ramp and rapid mid-prime ON -> OFF reversal stays dry without dipping",
          "[engine][afs]")
{
    constexpr float kLevel = 0.25f;
    const auto dc = [](std::int64_t) { return kLevel; };

    InvertingDelayLoopRig rig;
    const auto warm = rig.stepBlocks(4, dc);
    REQUIRE(warm.main.back() == kLevel);

    // Engage: verify exact monotonic FilterSend fade-in (1/128 .. 128/128) and flat dry main during Prime + CrossfadeIn.
    rig.engine->analogFilter().setConfig({.active = true, .track = -1});
    const auto primeHead = rig.stepBlocks(2, dc);
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float expectedSend = kLevel * static_cast<float>(i + 1) / 128.0f;
        CHECK(primeHead.send[static_cast<std::size_t>(i)] == Catch::Approx(expectedSend).margin(1e-6f));
        CHECK(primeHead.main[static_cast<std::size_t>(i)] == kLevel);
    }

    const auto finishEngage = rig.stepBlocks(20, dc);
    for (float y : finishEngage.main)
        CHECK(y == Catch::Approx(kLevel).margin(1e-5f));
    CHECK(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());

    // Bypass: FilterSend ramps monotonically down (127/128 .. 0) over 128 samples before sent_ clears.
    rig.engine->analogFilter().setConfig({.active = false, .track = -1});
    const auto bypass = rig.stepBlocks(6, dc);
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float expectedSend = kLevel * static_cast<float>(127 - i) / 128.0f;
        CHECK(bypass.send[static_cast<std::size_t>(i)] == Catch::Approx(expectedSend).margin(1e-6f));
    }
    for (std::size_t i = engine::afs::ExternalLoop::kSendFade; i < bypass.send.size(); ++i)
        CHECK(bypass.send[i] == 0.0f);
    for (float y : bypass.main)
        CHECK(y == Catch::Approx(kLevel).margin(1e-5f));
    CHECK_FALSE(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());

    // Rapid reversal mid-prime: OFF -> ON, run 4 blocks (still priming), then ON -> OFF mid-prime.
    rig.engine->analogFilter().setConfig({.active = true, .track = -1});
    const auto midPrime = rig.stepBlocks(4, dc);
    REQUIRE(rig.engine->analogFilter().priming());
    REQUIRE_FALSE(rig.engine->analogFilter().active());
    for (float y : midPrime.main)
        CHECK(y == kLevel);

    rig.engine->analogFilter().setConfig({.active = false, .track = -1});
    CHECK(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().priming());

    const auto reversed = rig.stepBlocks(6, dc);
    for (float y : reversed.main)
        CHECK(y == kLevel); // wet weight stayed 0: output remains dry and uninterrupted
    for (int i = 0; i < engine::afs::ExternalLoop::kSendFade; ++i)
    {
        const float expectedSend = kLevel * static_cast<float>(127 - i) / 128.0f;
        CHECK(reversed.send[static_cast<std::size_t>(i)] == Catch::Approx(expectedSend).margin(1e-6f));
    }
    for (std::size_t i = engine::afs::ExternalLoop::kSendFade; i < reversed.send.size(); ++i)
        CHECK(reversed.send[i] == 0.0f);
    CHECK_FALSE(rig.engine->analogFilter().active());
    CHECK_FALSE(rig.engine->analogFilter().crossfading());
    CHECK_FALSE(rig.engine->analogFilter().dipping());
}

TEST_CASE("afs.multirack: Master/Rack/Track targets, keepAliveRacksMask, single-owner exclusivity & RED-01",
          "[engine][afs][multirack][MR-01.2][MR-03.2]")
{
    auto e = makeEngine({.active = false, .track = -1});
    e->analogFilter().setInvertReturn(true); // RED-01: hardware return is 180-deg inverted

    // Activate Thru on Track (4, 9) and Rack 6 Track 0 so both Racks participate concurrently.
    e->router().setTrackParam(4, 9, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e->router().setTrackParam(4, 9, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    e->sources().setRackType(4, 9, model::TrackType::Thru);
    e->sources().setRackInput(4, 9, model::input::kCodeLine);
    e->router().setTrackParam(6, 0, engine::notes::TrackField::Type, static_cast<float>(model::TrackType::Thru));
    e->router().setTrackParam(6, 0, engine::notes::TrackField::Input, static_cast<float>(model::input::kCodeLine));
    e->sources().setRackType(6, 0, model::TrackType::Thru);
    e->sources().setRackInput(6, 0, model::input::kCodeLine);

    std::array<float, kBlockFrames> inL {}, inR {}, retL {}, retR {};
    std::array<float, kBlockFrames> oL {}, oR {}, sL {}, sR {};
    inL.fill(0.20f);
    inR.fill(0.20f);
    retL.fill(-0.125f); // inverted hardware return -> +0.125f after RED-01 negation
    retR.fill(-0.125f);

    const auto stepLoop = [&] {
        std::array<const float*, 4> in {inL.data(), inR.data(), retL.data(), retR.data()};
        std::array<float*, Engine::kOutputs> outs {};
        outs[0] = oL.data();
        outs[1] = oR.data();
        constexpr int fs = 2 * static_cast<int>(engine::OutPort::FilterSend);
        outs[fs] = sL.data();
        outs[fs + 1] = sR.data();
        AudioIO io;
        io.in = in.data();
        io.numIn = 4;
        io.out = outs.data();
        io.numOut = Engine::kOutputs;
        io.frames = kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e->process(io);
    };

    // 1. Target = Rack 6 (PostFx): keepAliveRacksMask() lights ONLY bit 6; single-owner return replaces Rack 6.
    {
        base::rt::ScopedRealtimeThread rt;
        e->analogFilter().setTarget(model::AfsTargetKind::Rack, 6, -1, true, true);
    }
    for (int b = 0; b < 8; ++b)
        stepLoop();
    CHECK(e->analogFilter().targetKind() == model::AfsTargetKind::Rack);
    CHECK(e->analogFilter().targetRack() == 6);
    CHECK(e->analogFilter().looping());
    CHECK(e->analogFilter().keepAliveRacksMask() == (1u << 6));
    CHECK(e->analogFilter().keepAliveMask(6) == 0u);
    CHECK(e->analogFilter().keepAliveMask(4) == 0u);
    // Dry Rack 4 (0.20) + Rack 6 (AFS +0.125) -> 0.325f; verify RED-01 positive return polarity.
    CHECK(oL[kBlockFrames - 1] == Catch::Approx(0.20f + 0.125f).margin(1e-4f));

    // 2. Switch single owner to Track (4, 9) PreFx: Rack 6 drops out of keepAliveRacksMask, bit 4 lights,
    //    and keepAliveMask(4) == (1u << 9) (<= 1 active AFS owner).
    {
        base::rt::ScopedRealtimeThread rt;
        e->analogFilter().setTarget(model::AfsTargetKind::Track, 4, 9, true, false);
    }
    for (int b = 0; b < 8; ++b)
        stepLoop();
    CHECK(e->analogFilter().targetKind() == model::AfsTargetKind::Track);
    CHECK(e->analogFilter().targetRack() == 4);
    CHECK(e->analogFilter().track() == 9);
    CHECK(e->analogFilter().keepAliveRacksMask() == (1u << 4));
    CHECK(e->analogFilter().keepAliveMask(4) == (1u << 9));
    CHECK(e->analogFilter().keepAliveMask(6) == 0u);
    CHECK(oL[kBlockFrames - 1] == Catch::Approx(0.125f + 0.20f).margin(1e-4f));

    // 3. Switch to Master: keepAliveRacksMask() clears completely and MAIN receives inverted return (+0.125f).
    {
        base::rt::ScopedRealtimeThread rt;
        e->analogFilter().setTarget(model::AfsTargetKind::Master, 0, -1, true, false);
    }
    for (int b = 0; b < 8; ++b)
        stepLoop();
    CHECK(e->analogFilter().targetKind() == model::AfsTargetKind::Master);
    CHECK(e->analogFilter().keepAliveRacksMask() == 0u);
    CHECK(oL[kBlockFrames - 1] == Catch::Approx(0.125f).margin(1e-4f));
}

TEST_CASE("afs.minimal_delay.prime_blocks_and_wet_ramp: 804 frames prime for 16 blocks then 256-sample wet 0->1",
          "[engine][afs][minimal-delay]")
{
    STATIC_REQUIRE(engine::afs::AnalogFilterSlot::primeBlocksForLatency(804) == 16);
    CHECK(engine::afs::AnalogFilterSlot::primeBlocksForLatency(0) == 3);
    CHECK(engine::afs::AnalogFilterSlot::primeBlocksForLatency(64) == 4);

    engine::afs::AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(804);
    alignas(16) std::array<float, engine::kBlockFrames> ret {};
    ret.fill(0.1f);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = -1});
    }
    CHECK(slot.priming());
    CHECK(slot.crossfading());
    CHECK_FALSE(slot.active());
    CHECK(slot.wetGain() == 0.0f);

    for (int b = 0; b < 16; ++b)
    {
        float wet = -1.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, ret.data(), ret.data());
            wet = slot.wetGain();
            slot.endBlock();
        }
        CHECK(wet == 0.0f);
    }
    const float expected[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    for (int b = 0; b < 4; ++b)
    {
        float wet = -1.0f;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, ret.data(), ret.data());
            wet = slot.wetGain();
            slot.endBlock();
        }
        CHECK(wet == Catch::Approx(expected[static_cast<std::size_t>(b)]).margin(1e-6f));
    }
    // CrossfadeIn reaches full wet at the end of the 4th In block; completion is
    // latched at the next block boundary (cur_ = target_, xf_ = None).
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
    }
    CHECK_FALSE(slot.priming());
    CHECK_FALSE(slot.crossfading());
    CHECK(slot.active());
    CHECK(slot.looping());
}

TEST_CASE("afs.minimal_delay.vol_zero_culled_keepalive: fader 0 with AFS track target still renders return",
          "[engine][afs][minimal-delay]")
{
    // With an AFS track target, fader 0 must not cull the return tail.
    auto e = makeEngine({.active = true, .track = 2, .postFx = true});
    {
        engine::mix::StripParams p {};
        p.volume = 0;
        p.pan = 0;
        p.send = 0;
        e->mixer().setStrip(0, 2, p, 0);
    }
    const auto r = run(*e, 20000, 256, true);
    // Track fader 0 scales the track's post-AFS contribution to main to 0
    // (Mixer::stripTrackCell applies the fader after runTrackFxAndAfs), but
    // Engine::volZeroCulled must NOT cull the AFS track route: the slot still
    // renders (keep-alive) instead of being skipped.
    for (std::int64_t f = 8192; f < 20000; ++f)
        REQUIRE(r.main[static_cast<std::size_t>(f)] == 0.0f);
    CHECK((e->buffers().activeTracks & (1u << 2)) != 0u);
    CHECK(e->analogFilter().keepAliveMask(0) == (1u << 2));
    CHECK(e->analogFilter().keepAliveRacksMask() == (1u << 0));

    // Without AFS, the same fader-0 silent track stays culled.
    // Route LINE IN via track 0 so MAIN carries the bit-transparent master;
    // track 2 itself stays silent (no sample) with fader 0 and must stay culled.
    auto d = makeEngine({.active = false, .track = -1});
    thru(*d, 0);
    {
        engine::mix::StripParams p {};
        p.volume = 0;
        p.pan = 0;
        p.send = 0;
        d->mixer().setStrip(0, 2, p, 0);
    }
    const auto rd = run(*d, 8192, 256, true);
    for (std::int64_t f = 4096; f < 8192; ++f)
        REQUIRE(rd.main[static_cast<std::size_t>(f)] == inputAt(f - kBlockFrames));
    CHECK((d->buffers().activeTracks & (1u << 2)) == 0u);
    CHECK(d->analogFilter().keepAliveMask(0) == 0u);
}

TEST_CASE("afs.minimal_delay.zero_forced_track_pdc: dry tracks stay sample-accurate relative to the AFS track",
          "[engine][afs][minimal-delay]")
{
    engine::afs::AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(804);
    alignas(16) std::array<float, engine::kBlockFrames> ret {};
    ret.fill(0.3f);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    // Settle Prime (16) + In (4) to steady ACTIVE looping.
    for (int b = 0; b < 20; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
    }
    REQUIRE(slot.active());
    REQUIRE(slot.looping());
    REQUIRE_FALSE(slot.crossfading());
    REQUIRE_FALSE(slot.dipping());

    // Dry non-target track passes through bit-identically: no PDC delay line inserted.
    alignas(16) std::array<float, engine::kBlockFrames> dryL {}, dryR {};
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        dryL[static_cast<std::size_t>(i)] = 0.01f * static_cast<float>(i + 1);
        dryR[static_cast<std::size_t>(i)] = -0.01f * static_cast<float>(i + 1);
    }
    alignas(16) std::array<float, engine::kBlockFrames> outL = dryL, outR = dryR;
    {
        base::rt::ScopedRealtimeThread rt;
        slot.processAt(engine::afs::Route::TrackPostFx, 0, 5, outL.data(), outR.data());
    }
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        CHECK(outL[static_cast<std::size_t>(i)] == dryL[static_cast<std::size_t>(i)]);
        CHECK(outR[static_cast<std::size_t>(i)] == dryR[static_cast<std::size_t>(i)]);
    }

    // Target track return replaces the path in place with the current return block.
    alignas(16) std::array<float, engine::kBlockFrames> tgtL {}, tgtR {};
    tgtL.fill(0.0f);
    tgtR.fill(0.0f);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.processAt(engine::afs::Route::TrackPostFx, 0, 2, tgtL.data(), tgtR.data());
        slot.endBlock();
    }
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        CHECK(tgtL[static_cast<std::size_t>(i)] == 0.3f);
        CHECK(tgtR[static_cast<std::size_t>(i)] == 0.3f);
    }
}

TEST_CASE("afs.minimal_delay.ping_fails_during_prime_in_out_dip", "[engine][afs][minimal-delay]")
{
    engine::afs::AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(804);
    alignas(16) std::array<float, engine::kBlockFrames> ret {};
    ret.fill(0.1f);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
        slot.setConfig({.active = true, .track = -1});
    }
    REQUIRE(slot.priming());

    // Prime: ping fails cleanly.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.ping();
    }
    CHECK(slot.measuredLatency() == -1);
    CHECK(slot.loop().pingCount() == 1u);
    CHECK_FALSE(slot.loop().pinging());

    // In: step into CrossfadeIn, ping still fails.
    for (int b = 0; b < 16; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        CHECK_FALSE(slot.priming());
        slot.ping();
        CHECK(slot.measuredLatency() == -1);
        CHECK(slot.loop().pingCount() == 2u);
        CHECK_FALSE(slot.loop().pinging());
        slot.endBlock();
    }

    // Out: toggle off, ping during CrossfadeOut fails.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = false, .track = -1});
    }
    REQUIRE(slot.crossfading());
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.ping();
        CHECK(slot.measuredLatency() == -1);
        CHECK(slot.loop().pingCount() == 3u);
        CHECK_FALSE(slot.loop().pinging());
        slot.endBlock();
    }

    // Dip: point change with the loop present dips; ping during Down/Up fails.
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 8; ++b)
        {
            slot.beginBlock(true, ret.data(), ret.data());
            slot.endBlock();
        }
        slot.setLoopLatencyFrames(804);
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        CHECK(slot.dipActive());
        slot.ping();
        CHECK(slot.measuredLatency() == -1);
        CHECK(slot.loop().pingCount() == 4u);
        CHECK_FALSE(slot.loop().pinging());
        slot.endBlock();
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        CHECK(slot.dipActive());
        slot.ping();
        CHECK(slot.measuredLatency() == -1);
        CHECK(slot.loop().pingCount() == 5u);
        CHECK_FALSE(slot.loop().pinging());
        slot.endBlock();
    }
}

TEST_CASE("afs.minimal_delay.keepalive_during_dip: keepAliveRacksMask stays active across Dip Down and Up",
          "[engine][afs][minimal-delay]")
{
    engine::afs::AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(804);
    alignas(16) std::array<float, engine::kBlockFrames> ret {};
    ret.fill(0.1f);
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    for (int b = 0; b < 20; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, ret.data(), ret.data());
        slot.endBlock();
    }
    REQUIRE(slot.active());
    REQUIRE(slot.keepAliveRacksMask() == (1u << 0));

    // Point change triggers the AFS-006 dip across old and new paths.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 3, .postFx = true});
    }
    bool sawDown = false;
    bool sawUp = false;
    for (int b = 0; b < 8; ++b)
    {
        // Capture RT state with plain bools inside the RT scope; all Catch2
        // stringification (INFO/CHECK) stays outside to avoid operator new on
        // the real-time thread.
        bool dipActive = false;
        bool dipping = false;
        bool keepNonZero = false;
        bool rackBit = false;
        bool stillDip = false;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, ret.data(), ret.data());
            dipActive = slot.dipActive();
            dipping = slot.dipping();
            keepNonZero = slot.keepAliveRacksMask() != 0u;
            rackBit = (slot.keepAliveRacksMask() & (1u << 0)) != 0u;
            if (dipping)
                sawDown = true;
            else
                sawUp = true;
            slot.endBlock();
            stillDip = slot.dipActive();
        }
        INFO("dip block " << b);
        // kDipSamples=128 Down (blocks 0,1) + 128 Up (blocks 2,3) completes at
        // block 4: dipActive is false on the completion block, but keep-alive
        // must persist across the dip and after it.
        if (b < 4)
            CHECK(dipActive);
        else
            CHECK_FALSE(dipActive);
        CHECK(keepNonZero);
        CHECK(rackBit);
        if (! stillDip)
            break;
    }
    CHECK(sawDown);
    CHECK(sawUp);
}
