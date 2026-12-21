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

struct VoiceRenderCtx
{
    engine::voice::GlobalVoicePool* pool = nullptr;
    std::array<std::array<float, engine::kBlockFrames>, 16> outL{};
    std::array<std::array<float, engine::kBlockFrames>, 16> outR{};
    std::array<bool, 16> rendered{};
};

void voiceRenderJob(void* ctx, std::uint32_t mask) noexcept
{
    auto* c = static_cast<VoiceRenderCtx*>(ctx);
    for (int bit = 0; bit < 16; ++bit)
    {
        if (((mask >> bit) & 1u) == 0u)
            continue;
        const int scene = bit < 8 ? 0 : 1;
        const int track = bit < 8 ? bit : (bit - 8);
        auto& l = c->outL[static_cast<std::size_t>(bit)];
        auto& r = c->outR[static_cast<std::size_t>(bit)];
        l.fill(0.0f);
        r.fill(0.0f);
        c->rendered[static_cast<std::size_t>(bit)] = c->pool->renderTrack(scene, track, l.data(), r.data());
    }
}

struct WorkerGuard
{
    engine::parallel::ForkJoin& fj;
    std::thread& worker;
    ~WorkerGuard()
    {
        fj.stop();
        if (worker.joinable())
            worker.join();
    }
};

struct SampleBufferGuard
{
    dsp::SampleBuffer* buf = nullptr;
    ~SampleBufferGuard()
    {
        if (buf != nullptr)
            dsp::freeSampleBuffer(buf);
    }
};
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

    // Full release and natural drain to silence pool (no hardStop() masking voice leaks).
    for (int scene = 0; scene < base::kScenes; ++scene)
        for (int track = 0; track < base::kTracks; ++track)
            pool.releaseTrack(scene, track, 0);
    pool.setDeferredReap(false);
    pool.reapFinished();
    for (int i = 0; i < 16; ++i)
    {
        std::array<float, engine::kBlockFrames> ll{};
        std::array<float, engine::kBlockFrames> rr{};
        for (int scene = 0; scene < base::kScenes; ++scene)
            for (int track = 0; track < base::kTracks; ++track)
                (void)pool.renderTrack(scene, track, ll.data(), rr.data());
        pool.reapFinished();
    }
    CHECK(pool.activeCount() == 0);
    CHECK_FALSE(pool.hasActiveStealTails());

    dsp::freeSampleBuffer(buf);
}

