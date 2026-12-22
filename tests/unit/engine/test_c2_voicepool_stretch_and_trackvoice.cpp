// PR-C2 behavioral invariants: click-free releaseRack 2 ms fade, stretch-lane occupancy/leak fix,
// TrackVoice queue drop telemetry + Stop protection, PreviewVoice forced-steal telemetry.
// Executable behavioral tests only: every assertion links against compiled src/ symbols and checks
// runtime state, masks, counters, or rendered audio. No static string/file-content checks.
#include "VoiceHarness.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/PreviewVoice.h"
#include "engine/voice/TrackVoice.h"
#include "engine/voice/stretch/StretcherBank.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using engine::kBlockFrames;
using engine::voice::GlobalVoicePool;
using engine::voice::PreviewVoice;
using engine::voice::TrackVoice;
using voicetest::kRate;
using voicetest::playback;
using voicetest::TestBuffer;

namespace
{
float c2MaxStep(const std::array<std::array<float, engine::kBlockFrames>, 3>& blocks)
{
    float worst = 0.0f;
    float prev = blocks[0][0];
    for (std::size_t b = 0; b < blocks.size(); ++b)
    {
        for (int f = 0; f < engine::kBlockFrames; ++f)
        {
            const float cur = blocks[b][static_cast<std::size_t>(f)];
            if (b != 0 || f != 0)
                worst = std::max(worst, std::fabs(cur - prev));
            prev = cur;
        }
    }
    return worst;
}
} // namespace

TEST_CASE("c2.releaseRack.clickFree2ms: releaseRack fades 88 frames then frees the slot", "[c2][engine][voice][pool]")
{
    TestBuffer dc(std::vector<float>(8192, 1.0f));
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);

    int slot = -1;
    bool tailAfterRelease = false;
    bool occupiedAfterRelease = false;
    int countAfterRelease = -1;
    std::array<float, kBlockFrames> steadyL{};
    std::array<float, kBlockFrames> steadyR{};
    std::array<std::array<float, kBlockFrames>, 3> fadeL{};
    std::array<std::array<float, kBlockFrames>, 3> fadeR{};
    int countAfterFade = -1;
    {
        base::rt::ScopedRealtimeThread rt;
        slot = pool->trigger(1, 0, 0, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 1.0f, 1.0f);
        steadyL.fill(0.0f);
        steadyR.fill(0.0f);
        static_cast<void>(pool->renderTrack(1, 0, steadyL.data(), steadyR.data()));
        pool->releaseRack(1, 0);
        tailAfterRelease = pool->slotMeta(slot).inReleaseTail;
        occupiedAfterRelease = pool->slotMeta(slot).occupied;
        countAfterRelease = pool->activeCount();
        for (int b = 0; b < 3; ++b)
        {
            fadeL[static_cast<std::size_t>(b)].fill(0.0f);
            fadeR[static_cast<std::size_t>(b)].fill(0.0f);
            static_cast<void>(pool->renderTrack(1, 0, fadeL[static_cast<std::size_t>(b)].data(),
                                                fadeR[static_cast<std::size_t>(b)].data()));
        }
        countAfterFade = pool->activeCount();
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    REQUIRE(slot >= 0);
    REQUIRE(slot < base::kGlobalVoices);
    CHECK(steadyL[63] == 1.0f);
    // Click-free: the slot stays in release tail, no instant hard cut to 0 on sample 0.
    CHECK(occupiedAfterRelease);
    CHECK(tailAfterRelease);
    CHECK(countAfterRelease == 1);
    CHECK(fadeL[0][0] > 0.5f);
    CHECK(fadeL[0][0] <= 1.0f);
    CHECK(std::isfinite(fadeL[0][0]));
    // Smooth 88-frame linear fade, then silence and clean reclaim.
    CHECK(c2MaxStep(fadeL) <= 1.0f / 88.0f + 1e-5f);
    CHECK(fadeL[1][23] == 0.0f);
    CHECK(fadeL[2][63] == 0.0f);
    CHECK(countAfterFade == 0);
    CHECK_FALSE(pool->slotMeta(slot).occupied);
    CHECK(pool->voicesForRack(1) == 0);
    CHECK(pool->activeTracksMask(1) == 0);
}

