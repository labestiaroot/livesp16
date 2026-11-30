// Step 9 with the fork-join (engine/mix/TrackSlot + engine/parallel/ForkJoin, plan §7.3): sixteen sample tracks
// rendered with a helper thread give the bit-identical buses, track blocks and active mask of the single-threaded
// render (dsp_threads = 1 ≡ dsp_threads = 0), for the default and a custom partition; without a helper the fork-join
// runs both parts itself; a stopped helper hands its part back.
#include "NoteRig.h"

#include "engine/fx/FxSlotBank.h"
#include "engine/mix/TrackSlot.h"
#include "engine/parallel/ForkJoin.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"

#include <catch_amalgamated.hpp>

#include <cmath>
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
