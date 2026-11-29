// Step 9 with the fork-join (engine/mix/TrackSlot + engine/parallel/ForkJoin, plan §7.3): sixteen sample tracks
// rendered with a helper thread give the bit-identical buses, track blocks and active mask of the single-threaded
// render (dsp_threads = 1 ≡ dsp_threads = 0), for the default and a custom partition; without a helper the fork-join
// runs both parts itself; a stopped helper hands its part back.
#include "NoteRig.h"

#include "engine/mix/TrackSlot.h"
#include "engine/parallel/ForkJoin.h"

#include <catch_amalgamated.hpp>

#include <cstring>
#include <thread>

using engine::mix::TrackSlots;
using engine::parallel::ForkJoin;
using notetest::Rig;

namespace
{
std::vector<float> noise(int frames, std::uint32_t seed)
{
    std::vector<float> v(static_cast<std::size_t>(frames));
    for (auto& x : v)
    {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        x = 0.5f * (static_cast<float>(seed >> 8) / 8388608.0f - 1.0f);
    }
    return v;
}

struct Side
{
    std::unique_ptr<Rig> rig = notetest::makeRig();
    std::unique_ptr<engine::BlockBuffers> b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks {};
    TrackSlots slots;

    explicit Side(const voicetest::TestBuffer& buf)
    {
        slots.attach(&rig->sources, nullptr, &rig->mixer);
        for (int t = 0; t < engine::kTracks; ++t)
        {
            rig->src(t).setSample(buf.get());
            engine::mix::StripParams p;
            p.volume = static_cast<std::uint8_t>(60 + 4 * t);
            p.pan = static_cast<std::int8_t>(8 * t - 60);
            p.send = static_cast<std::uint8_t>(t % 4 == 0 ? 40 : 0);
            rig->mixer.setStrip(0, t, p, 0);
        }
    }
    void block(int index)
    {
        // The same notes on both sides: a few tracks start in every block, at different frames and velocities.
        for (int t = 0; t < engine::kTracks; ++t)
            if ((t + index) % 5 == 0)
                rig->router.push(Rig::event(t, engine::notes::NoteKind::On, (t * 7 + index) % engine::kBlockFrames,
                                            engine::notes::NoteSource::Sequencer, 40 + (t * 5) % 80));
        base::rt::ScopedRealtimeThread rt;
        rig->router.process();
        slots.process(*b, hooks);
    }
};

bool same(const void* a, const void* b, std::size_t n) { return std::memcmp(a, b, n) == 0; }
} // namespace

TEST_CASE("forkjoin.tracks: a helper thread renders bit-identically to one thread", "[engine][forkjoin]")
{
    voicetest::TestBuffer buf(noise(200000, 0x9E3779B9u), noise(200000, 0x7F4A7C15u));
    Side one(buf), two(buf);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    two.slots.setForkJoin(&fj);

    for (int block = 0; block < 200; ++block)
    {
        if (block == 100)
            two.slots.setHelperTracks(0b1010'0110'1001'0101u); // an uneven partition
        one.block(block);
        two.block(block);
        INFO("block " << block);
        REQUIRE(one.b->activeTracks == two.b->activeTracks);
        REQUIRE(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
        REQUIRE(one.rig->mixer.sendBusUsed() == two.rig->mixer.sendBusUsed());
        if (one.rig->mixer.sendBusUsed())
            REQUIRE(same(&one.b->sendBus, &two.b->sendBus, sizeof one.b->sendBus));
        for (int t = 0; t < engine::kTracks; ++t)
            if (((one.b->activeTracks >> t) & 1u) != 0)
                REQUIRE(same(&one.b->track[static_cast<std::size_t>(t)], &two.b->track[static_cast<std::size_t>(t)],
                             sizeof(engine::StereoBlock)));
    }
    CHECK(one.b->activeTracks != 0);
    CHECK(fj.forks() == 200);

    fj.stop();
    helper.join();
    CHECK_FALSE(fj.hasWorker());
    // Stopped: both parts run on the caller.
    one.block(200);
    two.block(200);
    CHECK(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
    CHECK(fj.forks() == 200);
}

TEST_CASE("forkjoin.run: without a helper both parts run on the caller; an empty part does not fork",
          "[engine][forkjoin]")
{
    ForkJoin fj;
    std::uint32_t seen = 0;
    auto job = [](void* ctx, std::uint32_t mask) noexcept { *static_cast<std::uint32_t*>(ctx) |= mask; };
    fj.run(job, &seen, 0x00FFu, 0xFF00u);
    CHECK(seen == 0xFFFFu);
    CHECK(fj.forks() == 0);

    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    std::atomic<std::uint32_t> got {0};
    auto job2 = [](void* ctx, std::uint32_t mask) noexcept {
        static_cast<std::atomic<std::uint32_t>*>(ctx)->fetch_or(mask);
    };
    fj.run(job2, &got, 0x000Fu, 0); // nothing for the helper
    CHECK(fj.forks() == 0);
    for (int i = 0; i < 1000; ++i)
        fj.run(job2, &got, 0x000Fu, 0x00F0u);
    CHECK(got.load() == 0x00FFu);
    CHECK(fj.forks() == 1000);
    fj.stop();
    helper.join();
}