TEST_CASE("GlobalVoicePool chaos: concurrent ForkJoin renderTrack with deferred reap", "[chaos][forkjoin]")
{
    SampleBufferGuard shortGuard{dsp::allocateSampleBuffer(192, 1, 44100.0)};
    SampleBufferGuard longGuard{dsp::allocateSampleBuffer(1024, 1, 44100.0)};
    REQUIRE(shortGuard.buf != nullptr);
    REQUIRE(longGuard.buf != nullptr);

    float* shortCh = dsp::writableChannel(shortGuard.buf, 0);
    float* longCh = dsp::writableChannel(longGuard.buf, 0);
    REQUIRE(shortCh != nullptr);
    REQUIRE(longCh != nullptr);
    for (std::int64_t i = 0; i < shortGuard.buf->frames; ++i)
        shortCh[static_cast<std::size_t>(i)] = static_cast<float>(static_cast<int>(i % 63) - 31) / 31.0f;
    for (std::int64_t i = 0; i < longGuard.buf->frames; ++i)
        longCh[static_cast<std::size_t>(i)] = static_cast<float>(static_cast<int>(i % 127) - 63) / 63.0f;

    engine::voice::GlobalVoicePool pool;
    pool.prepare(44100.0, engine::kBlockFrames);
    pool.setSoftVoiceCap(12);
    pool.setDeferredReap(true);

    engine::voice::PlaybackParams shortParams{};
    shortParams.pitchCents = 0.0f;
    shortParams.region.start = 0;
    shortParams.region.loopStart = 0;
    shortParams.region.length = static_cast<std::int64_t>(shortGuard.buf->frames);
    shortParams.region.loop = false;
    shortParams.region.reverse = false;

    engine::voice::PlaybackParams longParams = shortParams;
    longParams.region.length = static_cast<std::int64_t>(longGuard.buf->frames);

    // Seed voices across disjoint Rack 0 (tracks 0..7) and Rack 1 (tracks 0..7); cap=12 triggers cross-track steals.
    for (int scene = 0; scene < 2; ++scene)
    {
        for (int track = 0; track < 8; ++track)
        {
            const bool useShort = ((scene + track) % 2) == 0;
            const dsp::SampleBuffer* sample = useShort ? shortGuard.buf : longGuard.buf;
            const auto& params = useShort ? shortParams : longParams;
            (void)pool.trigger(scene, track, (track % 4), sample, params, 0.0f, 0, 1.0f, 1.0f);
        }
    }

    engine::parallel::ForkJoin fj;
    std::thread worker([&] { fj.workerLoop(); });
    WorkerGuard workerGuard{fj, worker};
    for (int spin = 0; spin < 1'000'000 && ! fj.hasWorker(); ++spin)
        std::this_thread::yield();
    REQUIRE(fj.hasWorker());

    VoiceRenderCtx ctx;
    ctx.pool = &pool;
    constexpr std::uint32_t kMaskRack0 = 0x00FFu; // bits 0..7 -> (scene=0, track=0..7)
    constexpr std::uint32_t kMaskRack1 = 0xFF00u; // bits 8..15 -> (scene=1, track=0..7)

    for (int block = 0; block < 64; ++block)
    {
        if ((block % 2) == 0)
        {
            const int t0 = block % 8;
            const int t1 = (block + 3) % 8;
            const bool useShort = ((block / 2) % 2) == 0;
            const dsp::SampleBuffer* sample = useShort ? shortGuard.buf : longGuard.buf;
            const auto& params = useShort ? shortParams : longParams;
            (void)pool.trigger(0, t0, (block % 4), sample, params, 0.0f, 0, 1.0f, 1.0f);
            (void)pool.trigger(1, t1, ((block + 1) % 4), sample, params, 0.0f, 0, 1.0f, 1.0f);
        }
        if ((block % 5) == 0)
        {
            pool.releaseTrack(0, (block / 5) % 8, 0);
            pool.releaseTrack(1, ((block / 5) + 4) % 8, 0);
        }

        REQUIRE(pool.activeCount() <= 12);
        fj.run(&voiceRenderJob, &ctx, kMaskRack0, kMaskRack1);
        pool.reapFinished();

        for (std::size_t bit = 0; bit < 16; ++bit)
        {
            for (int f = 0; f < engine::kBlockFrames; ++f)
            {
                REQUIRE(std::isfinite(ctx.outL[bit][static_cast<std::size_t>(f)]));
                REQUIRE(std::isfinite(ctx.outR[bit][static_cast<std::size_t>(f)]));
            }
        }
    }

    CHECK(fj.forks() >= 64);

    // Release all tracks and drain through ForkJoin + deferred reap without hardStop().
    for (int scene = 0; scene < 2; ++scene)
        for (int track = 0; track < 8; ++track)
            pool.releaseTrack(scene, track, 0);

    for (int block = 0; block < 16; ++block)
    {
        fj.run(&voiceRenderJob, &ctx, kMaskRack0, kMaskRack1);
        pool.reapFinished();
        for (std::size_t bit = 0; bit < 16; ++bit)
        {
            for (int f = 0; f < engine::kBlockFrames; ++f)
            {
                REQUIRE(std::isfinite(ctx.outL[bit][static_cast<std::size_t>(f)]));
                REQUIRE(std::isfinite(ctx.outR[bit][static_cast<std::size_t>(f)]));
            }
        }
    }

    CHECK(pool.activeCount() == 0);
    CHECK_FALSE(pool.hasActiveStealTails());
}
