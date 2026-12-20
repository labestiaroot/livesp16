#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "engine/Block.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/PlaybackParams.h"
#include "engine/voice/TrackVoice.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <thread>

namespace
{
struct BitJobCtx
{
    std::array<std::atomic<int>, 32> visits{};
};

void bitJob(void* ctx, std::uint32_t mask) noexcept
{
    auto* c = static_cast<BitJobCtx*>(ctx);
    for (int bit = 0; bit < 32; ++bit)
    {
        if (((mask >> bit) & 1u) != 0u)
            c->visits[static_cast<std::size_t>(bit)].fetch_add(1, std::memory_order_relaxed);
    }
}
} // namespace

TEST_CASE("ForkJoin chaos: worker thread + disjoint masks", "[chaos][forkjoin]")
{
    engine::parallel::ForkJoin fj;
    std::thread worker([&] { fj.workerLoop(); });
    // Bounded wait for the helper: run() without a worker does both parts on the caller and never forks.
    for (int spin = 0; spin < 1'000'000 && ! fj.hasWorker(); ++spin)
        std::this_thread::yield();
    REQUIRE(fj.hasWorker());

    BitJobCtx ctx;
    for (int run = 0; run < 2000; ++run)
    {
        for (auto& v : ctx.visits)
            v.store(0, std::memory_order_relaxed);

        std::uint32_t maskA = 0;
        std::uint32_t maskB = 0;
        if ((run % 2) == 0)
        {
            // Single-rack style split: disjoint track bitmasks within lower 16 bits.
            maskA = 0x00000055u; // 0101...
            maskB = 0x000000AAu; // 1010...
        }
        else
        {
            // Multi-rack style split across upper/lower halves.
            maskA = 0x0F0F00F0u;
            maskB = 0x00F00F0Fu;
        }

        const std::uint32_t a = maskA;
        const std::uint32_t b = maskB;

        fj.run(&bitJob, &ctx, a, b);

        const std::uint32_t requested = a | b;
        for (int bit = 0; bit < 32; ++bit)
        {
            const int seen = ctx.visits[static_cast<std::size_t>(bit)].load(std::memory_order_relaxed);
            const bool want = ((requested >> bit) & 1u) != 0u;
            if (want)
                REQUIRE(seen == 1);
            else
                REQUIRE(seen == 0);
        }
    }

    CHECK(fj.forks() >= 2000);
    fj.stop();
    worker.join();
}

TEST_CASE("GlobalVoicePool chaos: saturation, cap, deferred reap", "[chaos][forkjoin]")
{
    dsp::SampleBuffer* buf = dsp::allocateSampleBuffer(4096, 1, 44100.0);
    REQUIRE(buf != nullptr);
    float* ch0 = dsp::writableChannel(buf, 0);
    REQUIRE(ch0 != nullptr);
    for (int i = 0; i < static_cast<int>(buf->frames); ++i)
        ch0[static_cast<std::size_t>(i)] = static_cast<float>((i % 127) - 63) / 63.0f;

    engine::voice::GlobalVoicePool pool;
    pool.prepare(44100.0, engine::kBlockFrames);

    engine::voice::PlaybackParams params{};
    params.pitchCents = 0.0f;
    params.region.start = 0;
    params.region.loopStart = 0;
    params.region.length = static_cast<std::int64_t>(buf->frames);
    params.region.loop = false;
    params.region.reverse = false;

    std::array<float, engine::kBlockFrames> l{};
    std::array<float, engine::kBlockFrames> r{};

    for (int block = 0; block < 400; ++block)
    {
        pool.setSoftVoiceCap((block % 2) == 0 ? 48 : 32);
        pool.setDeferredReap(((block / 8) % 2) == 0);
        if ((block % 16) == 0)
            pool.prepare(44100.0, engine::kBlockFrames); // idempotent re-prepare stress

        for (int n = 0; n < 12; ++n)
        {
            const int scene = (block + n) % base::kScenes;
            const int track = (block * 3 + n) % base::kTracks;
            const int choke = (n % 4);
            if ((n % 3) == 0)
            {
                (void)pool.trigger(scene, track, choke, buf, params, 0.0f, 0, 1.0f, 1.0f);
            }
            else if ((n % 3) == 1)
            {
                pool.releaseTrack(scene, track, 0);
            }
            else
            {
                pool.chokeGroup(scene, choke, 0);
            }

            if ((n % 5) == 0)
                pool.cullTrack(scene, track);
        }

        REQUIRE(pool.activeCount() <= 48);

        std::fill(l.begin(), l.end(), 0.0f);
        std::fill(r.begin(), r.end(), 0.0f);
        // Render a deterministic subset of tracks to exercise render + deferred reap.
        for (int track = 0; track < base::kTracks; ++track)
        {
            const int scene = (block + track) % base::kScenes;
            (void)pool.renderTrack(scene, track, l.data(), r.data());
        }

        if (pool.deferredReap())
            pool.reapFinished();

        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            REQUIRE(std::isfinite(l[static_cast<std::size_t>(i)]));
            REQUIRE(std::isfinite(r[static_cast<std::size_t>(i)]));
        }

        REQUIRE(pool.activeCount() <= 48);
    }

    // Full release/cull/reap to silence pool.
    for (int scene = 0; scene < base::kScenes; ++scene)
    {
        for (int track = 0; track < base::kTracks; ++track)
        {
            pool.releaseTrack(scene, track, 0);
            pool.cullTrack(scene, track);
        }
    }
    pool.setDeferredReap(false);
    pool.reapFinished();
    for (int i = 0; i < 8; ++i)
    {
        std::array<float, engine::kBlockFrames> ll{};
        std::array<float, engine::kBlockFrames> rr{};
        for (int scene = 0; scene < base::kScenes; ++scene)
            for (int track = 0; track < base::kTracks; ++track)
                (void)pool.renderTrack(scene, track, ll.data(), rr.data());
        pool.reapFinished();
    }
    // hard reset as final safety to ensure deterministic end state
    pool.hardStop();
    pool.reapFinished();
    CHECK(pool.activeCount() == 0);

    dsp::freeSampleBuffer(buf);
}