TEST_CASE("c2.stretch.masterToOff: MASTER_TEMPO -> OFF releases the lane and clears the mask",
          "[c2][engine][voice][pool]")
{
    TestBuffer dc(std::vector<float>(4096, 1.0f));
    auto pool = std::make_unique<GlobalVoicePool>();
    auto stretch = std::make_unique<engine::voice::stretch::StretcherBank>();
    pool->prepare(kRate, kBlockFrames);
    stretch->prepare(kRate, kBlockFrames);
    pool->attachStretchBank(stretch.get());

    auto masterParams = playback(0, engine::voice::kWholeSample, true);
    masterParams.stretch = engine::voice::StretchMode::MasterTempo;
    auto offParams = playback(0, engine::voice::kWholeSample, true);
    offParams.stretch = engine::voice::StretchMode::Off;

    int slot = -1;
    std::uint64_t maskAfterMaster = 0;
    std::uint32_t leasedAfterMaster = 0;
    std::uint64_t maskAfterOff = 0;
    std::uint32_t leasedAfterOff = 0;
    std::array<float, kBlockFrames> outL{};
    std::array<float, kBlockFrames> outR{};
    bool renderOk = false;
    {
        base::rt::ScopedRealtimeThread rt;
        slot = pool->trigger(2, 5, 0, dc.get(), masterParams, 0.0f, 0, 1.0f, 1.0f);
        maskAfterMaster = pool->masterTempoSlotsMask();
        leasedAfterMaster = stretch->leasedLanesMask();
        pool->updateTrackPlayback(2, 5, offParams);
        maskAfterOff = pool->masterTempoSlotsMask();
        leasedAfterOff = stretch->leasedLanesMask();
        outL.fill(0.0f);
        outR.fill(0.0f);
        renderOk = pool->renderTrack(2, 5, outL.data(), outR.data());
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    REQUIRE(slot >= 0);
    const std::uint64_t bit = std::uint64_t{1} << static_cast<unsigned>(slot);
    CHECK((maskAfterMaster & bit) != 0u);
    CHECK(std::popcount(leasedAfterMaster) == 1u);
    CHECK((maskAfterOff & bit) == 0u);
    CHECK(leasedAfterOff == 0u);
    CHECK(renderOk);
    for (int f = 0; f < kBlockFrames; ++f)
    {
        CHECK(std::isfinite(outL[static_cast<std::size_t>(f)]));
        CHECK(std::isfinite(outR[static_cast<std::size_t>(f)]));
    }
}

TEST_CASE("c2.stretch.laneExhaustion: 33rd MASTER_TEMPO voice falls back without setting the mask",
          "[c2][engine][voice][pool]")
{
    TestBuffer dc(std::vector<float>(4096, 0.5f));
    auto pool = std::make_unique<GlobalVoicePool>();
    auto stretch = std::make_unique<engine::voice::stretch::StretcherBank>();
    pool->prepare(kRate, kBlockFrames);
    stretch->prepare(kRate, kBlockFrames);
    pool->attachStretchBank(stretch.get());

    auto masterParams = playback(0, engine::voice::kWholeSample, true);
    masterParams.stretch = engine::voice::StretchMode::MasterTempo;

    constexpr int kLanes = engine::voice::stretch::StretcherBank::kLanes;
    constexpr int kRequested = kLanes + 1;
    std::array<int, kRequested> slots{};
    slots.fill(-1);
    std::uint64_t maskAfter = 0;
    std::uint32_t leasedAfter = 0;
    std::uint64_t fallbacksAfter = 0;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < kRequested; ++i)
        {
            const int rack = i / base::kTracks;
            const int track = i % base::kTracks;
            slots[static_cast<std::size_t>(i)] =
                pool->trigger(rack, track, 0, dc.get(), masterParams, 0.0f, 0, 1.0f, 1.0f);
        }
        maskAfter = pool->masterTempoSlotsMask();
        leasedAfter = stretch->leasedLanesMask();
        fallbacksAfter = pool->stretchLaneFallbacks();
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    for (int i = 0; i < kRequested; ++i)
    {
        INFO("voice " << i);
        CHECK(slots[static_cast<std::size_t>(i)] >= 0);
        CHECK(slots[static_cast<std::size_t>(i)] < base::kGlobalVoices);
    }
    CHECK(std::popcount(leasedAfter) == static_cast<unsigned>(kLanes));
    CHECK(std::popcount(maskAfter) == static_cast<unsigned>(kLanes));
    CHECK(fallbacksAfter == 1u);
    const int lastSlot = slots[kRequested - 1];
    CHECK(((maskAfter >> static_cast<unsigned>(lastSlot)) & 1u) == 0u);

    // The fallback voice still renders finite audio cleanly on its own track.
    std::array<float, kBlockFrames> l{};
    std::array<float, kBlockFrames> r{};
    l.fill(0.0f);
    r.fill(0.0f);
    const int lastRack = (kRequested - 1) / base::kTracks;
    const int lastTrack = (kRequested - 1) % base::kTracks;
    CHECK(pool->renderTrack(lastRack, lastTrack, l.data(), r.data()));
    for (int f = 0; f < kBlockFrames; ++f)
    {
        CHECK(std::isfinite(l[static_cast<std::size_t>(f)]));
        CHECK(std::isfinite(r[static_cast<std::size_t>(f)]));
    }
}

