// The analog filter slot (engine/afs/AnalogFilterSlot) in the whole engine: MASTER through the loop (the send carries
// the master, the return replaces MAIN), the pass-through without a loop, a track point that renders while its source
// is silent, the latency measurement over a simulated loop, and the stock settings' mapping (scene image).
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/scene/SceneImage.h"
#include "model/Scene.h"

#include <catch_amalgamated.hpp>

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

std::unique_ptr<Engine> makeEngine(const AfsConfig& afs)
{
    auto e = std::make_unique<Engine>();
    e->prepare({});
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
    const auto of = [](bool on, AfsRouteMode route, int sendMode, int track) {
        model::AfsSettings a;
        a.enabled = on;
        a.routeMode = route;
        a.sendMode = sendMode;
        a.sendTrack = track;
        return engine::scene::afsConfigOf(a);
    };
    CHECK(of(true, AfsRouteMode::Master, 1, 4) == AfsConfig {.active = true, .track = -1});
    CHECK(of(true, AfsRouteMode::Off, 0, -1) == AfsConfig {.active = true, .track = -1});
    CHECK(of(true, AfsRouteMode::Pre, 1, 4) == AfsConfig {.active = true, .track = 4, .postFx = false});
    CHECK(of(false, AfsRouteMode::Post, 0, 4) == AfsConfig {.active = false, .track = 4, .postFx = true});
    CHECK(of(true, AfsRouteMode::Off, 1, 15) == AfsConfig {.active = true, .track = 15, .postFx = true}); // send mode
    CHECK(of(true, AfsRouteMode::Pre, 0, 16) == AfsConfig {.active = true, .track = -1});                // out of range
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
