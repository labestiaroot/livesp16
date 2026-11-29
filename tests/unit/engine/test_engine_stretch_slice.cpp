// MASTER TEMPO and SLICE through the whole engine and its bridge (ported from v1 test_stretch_engine and
// test_slice_engine): a sample installed per (scene, track) with TIME STRETCH = MASTER TEMPO plays at the transport
// tempo at its own pitch, a backend change is installed at a block start; the slice table travels as an install per
// scene × track, swaps in at a block start and retires the old one, and SLICE pad hits play the selected track's paged
// slice. Every block renders under the real-time contract.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

using engine::Engine;
using engine::bridge::ControlId;
using engine::bridge::EngineBridge;
using engine::bridge::InstallKind;
using params::ParamId;

namespace
{
struct Out
{
    std::vector<float> l, r;
};

Out render(Engine& e, int frames, int period)
{
    Out o;
    std::vector<float> inL(static_cast<std::size_t>(period)), inR(static_cast<std::size_t>(period));
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(static_cast<std::size_t>(period)));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in {inL.data(), inR.data()};
    while (frames > 0)
    {
        const int n = std::min(frames, period);
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = n;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        o.l.insert(o.l.end(), bufs[0].begin(), bufs[0].begin() + n);
        o.r.insert(o.r.end(), bufs[1].begin(), bufs[1].begin() + n);
        frames -= n;
    }
    return o;
}

float peak(const std::vector<float>& x)
{
    float p = 0.0f;
    for (float v : x)
        p = std::max(p, std::fabs(v));
    return p;
}

long lastAbove(const std::vector<float>& x, float level)
{
    for (std::size_t i = x.size(); i-- > 0;)
        if (std::fabs(x[i]) > level)
            return static_cast<long>(i);
    return -1;
}

engine::notes::LiveNote pad(int p, int track)
{
    engine::notes::LiveNote n;
    n.pad = static_cast<std::int8_t>(p);
    n.track = static_cast<std::uint8_t>(track);
    n.velocity = 127;
    return n;
}

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

std::unique_ptr<model::slice::SliceTable> grid(int count, int window, std::int64_t frames)
{
    auto t = std::make_unique<model::slice::SliceTable>();
    t->slices = count;
    t->window = window;
    t->frames = frames;
    for (int i = 0; i <= count; ++i)
        t->points[static_cast<std::size_t>(i)] = frames * i / count;
    return t;
}
} // namespace

TEST_CASE("engine.stretch: a MASTER TEMPO pad hit follows the transport tempo at its own pitch", "[engine][stretch]")
{
    voicetest::TestBuffer buf(voicetest::sine(44100, 440.0, voicetest::kRate, 0.5f)); // 1 s at "120 BPM"
    {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        {
            EngineBridge b(*e);
            REQUIRE(b.installSample(0, 0, buf.get()));
            REQUIRE(b.setParam(ParamId::PlaybackStretch, trackScope(0, 0), 2.0f)); // MASTER TEMPO
            REQUIRE(b.setParam(ParamId::ProjectTempo, base::Scope::project(), 60.0f));
            e->stretchBank().setSampleTempo(0, 0, 120.0f);
            render(*e, 1024, 256);
            REQUIRE(b.postNote(pad(0, 0)));
            const auto out = render(*e, 3 * 44100, 256);
            CHECK(peak(out.l) > 0.1f);
            CHECK(std::fabs(voicetest::frequency(out.l, 4410, 80000) - 440.0) <= 1.0);
            const long end = lastAbove(out.l, 0.02f);
            INFO("end " << end);
            CHECK(std::fabs(static_cast<double>(end) - 88200.0) <= 1800.0); // 2 s (the release adds a little)

            // A backend change: built on this thread, installed by the audio thread at its next block.
            REQUIRE(e->stretchBank().select("pvoc"));
            REQUIRE(b.postNote(pad(0, 0)));
            const auto again = render(*e, 8192, 256);
            CHECK(e->stretchBank().installedName() == "pvoc");
            CHECK(e->sources().sample(0).voice().stretching());
            CHECK(std::fabs(voicetest::frequency(again.l, 2048, 8192) - 440.0) <= 2.0);
            e->stretchBank().collect();
            REQUIRE(b.installSample(0, 0, nullptr));
            render(*e, 16384, 256);
        }
    }
    CHECK(buf.refs() == 0);
}