TEST_CASE("c2.trackvoice.queueDrop: saturating kMaxEventsPerBlock increments droppedEvents", "[c2][engine][voice]")
{
    TestBuffer dc(std::vector<float>(4096, 1.0f));
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setSample(dc.get());

    std::uint64_t dropped = 0;
    std::array<float, kBlockFrames> mainL{};
    std::array<float, kBlockFrames> mainR{};
    std::array<float, kBlockFrames> tailL{};
    std::array<float, kBlockFrames> tailR{};
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < TrackVoice::kMaxEventsPerBlock; ++k)
            v.start(playback(), 0.0f, k, 1.0f);
        v.start(playback(), 0.0f, 0, 1.0f);
        dropped = v.droppedEvents();
        mainL.fill(0.0f);
        mainR.fill(0.0f);
        tailL.fill(0.0f);
        tailR.fill(0.0f);
        v.render(mainL.data(), mainR.data(), tailL.data(), tailR.data());
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    CHECK(dropped == 1u);
    for (int f = 0; f < kBlockFrames; ++f)
    {
        CHECK(std::isfinite(mainL[static_cast<std::size_t>(f)]));
        CHECK(std::isfinite(mainR[static_cast<std::size_t>(f)]));
        CHECK(std::isfinite(tailL[static_cast<std::size_t>(f)]));
        CHECK(std::isfinite(tailR[static_cast<std::size_t>(f)]));
    }

    // Wired through GlobalVoicePool::droppedVoiceEvents().
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);
    int poolSlot = -1;
    std::uint64_t poolDropped = 0;
    {
        base::rt::ScopedRealtimeThread rt;
        poolSlot =
            pool->trigger(0, 0, 0, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 1.0f, 1.0f);
        TrackVoice* sv = pool->slotVoice(poolSlot);
        std::array<float, kBlockFrames> pl{};
        std::array<float, kBlockFrames> pr{};
        pl.fill(0.0f);
        pr.fill(0.0f);
        static_cast<void>(pool->renderTrack(0, 0, pl.data(), pr.data()));
        for (int k = 0; k < TrackVoice::kMaxEventsPerBlock; ++k)
            sv->start(playback(), 0.0f, k, 1.0f);
        sv->start(playback(), 0.0f, 0, 1.0f);
        poolDropped = pool->droppedVoiceEvents();
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    REQUIRE(poolSlot >= 0);
    CHECK(poolDropped == 1u);
}

