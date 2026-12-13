// Step 9 with the fork-join (engine/mix/TrackSlot + engine/parallel/ForkJoin, plan §7.3): sixteen sample tracks
// rendered with a helper thread give the bit-identical buses, track blocks and active mask of the single-threaded
// render (dsp_threads = 1 ≡ dsp_threads = 0), for the default and a custom partition; without a helper the fork-join
// runs both parts itself; a stopped helper hands its part back.
#include "NoteRig.h"

#include "base/Limits.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/mix/TrackSlot.h"
#include "engine/parallel/ForkJoin.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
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

TEST_CASE("forkjoin.tracks.fx_tails: helper thread is bit-identical across multi-track audio and active FX tails",
          "[engine][forkjoin][fx]")
{
    voicetest::TestBuffer shortHit(noise(256, 0xCAFEBABEu), noise(256, 0x12345678u));

    struct FxSide
    {
        std::unique_ptr<Rig> rig = notetest::makeRig();
        engine::fxbank::FxSlotBank fx;
        std::unique_ptr<engine::BlockBuffers> b = std::make_unique<engine::BlockBuffers>();
        engine::mix::Hooks hooks {};
        TrackSlots slots;

        explicit FxSide(const voicetest::TestBuffer& buf)
        {
            const auto& reg = fx::EffectRegistry::builtin();
            fx.build(reg, fx::allFeatureFlags(reg));
            fx.prepare(voicetest::kRate, engine::kBlockFrames);
            slots.attach(&rig->sources, &fx, &rig->mixer);

            const auto types = fx.types(fx::SlotKind::Insert);
            const int delayIdx = fx::typeIndexOf(types, "delay");
            const int reverbIdx = fx::typeIndexOf(types, "reverb");
            REQUIRE(delayIdx >= 0);
            REQUIRE(reverbIdx >= 0);

            auto configureFx = [&](int slot, int typeIdx, std::string_view id) {
                fx.setType(slot, typeIdx);
                if (const auto* set = fx::effectParams(id, fx::kSlotInsert))
                    for (const auto& d : set->params)
                    {
                        float v = d.defInsert;
                        if (d.key == "mix" || d.key == "feedback" || d.key == "decay")
                            v = 0.65f;
                        else if (d.key == "time")
                            v = 0.2f;
                        fx.setKnob(slot, typeIdx, d.k, v);
                    }
            };

            // Active tracks across both default partitions (0..7 and 8..15), with stateful FX tails.
            for (int t : {1, 2, 5, 9, 11, 14})
            {
                rig->src(t).setSample(buf.get());
                engine::mix::StripParams p;
                p.volume = static_cast<std::uint8_t>(80 + 2 * t);
                p.pan = static_cast<std::int8_t>(4 * t - 30);
                p.send = static_cast<std::uint8_t>(t % 2 == 0 ? 50 : 20);
                rig->mixer.setStrip(0, t, p, 0);
                if (t == 2 || t == 11)
                    configureFx(engine::fxbank::insertSlot(t, 0), delayIdx, "delay");
                if (t == 5 || t == 14)
                    configureFx(engine::fxbank::insertSlot(t, 1), reverbIdx, "reverb");
            }
        }

        void step(bool trigger)
        {
            if (trigger)
            {
                for (int t : {1, 2, 5, 9, 11, 14})
                    rig->router.push(Rig::event(t, engine::notes::NoteKind::On, (t * 3) % engine::kBlockFrames,
                                                engine::notes::NoteSource::Sequencer, 100));
            }
            ::fx::ProcessContext pc {voicetest::kRate, 120.0, true, 0u, {}, 0u};
            pc.triggerOffset.fill(-1);
            base::rt::ScopedRealtimeThread rt;
            rig->router.process();
            fx.beginBlock(pc, false);
            fx.fillHooks(hooks);
            slots.process(*b, hooks);
        }
    };

    FxSide single(shortHit);
    FxSide dual(shortHit);

    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    dual.slots.setForkJoin(&fj);

    int activeTailBlocks = 0;
    float maxTailPeak = 0.0f;

    // Blocks 0..3: trigger & active sample playback; blocks 4..79: sample finished, FX tails ring on silence.
    for (int block = 0; block < 80; ++block)
    {
        if (block == 40)
            dual.slots.setHelperTracks(0b0101'1010'0011'1100u);
        const bool trig = block == 0;
        single.step(trig);
        dual.step(trig);

        INFO("block " << block);
        REQUIRE(single.b->activeTracks == dual.b->activeTracks);
        REQUIRE(same(&single.b->mainBus, &dual.b->mainBus, sizeof single.b->mainBus));
        REQUIRE(single.rig->mixer.sendBusUsed() == dual.rig->mixer.sendBusUsed());
        if (single.rig->mixer.sendBusUsed())
            REQUIRE(same(&single.b->sendBus, &dual.b->sendBus, sizeof single.b->sendBus));
        for (int t = 0; t < engine::kTracks; ++t)
            if (((single.b->activeTracks >> t) & 1u) != 0)
                REQUIRE(same(&single.b->track[static_cast<std::size_t>(t)],
                             &dual.b->track[static_cast<std::size_t>(t)], sizeof(engine::StereoBlock)));

        if (block >= 12 && single.b->activeTracks != 0)
        {
            ++activeTailBlocks;
            for (int i = 0; i < engine::kBlockFrames; ++i)
            {
                maxTailPeak = std::max(maxTailPeak, std::fabs(single.b->mainBus.l[i]));
                maxTailPeak = std::max(maxTailPeak, std::fabs(single.b->mainBus.r[i]));
            }
        }
    }

    CHECK(activeTailBlocks > 20);
    CHECK(maxTailPeak > 1e-4f);
    CHECK(fj.forks() == 80);

    fj.stop();
    helper.join();
}

TEST_CASE("forkjoin.partition: computeHelperPartition balances active tracks and handles bounds",
          "[engine][forkjoin][partition]")
{
    using engine::mix::computeHelperPartition;

    // Empty and all-zero costs never wake the helper.
    CHECK(computeHelperPartition({}) == 0u);
    const std::array<std::uint16_t, engine::kTracks> zeros {};
    CHECK(computeHelperPartition(zeros) == 0u);

    // Single active track returns 0 regardless of track index or cost.
    for (std::size_t idx : {std::size_t {0}, std::size_t {5}, std::size_t {15}})
    {
        std::array<std::uint16_t, engine::kTracks> solo {};
        solo[idx] = 75u;
        CHECK(computeHelperPartition(solo) == 0u);
    }

    // Two+ active tracks restricted to low indices 0..7 are still partitioned across core and helper.
    {
        std::array<std::uint16_t, engine::kTracks> lowPair {};
        lowPair[0] = 10u;
        lowPair[1] = 10u;
        CHECK(computeHelperPartition(lowPair) == (1u << 1));

        std::array<std::uint16_t, engine::kTracks> lowEight {};
        for (std::size_t i = 0; i < 8; ++i)
            lowEight[i] = 10u;
        const std::uint32_t mask = computeHelperPartition(lowEight);
        CHECK(mask == 0b1010'1010u);
        CHECK((mask & ~0xFFu) == 0u);
    }

    // Weighted asymmetric costs: [40, 12, 12, 12] puts heavy 40 on core and all three 12s on helper (40 vs 36).
    {
        const std::array<std::uint16_t, 4> heavyFirst {40u, 12u, 12u, 12u};
        CHECK(computeHelperPartition(heavyFirst) == ((1u << 1) | (1u << 2) | (1u << 3)));

        // Heavy track at a higher index still goes to core first, lower tracks balance onto helper.
        const std::array<std::uint16_t, 6> heavyLast {12u, 12u, 12u, 0u, 0u, 40u};
        CHECK(computeHelperPartition(heavyLast) == ((1u << 0) | (1u << 1) | (1u << 2)));
    }

    // Tie-breaking determinism across all 16 tracks.
    {
        std::array<std::uint16_t, engine::kTracks> tied {};
        for (std::size_t i = 0; i < engine::kTracks; ++i)
            tied[i] = (i % 2 == 0) ? 20u : 10u;
        const std::uint32_t first = computeHelperPartition(tied);
        const std::uint32_t second = computeHelperPartition(tied);
        CHECK(first == second);
        // Sorted order: even indices (0,2,4,6,8,10,12,14) cost 20 -> helper gets 2,6,10,14 (odd positions in sorted list);
        // odd indices (1,3,5,7,9,11,13,15) cost 10 -> helper gets 3,7,11,15.
        constexpr std::uint32_t kExpected =
            (1u << 2) | (1u << 3) | (1u << 6) | (1u << 7) | (1u << 10) | (1u << 11) | (1u << 14) | (1u << 15);
        CHECK(first == kExpected);
    }

    // > 32 track length is bounded cleanly to 32 tracks without out-of-bounds access.
    {
        std::array<std::uint16_t, 40> oversized {};
        oversized[33] = 100u;
        oversized[38] = 200u;
        CHECK(computeHelperPartition(oversized) == 0u);

        oversized[2] = 15u;
        oversized[5] = 15u;
        CHECK(computeHelperPartition(oversized) == (1u << 5));
    }
}

TEST_CASE("forkjoin.tracks: attached worker with helper == 0u runs all tracks safely on audio thread",
          "[engine][forkjoin][partition]")
{
    voicetest::TestBuffer buf(noise(20000, 0x13579BDFu), noise(20000, 0x2468ACE0u));
    Side one(buf), two(buf);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    two.slots.setForkJoin(&fj);
    two.slots.setHelperTracks(0u);
    REQUIRE(two.slots.helperTracks() == 0u);

    for (int block = 0; block < 24; ++block)
    {
        one.block(block);
        two.block(block);
        REQUIRE(one.b->activeTracks == two.b->activeTracks);
        REQUIRE(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
    }
    CHECK(one.b->activeTracks != 0u);
    CHECK(fj.forks() == 0u);

    fj.stop();
    helper.join();
}

TEST_CASE("forkjoin.rack_partition: computeRackHelperPartition handles 0, 1, and asymmetric rack costs",
          "[engine][forkjoin][partition][rack]")
{
    using engine::mix::computeRackHelperPartition;

    CHECK(computeRackHelperPartition({}) == 0u);
    const std::array<std::uint16_t, engine::kRackBuses> zeros {};
    CHECK(computeRackHelperPartition(zeros) == 0u);

    for (std::size_t idx : {std::size_t {0}, std::size_t {7}, std::size_t {15}})
    {
        std::array<std::uint16_t, engine::kRackBuses> solo {};
        solo[idx] = 42u;
        CHECK(computeRackHelperPartition(solo) == 0u);
    }

    // Asymmetric 16-rack costs: Rack 0 heavy (60), Racks 1..15 = 4 (sum 60) -> Rack 0 on core, Racks 1..15 on helper.
    {
        std::array<std::uint16_t, engine::kRackBuses> asym {};
        asym[0] = 60u;
        for (std::size_t r = 1; r < engine::kRackBuses; ++r)
            asym[r] = 4u;
        const std::uint32_t mask = computeRackHelperPartition(asym);
        CHECK(mask == 0xFFFEu);
        CHECK(computeRackHelperPartition(asym) == mask);
    }

    // Sparse asymmetric racks with inactive gaps: inactive racks never appear in helper mask.
    {
        std::array<std::uint16_t, engine::kRackBuses> sparse {};
        sparse[1] = 20u;
        sparse[4] = 10u;
        sparse[9] = 10u;
        sparse[14] = 5u;
        const std::uint32_t mask = computeRackHelperPartition(sparse);
        const std::uint32_t activeMask = (1u << 1) | (1u << 4) | (1u << 9) | (1u << 14);
        CHECK((mask & ~activeMask) == 0u);
        CHECK(mask != 0u);
        CHECK(mask != activeMask);
    }
}

TEST_CASE("forkjoin.twl_1000_blocks: 1000-block asymmetric 16-track and 16-rack ForkJoin matches single-thread bit-for-bit",
          "[engine][forkjoin][rack]")
{
    voicetest::TestBuffer buf(noise(4096, 0xA5A55A5Au), noise(4096, 0x3C3CC3C3u));

    struct TwoLayerSide
    {
        std::unique_ptr<Rig> rig = notetest::makeRig();
        engine::fxbank::FxSlotBank fx;
        std::unique_ptr<engine::BlockBuffers> b = std::make_unique<engine::BlockBuffers>();
        engine::mix::Hooks hooks {};
        TrackSlots slots;
        std::array<std::uint16_t, engine::kTracks> trackCosts {};

        explicit TwoLayerSide(const voicetest::TestBuffer& sample)
        {
            const auto& reg = fx::EffectRegistry::builtin();
            fx.build(reg, fx::allFeatureFlags(reg));
            fx.prepare(voicetest::kRate, engine::kBlockFrames);
            slots.attach(&rig->sources, &fx, &rig->mixer);

            const auto types = fx.types(fx::SlotKind::Insert);
            const int delayIdx = fx::typeIndexOf(types, "delay");
            const int reverbIdx = fx::typeIndexOf(types, "reverb");
            REQUIRE(delayIdx >= 0);
            REQUIRE(reverbIdx >= 0);

            auto configureFx = [&](int slot, int typeIdx, std::string_view id) {
                fx.setType(slot, typeIdx);
                if (const auto* set = fx::effectParams(id, fx::kSlotInsert))
                    for (const auto& d : set->params)
                    {
                        float v = d.defInsert;
                        if (d.key == "mix" || d.key == "feedback" || d.key == "decay")
                            v = 0.55f;
                        fx.setKnob(slot, typeIdx, d.k, v);
                    }
            };

            for (int t = 0; t < engine::kTracks; ++t)
            {
                rig->src(t).setSample(sample.get());
                engine::mix::StripParams p;
                p.volume = static_cast<std::uint8_t>(75 + (t * 3) % 45);
                p.pan = static_cast<std::int8_t>((t * 9) % 121 - 60);
                p.send = static_cast<std::uint8_t>(t % 3 == 0 ? 48 : 0);
                rig->mixer.setStrip(0, t, p, 0);
                rig->mixer.setTrackRackBus(0, t, t);

                engine::mix::RackBusParams rp;
                rp.volume = static_cast<std::uint8_t>(85 + (t * 2) % 30);
                rp.pan = static_cast<std::int8_t>(t % 2 == 0 ? -16 : 16);
                rp.send = static_cast<std::uint8_t>(t % 4 == 0 ? 60 : 0);
                rig->mixer.setRackBus(0, t, rp, 0);

                trackCosts[static_cast<std::size_t>(t)] = static_cast<std::uint16_t>(2u);
                if (t == 0 || t == 4 || t == 8)
                {
                    configureFx(engine::fxbank::insertSlot(t, 0), delayIdx, "delay");
                    trackCosts[static_cast<std::size_t>(t)] = static_cast<std::uint16_t>(10u);
                }
                if (t == 1 || t == 12)
                {
                    configureFx(engine::fxbank::insertSlot(t, 1), reverbIdx, "reverb");
                    trackCosts[static_cast<std::size_t>(t)] = static_cast<std::uint16_t>(12u);
                }
            }
            rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);
            slots.setHelperTracks(engine::mix::computeHelperPartition(trackCosts));
        }

        void step(int blockIdx)
        {
            for (int t = 0; t < engine::kTracks; ++t)
            {
                if ((blockIdx + t) % 8 == 0)
                    rig->router.push(Rig::event(t, engine::notes::NoteKind::On, (blockIdx + t * 5) % engine::kBlockFrames,
                                                engine::notes::NoteSource::Sequencer, 90 + (t % 30)));
            }
            ::fx::ProcessContext pc {voicetest::kRate, 120.0, true, 0u, {}, 0u};
            pc.triggerOffset.fill(-1);
            base::rt::ScopedRealtimeThread rt;
            rig->router.process();
            fx.beginBlock(pc, blockIdx == 0);
            fx.fillHooks(hooks);
            slots.process(*b, hooks);
            rig->mixer.processRacks(*b, hooks, slots.forkJoin());
            rig->mixer.processSend(*b, hooks);
            rig->mixer.processMaster(*b, hooks);
        }
    };

    TwoLayerSide single(buf);
    TwoLayerSide dual(buf);

    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();
    dual.slots.setForkJoin(&fj);

    for (int blk = 0; blk < 1000; ++blk)
    {
        if (blk == 333)
            dual.slots.setHelperTracks(0b1100'1010'0101'0011u);
        if (blk == 666)
            dual.slots.setHelperTracks(engine::mix::computeHelperPartition(dual.trackCosts));

        single.step(blk);
        dual.step(blk);

        INFO("block " << blk);
        REQUIRE(single.b->activeTracks == dual.b->activeTracks);
        REQUIRE(single.b->activeRacksMask == dual.b->activeRacksMask);
        REQUIRE(same(&single.b->mainBus, &dual.b->mainBus, sizeof(engine::StereoBlock)));
        REQUIRE(same(&single.b->master, &dual.b->master, sizeof(engine::StereoBlock)));
        REQUIRE(single.rig->mixer.sendBusUsed() == dual.rig->mixer.sendBusUsed());
        if (single.rig->mixer.sendBusUsed())
            REQUIRE(same(&single.b->sendBus, &dual.b->sendBus, sizeof(engine::StereoBlock)));
        for (int t = 0; t < engine::kTracks; ++t)
        {
            if (((single.b->activeTracks >> t) & 1u) != 0)
                REQUIRE(same(&single.b->track[static_cast<std::size_t>(t)],
                             &dual.b->track[static_cast<std::size_t>(t)], sizeof(engine::StereoBlock)));
        }
        for (int r = 0; r < base::kRackBuses; ++r)
        {
            if (((single.b->activeRacksMask >> r) & 1u) != 0)
                REQUIRE(same(&single.b->rackBus[static_cast<std::size_t>(r)],
                             &dual.b->rackBus[static_cast<std::size_t>(r)], sizeof(engine::StereoBlock)));
        }
    }

    CHECK(single.b->activeTracks == 0xFFFFu);
    CHECK(single.b->activeRacksMask == 0xFFFFu);
    CHECK(fj.forks() >= 1000u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    fj.stop();
    helper.join();
}

TEST_CASE("track_slots.awake_mask_and_sanitization: awakeMask skips sleeping tracks and sanitizes NaN/denormals",
          "[engine][idle]")
{
    std::vector<float> hostile(512, 0.25f);
    hostile[2] = 1e-35f;
    hostile[3] = std::numeric_limits<float>::quiet_NaN();
    hostile[4] = std::numeric_limits<float>::infinity();
    voicetest::TestBuffer buf(hostile);

    auto rig = notetest::makeRig();
    auto b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks {};
    TrackSlots slots;
    slots.attach(&rig->sources, nullptr, &rig->mixer);
    rig->src(0).setSample(buf.get());
    rig->src(1).setSample(buf.get());

    rig->router.push(Rig::event(0, engine::notes::NoteKind::On, 0, engine::notes::NoteSource::Sequencer, 127));
    rig->router.push(Rig::event(1, engine::notes::NoteKind::On, 0, engine::notes::NoteSource::Sequencer, 127));
    {
        base::rt::ScopedRealtimeThread rt;
        rig->router.process();
        // Put track 1 to sleep via awakeMask while keeping track 0 awake.
        slots.setAwakeMask(1u << 0);
        slots.process(*b, hooks);
    }

    CHECK((b->activeTracks & (1u << 0)) != 0u);
    CHECK((b->activeTracks & (1u << 1)) == 0u);
    for (int f = 0; f < engine::kBlockFrames; ++f)
    {
        CHECK(std::isfinite(b->mainBus.l[f]));
        CHECK(std::isfinite(b->mainBus.r[f]));
    }
    CHECK(b->mainBus.l[2] == 0.0f);
    CHECK(b->mainBus.l[3] == 0.0f);
    CHECK(b->mainBus.l[4] == 0.0f);
    CHECK(b->mainBus.l[10] == Catch::Approx(0.25f).margin(1e-6f));
}

TEST_CASE("forkjoin.partition.trivial_cost_floors_below_kMinForkCost_kMinHelperCost_stay_inline",
          "[engine][forkjoin][partition][fast-skip]")
{
    using engine::mix::computeFlatTrackPartition;
    using engine::mix::computeHelperPartition;
    using engine::mix::kMinForkCost;
    using engine::mix::kMinHelperCost;

    STATIC_REQUIRE(kMinForkCost == 6u);
    STATIC_REQUIRE(kMinHelperCost == 3u);

    // Total load below kMinForkCost never wakes the helper.
    {
        const std::array<std::uint16_t, 4> tiny {1u, 1u, 0u, 0u};
        CHECK(computeHelperPartition(tiny) == 0u);
        const std::array<std::uint16_t, 2> pair2 {2u, 2u};
        CHECK(computeHelperPartition(pair2) == 0u);
    }
    // Helper load below kMinHelperCost stays inline even when the total reaches kMinForkCost.
    {
        const std::array<std::uint16_t, 2> unbalanced {10u, 1u};
        CHECK(computeHelperPartition(unbalanced) == 0u);
        const std::array<std::uint16_t, 3> helper2 {8u, 2u, 0u};
        CHECK(computeHelperPartition(helper2) == 0u);
    }
    // Loads at or above both floors still partition across core and helper.
    {
        const std::array<std::uint16_t, 2> pair10 {10u, 10u};
        CHECK(computeHelperPartition(pair10) == (1u << 1));
        const std::array<std::uint16_t, 3> balanced {4u, 4u, 4u};
        CHECK(computeHelperPartition(balanced) != 0u);
    }
    // Flattened (rack, track) partition floors trivial work to the core.
    {
        std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> trivial {};
        trivial[0][0] = 2u;
        trivial[1][0] = 2u;
        const auto flatTiny = computeFlatTrackPartition(0x3u, trivial);
        CHECK(flatTiny.helperCount == 0u);
        CHECK(flatTiny.coreCount == 2u);
        CHECK(flatTiny.helperLoad == 0u);

        std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> heavy {};
        heavy[0][0] = 10u;
        heavy[1][0] = 10u;
        const auto flatHeavy = computeFlatTrackPartition(0x3u, heavy);
        CHECK(flatHeavy.helperCount == 1u);
        CHECK(flatHeavy.coreCount == 1u);
    }
}

TEST_CASE("forkjoin.fast_skip.trivial_loads_run_inline_with_skipped_and_bit_identical_output",
          "[engine][forkjoin][fast-skip]")
{
    voicetest::TestBuffer buf(noise(20000, 0x13579BDFu), noise(20000, 0x2468ACE0u));
    Side one(buf), two(buf);
    ForkJoin fj;
    std::thread helper([&] { fj.workerLoop(); });
    while (! fj.hasWorker())
        std::this_thread::yield();

    // Trivial load: helper mask forced to zero stays below kMinForkCost/kMinHelperCost.
    two.slots.setForkJoin(&fj);
    two.slots.setHelperTracks(0u);
    REQUIRE(two.slots.helperTracks() == 0u);

    const std::uint64_t forksBefore = fj.forks();
    const std::uint64_t skipsBefore = fj.skippedWorkers();

    for (int block = 0; block < 24; ++block)
    {
        one.block(block);
        two.block(block);
        INFO("block " << block);
        REQUIRE(one.b->activeTracks == two.b->activeTracks);
        REQUIRE(same(&one.b->mainBus, &two.b->mainBus, sizeof one.b->mainBus));
    }
    CHECK(one.b->activeTracks != 0u);
    CHECK(fj.forks() == forksBefore);
    CHECK(fj.skippedWorkers() == skipsBefore + 24u);

    fj.stop();
    helper.join();
}