TEST_CASE("engine.stretch: priming is granted in track order, the same with the fork-join", "[engine][stretch]")
{
    voicetest::TestBuffer buf(voicetest::sine(44100, 330.0, voicetest::kRate, 0.25f));
    auto run = [&](bool forkJoin) {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig {});
        engine::parallel::ForkJoin fj;
        std::thread helper;
        if (forkJoin)
        {
            helper = std::thread([&] { fj.workerLoop(); });
            e->setForkJoin(&fj);
        }
        std::vector<float> l;
        {
            EngineBridge b(*e);
            for (int t = 0; t < base::kTracks; ++t)
            {
                REQUIRE(b.installSample(0, t, buf.get()));
                REQUIRE(b.setParam(ParamId::PlaybackStretch, trackScope(0, t), 2.0f));
                e->stretchBank().setSampleTempo(0, t, 120.0f);
            }
            REQUIRE(b.setParam(ParamId::ProjectTempo, base::Scope::project(), 90.0f));
            render(*e, 256, 64);
            for (int t = base::kTracks; t-- > 0;) // all 16 in one block: 2 prime per block, the rest wait
                REQUIRE(b.postNote(pad(t, t)));
            l = render(*e, 64 * 16, 64).l;
            int stretching = 0;
            for (int t = 0; t < base::kTracks; ++t)
                stretching += e->sources().sample(t).voice().stretching() ? 1 : 0;
            CHECK(stretching == base::kTracks);
            REQUIRE(b.postNote(pad(0, 0)));
            const auto more = render(*e, 2048, 64).l;
            l.insert(l.end(), more.begin(), more.end());
            for (int t = 0; t < base::kTracks; ++t)
                REQUIRE(b.installSample(0, t, nullptr));
            render(*e, 4096, 64);
        }
        if (forkJoin)
        {
            e->setForkJoin(nullptr);
            fj.stop();
            helper.join();
        }
        return l;
    };
    const auto serial = run(false);
    const auto parallel = run(true);
    REQUIRE(serial.size() == parallel.size());
    CHECK(peak(serial) > 0.05f);
    CHECK(std::equal(serial.begin(), serial.end(), parallel.begin()));
    CHECK(buf.refs() == 0);
}

TEST_CASE("engine.slice: the table swaps in at a block start; SLICE pad hits play the paged slice", "[engine][slice]")
{
    constexpr int frames = 64 * 256; // 64 slices of 256 frames
    voicetest::TestBuffer buf(voicetest::sine(frames, 330.0, voicetest::kRate, 0.5f));
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    {
        EngineBridge b(*e);
        REQUIRE(b.installSample(0, 2, buf.get()));
        REQUIRE(b.control(ControlId::SelectedTrack, 0.0f, false, 2));
        REQUIRE(b.control(ControlId::PadMode, static_cast<float>(engine::notes::PadMode::Slice)));
        auto t64 = grid(64, 1, frames);
        const auto* table = t64.get();
        REQUIRE(b.install(InstallKind::SliceMap, 0, 2, std::move(t64)));
        CHECK(e->sliceMap(0, 2) == nullptr); // nothing before the next block
        render(*e, 64, 64);
        CHECK(e->sliceMap(0, 2) == table);

        REQUIRE(b.postNote(pad(3, 3))); // pad 4 → slice 16·1 + 3 = slice 20
        render(*e, 128, 64);
        const auto& src = e->sources().sample(2);
        CHECK(src.playingSlice() == 19);
        CHECK(src.voice().position() >= 19 * 256);
        CHECK(src.voice().position() < 20 * 256);
        CHECK_FALSE(e->sources().sample(3).voice().active()); // the pad's own track stays silent
        render(*e, 512, 64);
        CHECK_FALSE(src.voice().mainActive()); // the slice ended at its end (256 frames)

        // A re-slice: the new table replaces the old one at the next block start; the old one retires.
        auto t8 = grid(8, 0, frames);
        const auto* next = t8.get();
        REQUIRE(b.install(InstallKind::SliceMap, 0, 2, std::move(t8)));
        render(*e, 64, 64);
        CHECK(e->sliceMap(0, 2) == next);
        render(*e, 256, 64);
        CHECK(b.collect() == 1); // the 64-slice table
        REQUIRE(b.postNote(pad(12, 12))); // pad 13: an 8-slice grid has none
        render(*e, 128, 64);
        CHECK_FALSE(src.voice().active());
        REQUIRE(b.postNote(pad(7, 7))); // pad 8 = slice 8 of 8
        render(*e, 128, 64);
        CHECK(src.playingSlice() == 7);
        CHECK(src.voice().position() >= 7 * frames / 8);
        REQUIRE(b.installSample(0, 2, nullptr));
        render(*e, 1024, 64);
    }
    e.reset();
    CHECK(buf.refs() == 0);
}

TEST_CASE("engine.slice: each scene × track has its own table, applied with its scene", "[engine][slice]")
{
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    EngineBridge b(*e);
    auto t = grid(32, 0, 1000);
    const auto* other = t.get();
    REQUIRE(b.install(InstallKind::SliceMap, 5, 0, std::move(t)));
    render(*e, 64, 64);
    CHECK(e->sliceMap(5, 0) == other);
    CHECK(e->sliceMap(0, 0) == nullptr);
}