TEST_CASE("c2.trackvoice.stopProtection: Stop is never overwritten by redundant Triggers", "[c2][engine][voice]")
{
    TestBuffer dc(std::vector<float>(8192, 1.0f));
    TrackVoice v;
    v.prepare(kRate, kBlockFrames);
    v.setSample(dc.get());

    std::uint64_t dropped = 0;
    bool silentAfterFade = false;
    bool finiteAll = true;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int k = 0; k < 7; ++k)
            v.start(playback(), 0.0f, k + 1, 1.0f);
        v.stop(7);
        v.start(playback(), 0.0f, 0, 1.0f);
        dropped = v.droppedEvents();
        std::array<float, kBlockFrames> mL{};
        std::array<float, kBlockFrames> mR{};
        std::array<float, kBlockFrames> tL{};
        std::array<float, kBlockFrames> tR{};
        for (int b = 0; b < 4; ++b)
        {
            mL.fill(0.0f);
            mR.fill(0.0f);
            tL.fill(0.0f);
            tR.fill(0.0f);
            v.render(mL.data(), mR.data(), tL.data(), tR.data());
            for (int f = 0; f < kBlockFrames; ++f)
            {
                const float a = mL[static_cast<std::size_t>(f)];
                const float b2 = tL[static_cast<std::size_t>(f)];
                if (! std::isfinite(a) || ! std::isfinite(b2))
                    finiteAll = false;
            }
            if (b == 3)
                silentAfterFade = ! v.active();
        }
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    CHECK(dropped == 1u);
    CHECK(finiteAll);
    CHECK(silentAfterFade);
}

TEST_CASE("c2.preview.forcedSteals: 4 rapid swaps are free, 5th forces a steal with finite audio",
          "[c2][engine][voice]")
{
    std::vector<std::vector<float>> store(6, std::vector<float>(256, 0.0f));
    for (int i = 0; i < 6; ++i)
    {
        const float level = 0.1f + 0.1f * static_cast<float>(i);
        for (std::size_t f = 0; f < store[static_cast<std::size_t>(i)].size(); ++f)
            store[static_cast<std::size_t>(i)][f] = level;
    }
    TestBuffer b0(store[0]);
    TestBuffer b1(store[1]);
    TestBuffer b2(store[2]);
    TestBuffer b3(store[3]);
    TestBuffer b4(store[4]);
    TestBuffer b5(store[5]);

    PreviewVoice pv;
    pv.prepare(kRate);

    std::uint64_t forcedAfterFour = 0;
    std::uint64_t forcedAfterFive = 0;
    std::array<float, kBlockFrames> auxL{};
    std::array<float, kBlockFrames> auxR{};
    bool finiteAudio = true;
    float peak = 0.0f;
    {
        base::rt::ScopedRealtimeThread rt;
        pv.install(b0.get());
        pv.install(b1.get());
        pv.install(b2.get());
        pv.install(b3.get());
        pv.install(b4.get());
        forcedAfterFour = pv.forcedSteals();
        pv.install(b5.get());
        forcedAfterFive = pv.forcedSteals();
        for (int b = 0; b < 4; ++b)
        {
            auxL.fill(0.0f);
            auxR.fill(0.0f);
            pv.render(auxL.data(), auxR.data());
            for (int f = 0; f < kBlockFrames; ++f)
            {
                const float a = auxL[static_cast<std::size_t>(f)];
                const float c = auxR[static_cast<std::size_t>(f)];
                if (! std::isfinite(a) || ! std::isfinite(c))
                    finiteAudio = false;
                const float m = std::fabs(a) > std::fabs(c) ? std::fabs(a) : std::fabs(c);
                if (m > peak)
                    peak = m;
            }
        }
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    CHECK(forcedAfterFour == 0u);
    CHECK(forcedAfterFive == 1u);
    CHECK(finiteAudio);
    CHECK(peak < 5.0f);
}
