// GlobalVoicePool (TWL-02.1): 48-voice shared pool across all 16 scenes x 16 tracks, 3-tier deterministic stealing,
// 2 ms click-free cut/release fades, adversarial boundary guards, NaN/denormal sanitization, Engine integration, and
// zero RT allocations under ScopedRealtimeThread.
#include "VoiceHarness.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/voice/GlobalVoicePool.h"
#include "engine/voice/stretch/StretcherBank.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

using engine::kBlockFrames;
using engine::voice::GlobalVoicePool;
using voicetest::TestBuffer;
using voicetest::kRate;
using voicetest::playback;

namespace
{
float maxStep(const std::vector<float>& x, std::size_t from, std::size_t to)
{
    float worst = 0.0f;
    for (std::size_t i = from + 1; i < to; ++i)
        worst = std::max(worst, std::fabs(x[i] - x[i - 1]));
    return worst;
}

void fill48NonTailVoices(GlobalVoicePool& pool, float basePeak = 0.5f)
{
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const int s = (i / base::kTracks) % base::kScenes;
        const int t = i % base::kTracks;
        const int slot = pool.allocateSlot(s, t, 0, basePeak, false);
        REQUIRE(slot == i);
    }
    REQUIRE(pool.activeCount() == base::kGlobalVoices);
}
} // namespace

TEST_CASE("global_voice_pool.cap: 48-voice ceiling across 64 simultaneous triggers with zero RT allocations",
          "[engine][voice][pool]")
{
    TestBuffer buf(voicetest::sine(8192, 220.0, kRate, 0.5f), voicetest::sine(8192, 330.0, kRate, 0.5f));
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);
    REQUIRE(pool->activeCount() == 0);
    REQUIRE(pool->activeScenesMask() == 0);

    std::array<float, kBlockFrames> dstL {};
    std::array<float, kBlockFrames> dstR {};

    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 64; ++i)
        {
            const int s = (i / base::kTracks) % 4;
            const int t = i % base::kTracks;
            const int slot = pool->trigger(s, t, 0, buf.get(), playback(0, engine::voice::kWholeSample, true), 0.0f,
                                           i % kBlockFrames, 1.0f, 0.4f + 0.005f * static_cast<float>(i));
            REQUIRE(slot >= 0);
            REQUIRE(slot < base::kGlobalVoices);
            REQUIRE(pool->activeCount() <= base::kGlobalVoices);
            if (i < base::kGlobalVoices)
                REQUIRE(pool->activeCount() == i + 1);
            else
                REQUIRE(pool->activeCount() == base::kGlobalVoices);
        }

        const std::uint16_t scenesMask = pool->activeScenesMask();
        REQUIRE(scenesMask != 0);
        for (int s = 0; s < base::kScenes; ++s)
        {
            const std::uint16_t tracksMask = pool->activeTracksMask(s);
            if (((scenesMask >> s) & 1u) == 0)
            {
                REQUIRE(tracksMask == 0);
                continue;
            }
            for (int t = 0; t < base::kTracks; ++t)
            {
                if (((tracksMask >> t) & 1u) != 0)
                {
                    dstL.fill(0.0f);
                    dstR.fill(0.0f);
                    CHECK(pool->renderTrack(s, t, dstL.data(), dstR.data()));
                    for (int f = 0; f < kBlockFrames; ++f)
                    {
                        CHECK(std::isfinite(dstL[static_cast<std::size_t>(f)]));
                        CHECK(std::isfinite(dstR[static_cast<std::size_t>(f)]));
                    }
                }
            }
        }
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    // Exact consistency between slotMeta and active masks.
    std::uint16_t expectedScenes = 0;
    std::array<std::uint16_t, base::kScenes> expectedTracks {};
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const auto& m = pool->slotMeta(i);
        REQUIRE(m.occupied);
        expectedScenes = static_cast<std::uint16_t>(expectedScenes | (1u << m.scene));
        expectedTracks[static_cast<std::size_t>(m.scene)] =
            static_cast<std::uint16_t>(expectedTracks[static_cast<std::size_t>(m.scene)] | (1u << m.track));
    }
    CHECK(pool->activeScenesMask() == expectedScenes);
    for (int s = 0; s < base::kScenes; ++s)
        CHECK(pool->activeTracksMask(s) == expectedTracks[static_cast<std::size_t>(s)]);

    pool->hardStop();
    CHECK(pool->activeCount() == 0);
    CHECK(pool->activeScenesMask() == 0);
    for (int s = 0; s < base::kScenes; ++s)
        CHECK(pool->activeTracksMask(s) == 0);
    for (int i = 0; i < base::kGlobalVoices; ++i)
        CHECK_FALSE(pool->slotMeta(i).occupied);
}

TEST_CASE("global_voice_pool.stealing: deterministic 3-tier victim selection and 2 ms release cut",
          "[engine][voice][pool]")
{
    SECTION("Priority 1: steals inReleaseTail with lowest peakEnv (oldest on tie) over non-tail lower peak")
    {
        auto pool = std::make_unique<GlobalVoicePool>();
        pool->prepare(kRate, kBlockFrames);

        // Slots 0..47: mostly non-tail with very low peakEnv (0.01), plus 3 release-tail slots at indices 12, 27, 35.
        for (int i = 0; i < base::kGlobalVoices; ++i)
        {
            const int s = (i / base::kTracks) % base::kScenes;
            const int t = i % base::kTracks;
            float peak = 0.01f;
            bool tail = false;
            if (i == 12)
            {
                peak = 0.50f;
                tail = true;
            }
            else if (i == 27 || i == 35)
            {
                peak = 0.15f;
                tail = true;
            }
            REQUIRE(pool->allocateSlot(s, t, 0, peak, tail) == i);
        }

        // Must steal release-tail slot 27 (lowest peakEnv among tail slots, oldest triggerSeq on tie).
        CHECK(pool->allocateSlot(4, 1, 0, 0.9f, false) == 27);
        // Next must steal slot 35 (second tied lowest-peak tail slot).
        CHECK(pool->allocateSlot(4, 2, 0, 0.9f, false) == 35);
        // Next must steal slot 12 (remaining release-tail slot).
        CHECK(pool->allocateSlot(4, 3, 0, 0.9f, false) == 12);
    }

    SECTION("Priority 2: steals oldest voice in same (scene, track) or same scene non-zero chokeGroup")
    {
        auto pool = std::make_unique<GlobalVoicePool>();
        pool->prepare(kRate, kBlockFrames);

        for (int i = 0; i < base::kGlobalVoices; ++i)
        {
            // Give slot 0 the lowest global peak (0.01f), and place matching candidates with higher peaks later.
            int s = 10 + (i % 5);
            int t = i % base::kTracks;
            int cg = 0;
            float peak = (i == 0) ? 0.01f : 0.80f;
            if (i == 3)
            {
                s = 2;
                t = 5;
                peak = 0.95f; // older same (scene, track)
            }
            else if (i == 19)
            {
                s = 2;
                t = 5;
                peak = 0.99f; // newer same (scene, track)
            }
            else if (i == 8)
            {
                s = 4;
                t = 1;
                cg = 3;
                peak = 0.90f; // older same (scene=4, chokeGroup=3)
            }
            else if (i == 22)
            {
                s = 4;
                t = 2;
                cg = 3;
                peak = 0.92f; // newer same (scene=4, chokeGroup=3)
            }
            else if (i == 40)
            {
                s = 5;
                t = 3;
                cg = 3;
                peak = 0.02f; // different scene, same chokeGroup
            }
            REQUIRE(pool->allocateSlot(s, t, cg, peak, false) == i);
        }

        // Matching (scene=2, track=5) steals oldest slot 3, not global quietest slot 0.
        CHECK(pool->allocateSlot(2, 5, 0, 0.9f, false) == 3);
        // Matching (scene=4, chokeGroup=3) steals oldest slot 8, not slot 40 (scene 5) or slot 0.
        CHECK(pool->allocateSlot(4, 9, 3, 0.9f, false) == 8);
        // chokeGroup=0 on different track in scene=2 must NOT match slot 19 (track 5); falls through to global lowest (slot 0).
        CHECK(pool->allocateSlot(2, 6, 0, 0.9f, false) == 0);
    }

    SECTION("Priority 3: steals global lowest peakEnv (oldest on tie) when no tail or group match exists")
    {
        auto pool = std::make_unique<GlobalVoicePool>();
        pool->prepare(kRate, kBlockFrames);

        for (int i = 0; i < base::kGlobalVoices; ++i)
        {
            const int s = (i / base::kTracks) % base::kScenes;
            const int t = i % base::kTracks;
            float peak = 0.50f;
            if (i == 14 || i == 31)
                peak = 0.08f;
            REQUIRE(pool->allocateSlot(s, t, 0, peak, false) == i);
        }

        CHECK(pool->allocateSlot(15, 15, 0, 0.9f, false) == 14);
        CHECK(pool->allocateSlot(15, 14, 0, 0.9f, false) == 31);
    }

    SECTION("2 ms release/choke/steal fade renders click-free and frees slot when decayed")
    {
        TestBuffer dc(std::vector<float>(8192, 1.0f));
        auto pool = std::make_unique<GlobalVoicePool>();
        pool->prepare(kRate, kBlockFrames);

        const int s0 = pool->trigger(0, 0, 2, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 1.0f, 1.0f);
        const int s1 = pool->trigger(0, 1, 2, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 1.0f, 1.0f);
        REQUIRE(s0 >= 0);
        REQUIRE(s1 >= 0);
        REQUIRE(pool->activeCount() == 2);

        // releaseTrack triggers 2 ms fade-out and marks inReleaseTail.
        pool->releaseTrack(0, 0, 10);
        CHECK(pool->slotMeta(s0).inReleaseTail);

        std::vector<float> trk0;
        for (int b = 0; b < 4; ++b)
        {
            std::array<float, kBlockFrames> l {}, r {};
            pool->renderTrack(0, 0, l.data(), r.data());
            trk0.insert(trk0.end(), l.begin(), l.end());
        }
        CHECK(trk0[9] == 1.0f);
        CHECK(maxStep(trk0, 0, trk0.size()) <= 1.0f / 88.0f + 1e-6f);
        CHECK(trk0[10 + 87] == 0.0f);
        CHECK(pool->activeCount() == 1);
        CHECK_FALSE(pool->slotMeta(s0).occupied);

        // chokeGroup stops remaining slot in group 2 over 2 ms.
        pool->chokeGroup(0, 2, 0);
        CHECK(pool->slotMeta(s1).inReleaseTail);
        std::vector<float> trk1;
        for (int b = 0; b < 3; ++b)
        {
            std::array<float, kBlockFrames> l {}, r {};
            pool->renderTrack(0, 1, l.data(), r.data());
            trk1.insert(trk1.end(), l.begin(), l.end());
        }
        CHECK(maxStep(trk1, 0, trk1.size()) <= 1.0f / 88.0f + 1e-6f);
        CHECK(trk1[87] == 0.0f);
        CHECK(pool->activeCount() == 0);

        // Stealing an active slot cuts its previous note cleanly with 2 ms fade while starting new note.
        fill48NonTailVoices(*pool, 0.8f);
        pool->hardStop();
        for (int i = 0; i < base::kGlobalVoices; ++i)
        {
            const int s = (i / base::kTracks) % base::kScenes;
            const int t = i % base::kTracks;
            REQUIRE(pool->trigger(s, t, 0, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 1.0f,
                                  i == 0 ? 0.1f : 0.9f) == i);
        }
        // Render 1 block so slot 0 is actively playing at 1.0f.
        {
            std::array<float, kBlockFrames> l {}, r {};
            REQUIRE(pool->renderTrack(0, 0, l.data(), r.data()));
            CHECK(l[63] == 1.0f);
        }
        // Lower slot 0's peak via steal setup: all others have peak ~1.0 after rendering, release slot 5 so slot 5 is tail.
        pool->releaseTrack(0, 5, 0);
        const int stolen = pool->trigger(7, 7, 0, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 16,
                                         1.0f, 0.9f);
        REQUIRE(stolen == 5);
        std::array<float, kBlockFrames> outL {}, outR {};
        CHECK(pool->renderTrack(7, 7, outL.data(), outR.data()));
        CHECK(outL[16] >= 0.9f);
    }
}

TEST_CASE("global_voice_pool.boundaries: null sample, OOB indices, invalid sampleRate, and NaN/denormal sanitization",
          "[engine][voice][pool]")
{
    auto pool = std::make_unique<GlobalVoicePool>();
    TestBuffer validBuf(std::vector<float>(256, 0.5f));

    // prepare with invalid sample rate rejects triggers/allocations.
    pool->prepare(0.0, kBlockFrames);
    CHECK(pool->sampleRate() == 0.0);
    CHECK(pool->allocateSlot(0, 0, 0, 1.0f, false) == -1);
    CHECK(pool->trigger(0, 0, 0, validBuf.get(), playback(), 0.0f, 0, 1.0f) == -1);

    // setSampleRate rejects 0, negative, NaN, +Inf.
    for (double badRate : {0.0, -44100.0, std::numeric_limits<double>::quiet_NaN(),
                           std::numeric_limits<double>::infinity()})
    {
        CHECK_FALSE(pool->setSampleRate(badRate));
        CHECK(pool->allocateSlot(0, 0, 0, 1.0f, false) == -1);
        CHECK(pool->trigger(0, 0, 0, validBuf.get(), playback(), 0.0f, 0, 1.0f) == -1);
    }

    REQUIRE(pool->setSampleRate(kRate));
    CHECK(pool->sampleRate() == kRate);

    // sample == nullptr rejected.
    CHECK(pool->trigger(0, 0, 0, nullptr, playback(), 0.0f, 0, 1.0f) == -1);
    CHECK(pool->activeCount() == 0);

    // OOB scene / track / slot guards.
    CHECK(pool->trigger(-1, 0, 0, validBuf.get(), playback(), 0.0f, 0, 1.0f) == -1);
    CHECK(pool->trigger(base::kScenes, 0, 0, validBuf.get(), playback(), 0.0f, 0, 1.0f) == -1);
    CHECK(pool->trigger(0, -1, 0, validBuf.get(), playback(), 0.0f, 0, 1.0f) == -1);
    CHECK(pool->trigger(0, base::kTracks, 0, validBuf.get(), playback(), 0.0f, 0, 1.0f) == -1);
    CHECK(pool->allocateSlot(-1, 0, 0, 1.0f, false) == -1);
    CHECK(pool->allocateSlot(base::kScenes, 0, 0, 1.0f, false) == -1);
    CHECK(pool->allocateSlot(0, -1, 0, 1.0f, false) == -1);
    CHECK(pool->allocateSlot(0, base::kTracks, 0, 1.0f, false) == -1);
    CHECK(pool->activeCount() == 0);

    CHECK(pool->slotVoice(-1) == nullptr);
    CHECK(pool->slotVoice(base::kGlobalVoices) == nullptr);
    CHECK_FALSE(pool->slotMeta(-1).occupied);
    CHECK_FALSE(pool->slotMeta(base::kGlobalVoices).occupied);
    CHECK(pool->activeTracksMask(-1) == 0);
    CHECK(pool->activeTracksMask(base::kScenes) == 0);

    pool->releaseTrack(-1, 0, 0);
    pool->releaseTrack(0, base::kTracks, 0);
    pool->chokeGroup(-1, 1, 0);
    pool->chokeGroup(0, 0, 0);
    pool->chokeGroup(0, -5, 0);

    std::array<float, kBlockFrames> l {}, r {};
    CHECK_FALSE(pool->renderTrack(-1, 0, l.data(), r.data()));
    CHECK_FALSE(pool->renderTrack(0, base::kTracks, l.data(), r.data()));
    CHECK_FALSE(pool->renderTrack(0, 0, nullptr, r.data()));
    CHECK_FALSE(pool->renderTrack(0, 0, l.data(), nullptr));

    // NaN / +Inf / -Inf / denormal sanitization in renderTrack.
    std::vector<float> hostile(256, 0.25f);
    hostile[5] = std::numeric_limits<float>::quiet_NaN();
    hostile[6] = std::numeric_limits<float>::infinity();
    hostile[7] = -std::numeric_limits<float>::infinity();
    hostile[8] = 1e-35f;
    hostile[9] = -1e-35f;
    TestBuffer hostileBuf(hostile);
    const int slot = pool->trigger(1, 2, 0, hostileBuf.get(), playback(), 0.0f, 0, 1.0f);
    REQUIRE(slot >= 0);
    REQUIRE(pool->slotVoice(slot) != nullptr);
    REQUIRE(pool->renderTrack(1, 2, l.data(), r.data()));
    for (int f = 0; f < kBlockFrames; ++f)
    {
        CHECK(std::isfinite(l[static_cast<std::size_t>(f)]));
        CHECK(std::isfinite(r[static_cast<std::size_t>(f)]));
    }
    CHECK(l[5] == 0.0f);
    CHECK(l[6] == 0.0f);
    CHECK(l[7] == 0.0f);
    CHECK(l[8] == 0.0f);
    CHECK(l[9] == 0.0f);
    CHECK(l[12] == Catch::Approx(0.25f).margin(1e-6f));

    // Multiple voices on same (scene, track) mix cleanly.
    pool->hardStop();
    TestBuffer bufA(std::vector<float>(256, 0.25f));
    TestBuffer bufB(std::vector<float>(256, 0.50f));
    REQUIRE(pool->trigger(2, 4, 0, bufA.get(), playback(), 0.0f, 0, 1.0f) >= 0);
    REQUIRE(pool->trigger(2, 4, 0, bufB.get(), playback(), 0.0f, 0, 1.0f) >= 0);
    REQUIRE(pool->renderTrack(2, 4, l.data(), r.data()));
    CHECK(l[10] == Catch::Approx(0.75f).margin(1e-6f));
    CHECK(r[10] == Catch::Approx(0.75f).margin(1e-6f));
}

TEST_CASE("global_voice_pool.engine: Engine::voicePool() renders multi-scene voices and StopAction::All clears pool",
          "[engine][voice][pool]")
{
    auto engine = std::make_unique<engine::Engine>();
    engine->prepare(engine::EngineConfig {});

    TestBuffer buf(std::vector<float>(8192, 0.25f));
    {
        base::rt::ScopedRealtimeThread rt;
        const int s0 = engine->voicePool().trigger(0, 2, 0, buf.get(), playback(0, engine::voice::kWholeSample, true),
                                                   0.0f, 0, 1.0f, 0.8f);
        const int s3 = engine->voicePool().trigger(3, 5, 0, buf.get(), playback(0, engine::voice::kWholeSample, true),
                                                   0.0f, 0, 1.0f, 0.8f);
        REQUIRE(s0 >= 0);
        REQUIRE(s3 >= 0);

        engine->processBlock();
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif

    CHECK(engine->voicePool().activeCount() == 2);
    CHECK((engine->buffers().activeScenesMask & ((1u << 0) | (1u << 3))) == ((1u << 0) | (1u << 3)));
    CHECK((engine->buffers().activeTracksMask[0] & (1u << 2)) != 0);
    CHECK((engine->buffers().activeTracksMask[3] & (1u << 5)) != 0);

    float mainPeak = 0.0f;
    for (int f = 0; f < kBlockFrames; ++f)
        mainPeak = std::max(mainPeak, std::fabs(engine->buffers().mainBus.l[f]));
    CHECK(mainPeak > 0.2f);

    // Start transport so 1st STOP triggers StopAction::Loops (preserves pool) and 2nd STOP / HardStop triggers
    // StopAction::All (clears GlobalVoicePool).
    engine->transport().command(engine::TransportCmd {engine::TransportCmd::Play, 0.0});
    engine->processBlock();
    CHECK(engine->voicePool().activeCount() == 2);

    // 1st STOP (StopAction::Loops) preserves pool voices.
    engine->transport().command(engine::TransportCmd {engine::TransportCmd::Stop, 1.0});
    engine->processBlock();
    CHECK(engine->voicePool().activeCount() == 2);

    // 2nd STOP (StopAction::All / HardStop) clears all voices in GlobalVoicePool.
    engine->transport().command(engine::TransportCmd {engine::TransportCmd::HardStop, 0.0});
    engine->processBlock();
    CHECK(engine->voicePool().activeCount() == 0);
    CHECK(engine->voicePool().activeScenesMask() == 0);
}

TEST_CASE("global_voice_pool.stealing_4tier: deterministic 4-tier O(48) stealing with Tier 2 gatedRacksMask",
          "[engine][voice][pool][MR-02.4]")
{
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);

    // Populate 48 voices across Racks 0..2:
    // - slot 5: Rack 1, Track 5, inReleaseTail=true, peak=0.80f (Tier 1 winner!)
    // - slot 10: Rack 3, Track 0, gatedRacksMask bit 3 set, peak=0.40f (Tier 2 winner once slot 5 is gone)
    // - slot 18: Rack 3, Track 1, gatedRacksMask bit 3 set, peak=0.40f (Tier 2 tie-breaker: newer triggerSeq than slot 10)
    // - slot 25: Rack 2, Track 4, cg=2, active, peak=0.95f (Tier 3 winner for Rack 2 cg=2)
    // - slot 30: Rack 4, Track 4, cg=2, active, peak=0.02f (different Rack: NOT Tier 3 for Rack 2, Tier 4 lowest peak!)
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        int r = 0;
        int t = i % base::kTracks;
        int cg = 0;
        float peak = 0.70f;
        bool tail = false;
        if (i == 5)
        {
            r = 1;
            t = 5;
            peak = 0.80f;
            tail = true;
        }
        else if (i == 10 || i == 18)
        {
            r = 3;
            t = i == 10 ? 0 : 1;
            peak = 0.40f;
        }
        else if (i == 25)
        {
            r = 2;
            t = 4;
            cg = 2;
            peak = 0.95f;
        }
        else if (i == 30)
        {
            r = 4;
            t = 4;
            cg = 2;
            peak = 0.02f;
        }
        REQUIRE(pool->allocateSlot(r, t, cg, peak, tail) == i);
    }

    // Gate Rack 3 (Tier 2) and request allocation for Rack 2 Track 4 cg=2:
    pool->setGatedRacksMask(static_cast<std::uint16_t>(1u << 3));

    // Tier 1 beats Tier 2, Tier 3, and Tier 4: steals slot 5 (inReleaseTail).
    CHECK(pool->allocateSlot(2, 4, 2, 0.9f, false) == 5);
    // Tier 2 beats Tier 3 (slot 25 same Rack/cg) and Tier 4 (slot 30 peak 0.02f): steals older gated slot 10, then 18.
    CHECK(pool->allocateSlot(2, 4, 2, 0.9f, false) == 10);
    CHECK(pool->allocateSlot(2, 4, 2, 0.9f, false) == 18);
    // Now no Tier 1 or Tier 2 victims remain; Tier 3 steals same (Rack 2, cg=2) slot 25 instead of lower-peak Rack 4 slot 30!
    CHECK(pool->allocateSlot(2, 9, 2, 0.9f, false) == 25);
    // Different Rack (Rack 5, cg=2) cannot steal Rack 4's cg=2 via Tier 3, falls to Tier 4 lowest peakEnv = slot 30!
    CHECK(pool->allocateSlot(5, 9, 2, 0.9f, false) == 30);
}

TEST_CASE("global_voice_pool.env_and_stretch: AmpEnvelopeLanes<48> per-(rack, track) and StretcherBank(24) zero-leak leases",
          "[engine][voice][pool][MR-02.4]")
{
    TestBuffer buf(voicetest::sine(8192, 220.0, kRate, 0.5f), voicetest::sine(8192, 330.0, kRate, 0.5f));
    auto pool = std::make_unique<GlobalVoicePool>();
    auto stretch = std::make_unique<engine::voice::stretch::StretcherBank>();
    pool->prepare(kRate, kBlockFrames);
    stretch->prepare(kRate, kBlockFrames);
    pool->attachStretchBank(stretch.get());

    engine::mod::AmpEnvParams fastEnv {};
    fastEnv.attack = 0;
    fastEnv.hold = 0;
    fastEnv.release = 0; // 32-frame minimum release floor

    engine::mod::AmpEnvParams slowEnv {};
    slowEnv.attack = 80;
    slowEnv.hold = 128; // INF while held
    slowEnv.release = 64;

    pool->setEnvParams(0, 1, fastEnv, 120.0);
    pool->setEnvParams(2, 3, slowEnv, 120.0);

    auto stretchParams = playback(0, engine::voice::kWholeSample, true);
    stretchParams.stretch = engine::voice::StretchMode::MasterTempo;

    engine::notes::NoteEvent evFast {};
    evFast.rack = 0;
    evFast.track = 1;
    evFast.velocity = 127;
    evFast.kind = engine::notes::NoteKind::On;
    evFast.noteId = 101;
    evFast.gate = false;

    engine::notes::NoteEvent evSlow {};
    evSlow.rack = 2;
    evSlow.track = 3;
    evSlow.velocity = 127;
    evSlow.kind = engine::notes::NoteKind::On;
    evSlow.noteId = 202;
    evSlow.gate = true;

    std::array<float, kBlockFrames> l {}, r {};
    int slotFast = -1;
    int slotSlow = -1;
    {
        base::rt::ScopedRealtimeThread rt;
        slotFast = pool->trigger(evFast, 0, buf.get(), stretchParams, fastEnv, 0.0f, false);
        slotSlow = pool->trigger(evSlow, 0, buf.get(), stretchParams, slowEnv, 0.0f, true);
        REQUIRE(slotFast >= 0);
        REQUIRE(slotSlow >= 0);
        CHECK(stretch->leasedLanesMask() != 0u);
        pool->prepareBlock(120.0, *stretch, 0, false, 0.0f, false, false, false, 0);
        static_cast<void>(pool->renderTrack(0, 1, l.data(), r.data()));
        static_cast<void>(pool->renderTrack(2, 3, l.data(), r.data()));
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    // Fast one-shot envelope decays quickly after minimum release floor (~1-2 blocks), slow gated stays held.
    for (int b = 0; b < 4; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        static_cast<void>(pool->renderTrack(0, 1, l.data(), r.data()));
        static_cast<void>(pool->renderTrack(2, 3, l.data(), r.data()));
    }
    CHECK_FALSE(pool->slotMeta(slotFast).occupied);
    CHECK(pool->slotMeta(slotSlow).occupied);

    // NoteOff matching noteId=202 releases slow gated slot into tail; releaseRack now performs a click-free
    // 2 ms fade-out (like fadeOutRack): the slot stays in release tail for the first block (no hard cut),
    // then is reclaimed cleanly once the fade completes.
    pool->noteOff(2, 3, 202, 0);
    CHECK(pool->slotMeta(slotSlow).occupied);
    pool->releaseRack(2, 0);
    CHECK(pool->slotMeta(slotSlow).occupied);
    CHECK(pool->slotMeta(slotSlow).inReleaseTail);
    CHECK(pool->activeCount() == 1);
    CHECK(stretch->leasedLanesMask() != 0u);
    for (int b = 0; b < 4; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        static_cast<void>(pool->renderTrack(2, 3, l.data(), r.data()));
    }
    CHECK(pool->activeCount() == 0);
    CHECK(pool->activeScenesMask() == 0);
    CHECK(stretch->leasedLanesMask() == 0u);
}

TEST_CASE("global_voice_pool.m_mr_06_zero_leak: 64+ trigger burst across 8 Racks + releaseRack + hardStop leaves 0 leaked slots or stretch lanes",
          "[engine][voice][pool][M-MR-06]")
{
    TestBuffer shortBuf(voicetest::sine(128, 330.0, kRate, 0.4f));
    auto pool = std::make_unique<GlobalVoicePool>();
    auto stretch = std::make_unique<engine::voice::stretch::StretcherBank>();
    pool->prepare(kRate, kBlockFrames);
    stretch->prepare(kRate, kBlockFrames);
    pool->attachStretchBank(stretch.get());

    engine::mod::AmpEnvParams oneShotEnv {};
    oneShotEnv.attack = 0;
    oneShotEnv.hold = 0;
    oneShotEnv.release = 0;

    auto stretchParams = playback(0, engine::voice::kWholeSample, false);
    stretchParams.stretch = engine::voice::StretchMode::MasterTempo;

    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 64; ++i)
        {
            engine::notes::NoteEvent ev {};
            ev.rack = static_cast<std::uint8_t>(i % 8);
            ev.track = static_cast<std::uint8_t>((i / 8) % base::kTracks);
            ev.velocity = 110;
            ev.kind = engine::notes::NoteKind::On;
            ev.noteId = 1000 + i;
            const int slot = pool->trigger(ev, (i % 3) + 1, shortBuf.get(), stretchParams, oneShotEnv, 0.0f, false);
            REQUIRE(slot >= 0);
            REQUIRE(slot < base::kGlobalVoices);
        }
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    CHECK(pool->activeCount() == base::kGlobalVoices);

    // Explicitly release Racks 0..3 via releaseRack -> click-free 2 ms fade-out (like fadeOutRack):
    // slots stay in release tail for the first block (no hard cut), then are reclaimed after 2..4 blocks.
    for (int rackRel = 0; rackRel < 4; ++rackRel)
        pool->releaseRack(rackRel, 0);
    CHECK(pool->activeCount() == base::kGlobalVoices);
    for (int rackRel = 0; rackRel < 4; ++rackRel)
    {
        CHECK(pool->voicesForRack(rackRel) != 0);
        CHECK(pool->activeTracksMask(rackRel) != 0);
    }

    // Drain the 2 ms (88-frame) release fade on Racks 0..3 across 4 blocks, then they must be clean.
    std::array<float, kBlockFrames> l {}, r {};
    for (int b = 0; b < 4; ++b)
    {
        stretch->beginBlock({});
        pool->prepareBlock(120.0, *stretch, 0, false, 0.0f, false, false, false, 0);
        for (int rack = 0; rack < 4; ++rack)
        {
            for (int t = 0; t < base::kTracks; ++t)
            {
                l.fill(0.0f);
                r.fill(0.0f);
                static_cast<void>(pool->renderTrack(rack, t, l.data(), r.data()));
            }
        }
    }
    for (int rackRel = 0; rackRel < 4; ++rackRel)
    {
        CHECK(pool->voicesForRack(rackRel) == 0);
        CHECK(pool->activeTracksMask(rackRel) == 0);
    }

    // Let remaining short voices prime and finish naturally across Racks 4..7.
    for (int b = 0; b < 32; ++b)
    {
        stretch->beginBlock({});
        pool->prepareBlock(120.0, *stretch, 0, false, 0.0f, false, false, false, 0);
        for (int rack = 4; rack < 8; ++rack)
        {
            for (int t = 0; t < base::kTracks; ++t)
            {
                l.fill(0.0f);
                r.fill(0.0f);
                static_cast<void>(pool->renderTrack(rack, t, l.data(), r.data()));
            }
        }
    }

    CHECK(pool->activeCount() == 0);
    CHECK(pool->activeScenesMask() == 0);
    for (int rack = 0; rack < base::kRacks; ++rack)
    {
        CHECK(pool->voicesForRack(rack) == 0);
        CHECK(pool->activeTracksMask(rack) == 0);
    }
    CHECK(stretch->leasedLanesMask() == 0u);

    pool->hardStop();
    CHECK(pool->activeCount() == 0);
    CHECK(stretch->leasedLanesMask() == 0u);
    for (int i = 0; i < base::kGlobalVoices; ++i)
        CHECK_FALSE(pool->slotMeta(i).occupied);
}

TEST_CASE("global_voice_pool.bug02: same-track retrigger reuses slot & stretch lane with smooth 2 ms crossfade",
          "[engine][voice][pool][bug-02]")
{
    TestBuffer buf(voicetest::sine(8192, 220.0, kRate, 0.5f), voicetest::sine(8192, 330.0, kRate, 0.5f));
    auto pool = std::make_unique<GlobalVoicePool>();
    auto stretch = std::make_unique<engine::voice::stretch::StretcherBank>();
    pool->prepare(kRate, kBlockFrames);
    stretch->prepare(kRate, kBlockFrames);
    pool->attachStretchBank(stretch.get());
    stretch->setSampleTempo(1, 2, 120.0f);

    engine::mod::AmpEnvParams sustainEnv {};
    sustainEnv.attack = 0;
    sustainEnv.hold = 128; // INF
    sustainEnv.release = 64;

    auto params = playback(0, engine::voice::kWholeSample, true);
    params.stretch = engine::voice::StretchMode::MasterTempo;

    std::vector<float> rendered;
    rendered.reserve(100 * kBlockFrames);
    std::array<float, kBlockFrames> l {}, r {};

    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 100; ++i)
        {
            engine::notes::NoteEvent ev {};
            ev.rack = 1;
            ev.track = 2;
            ev.velocity = 127;
            ev.kind = engine::notes::NoteKind::On;
            ev.frame = 0;
            ev.noteId = 500 + i;
            const int slot = pool->trigger(ev, 0, buf.get(), params, sustainEnv, 0.0f, false);
            REQUIRE(slot >= 0);
            REQUIRE(pool->activeCount() == 1);
            REQUIRE(std::popcount(stretch->leasedLanesMask()) == 1);

            stretch->beginBlock({});
            pool->prepareBlock(120.0, *stretch, 1, false, 0.0f, false, false, false, 0);
            l.fill(0.0f);
            r.fill(0.0f);
            REQUIRE(pool->renderTrack(1, 2, l.data(), r.data()));
            rendered.insert(rendered.end(), l.begin(), l.end());
        }
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    CHECK(pool->activeCount() == 1);
    CHECK(std::popcount(stretch->leasedLanesMask()) == 1);
    CHECK(maxStep(rendered, 0, rendered.size()) <= 0.05f);
}

TEST_CASE("global_voice_pool.bug02: cross-track steal leaks zero tail audio onto stolen slot's pre-trigger frames",
          "[engine][voice][pool][bug-02]")
{
    TestBuffer fullDc(std::vector<float>(8192, 1.0f));
    TestBuffer zeroBuf(std::vector<float>(8192, 0.0f));
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);

    // Fill 48 voices across Racks 0..2 playing full-scale 1.0f audio.
    for (int i = 0; i < base::kGlobalVoices; ++i)
    {
        const int r = (i / base::kTracks) % 3;
        const int t = i % base::kTracks;
        REQUIRE(pool->trigger(r, t, 0, fullDc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 0.0f,
                              0.9f) == i);
    }
    std::array<float, kBlockFrames> l {}, r {};
    for (int rack = 0; rack < 3; ++rack)
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(pool->renderTrack(rack, t, l.data(), r.data()));

    // Put (0, 0) into release tail so Tier-1 deterministically steals slot 0 while its audio is still ~1.0f.
    pool->releaseTrack(0, 0, 0);
    const int stolen = pool->trigger(5, 7, 0, zeroBuf.get(), playback(0, engine::voice::kWholeSample, true), 0.0f,
                                     /*frame=*/24, /*tailGain=*/1.0f, /*envPeak=*/0.9f);
    REQUIRE(stolen == 0);

    l.fill(0.0f);
    r.fill(0.0f);
    REQUIRE(pool->renderTrack(5, 7, l.data(), r.data()));
    for (int f = 0; f < kBlockFrames; ++f)
    {
        INFO("frame " << f);
        CHECK(l[static_cast<std::size_t>(f)] == 0.0f);
        CHECK(r[static_cast<std::size_t>(f)] == 0.0f);
    }
}

TEST_CASE("global_voice_pool.bug02: quiet-valley peakEnv is preserved across silent blocks and beats low-peak / tail slots",
          "[engine][voice][pool][bug-02]")
{
    std::vector<float> valleySamples(4096, 0.0f);
    std::fill_n(valleySamples.begin(), kBlockFrames, 0.8f); // loud transient, then silent quiet valley
    TestBuffer valleyBuf(valleySamples);
    TestBuffer lowDc(std::vector<float>(4096, 0.05f));
    TestBuffer highDc(std::vector<float>(4096, 0.70f));

    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);

    REQUIRE(pool->trigger(0, 0, 0, valleyBuf.get(), playback(), 0.0f, 0, 0.0f, 0.8f) == 0);
    REQUIRE(pool->trigger(0, 1, 0, lowDc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 0.0f, 0.05f) == 1);
    for (int i = 2; i < base::kGlobalVoices; ++i)
    {
        const int r = (i / base::kTracks) % 3;
        const int t = i % base::kTracks;
        REQUIRE(pool->trigger(r, t, 0, highDc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 0.0f,
                              0.70f) == i);
    }

    std::array<float, kBlockFrames> l {}, r {};
    for (int b = 0; b < 8; ++b)
    {
        for (int i = 0; i < base::kGlobalVoices; ++i)
        {
            const int rack = (i / base::kTracks) % 3;
            const int t = i % base::kTracks;
            l.fill(0.0f);
            r.fill(0.0f);
            static_cast<void>(pool->renderTrack(rack, t, l.data(), r.data()));
        }
    }

    // Slot 0 rendered 1 loud block (0.8f) + 7 silent quiet-valley blocks while pool was at full 48 voices:
    // peakEnv must NOT collapse to 0.0f in one block.
    REQUIRE(pool->slotMeta(0).occupied);
    CHECK(pool->slotMeta(0).peakEnv > 0.5f);

    // Release slot 2 (peak ~0.70f) into tail: Tier-1 steals tail slot 2 first, then Tier-4 steals slot 1 (0.05f),
    // leaving quiet-valley slot 0 intact!
    pool->releaseTrack(0, 2, 0);
    REQUIRE(pool->slotMeta(2).inReleaseTail);
    REQUIRE(pool->slotMeta(2).peakEnv > 0.0f);

    const int stealTail = pool->trigger(7, 0, 0, highDc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0,
                                        0.0f, 0.9f);
    CHECK(stealTail == 2);
    const int stealLow = pool->trigger(7, 1, 0, highDc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0,
                                       0.0f, 0.9f);
    CHECK(stealLow == 1);
    CHECK(pool->slotMeta(0).occupied);
    CHECK(pool->slotMeta(0).scene == 0);
    CHECK(pool->slotMeta(0).track == 0);
}

TEST_CASE("global_voice_pool.bug04a: fadeOutRack renders click-free 2 ms fadeout and frees rack slots",
          "[engine][voice][pool][bug-04a]")
{
    TestBuffer dc(std::vector<float>(8192, 1.0f));
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);

    REQUIRE(pool->trigger(1, 0, 0, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 0.0f, 1.0f) >= 0);
    REQUIRE(pool->trigger(1, 3, 0, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 0.0f, 1.0f) >= 0);
    REQUIRE(pool->activeCount() == 2);

    std::vector<float> trk0, trk3;
    auto renderBoth = [&] {
        std::array<float, kBlockFrames> l {}, r {};
        pool->renderTrack(1, 0, l.data(), r.data());
        trk0.insert(trk0.end(), l.begin(), l.end());
        l.fill(0.0f);
        r.fill(0.0f);
        pool->renderTrack(1, 3, l.data(), r.data());
        trk3.insert(trk3.end(), l.begin(), l.end());
    };

    renderBoth();
    CHECK(trk0.back() == 1.0f);
    CHECK(trk3.back() == 1.0f);

    pool->fadeOutRack(1, 0);
    for (int b = 0; b < 3; ++b)
        renderBoth();

    CHECK(maxStep(trk0, 0, trk0.size()) <= 1.0f / 88.0f + 1e-6f);
    CHECK(maxStep(trk3, 0, trk3.size()) <= 1.0f / 88.0f + 1e-6f);
    CHECK(trk0[kBlockFrames + 87] == 0.0f);
    CHECK(trk3[kBlockFrames + 87] == 0.0f);
    CHECK(pool->activeCount() == 0);
    CHECK(pool->voicesForRack(1) == 0);

    // Engine integration: muting Rack 1 triggers fadeOutRack() during processBlock() and frees its voices cleanly.
    auto engine = std::make_unique<engine::Engine>();
    engine->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*engine);
    REQUIRE(bridge.installSample(1, 0, dc.get()));
    engine->processBlock();
    REQUIRE(engine->voicePool().trigger(1, 0, 0, dc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0,
                                        0.0f, 1.0f) >= 0);
    std::vector<float> mainOut;
    for (int b = 0; b < 2; ++b)
    {
        engine->processBlock();
        mainOut.insert(mainOut.end(), std::begin(engine->buffers().mainBus.l), std::end(engine->buffers().mainBus.l));
    }
    REQUIRE(engine->voicePool().activeCount() == 1);
    const float steady = std::fabs(mainOut[2 * kBlockFrames - 1]);
    REQUIRE(steady > 0.5f);

    engine::mix::RackBusParams muteRack1 {};
    muteRack1.mute = true;
    REQUIRE(bridge.setRackBus(0, 1, muteRack1));
    for (int b = 0; b < 8; ++b)
    {
        engine->processBlock();
        mainOut.insert(mainOut.end(), std::begin(engine->buffers().mainBus.l), std::end(engine->buffers().mainBus.l));
    }
    // Both voicePool_.fadeOutRack() and Mixer::rackMute_ apply 2 ms (88-frame) linear fades;
    // their product (1 - k/88)^2 has max sample-to-sample step steady * (1 - (87/88)^2) < steady * (2/88).
    CHECK(maxStep(mainOut, 0, mainOut.size()) <= steady * (2.0f / 88.0f) + 1e-4f);
    CHECK(mainOut.back() == 0.0f);
    CHECK(engine->voicePool().activeCount() == 0);
}

TEST_CASE("global_voice_pool.bug04b: MasterTempo Start::Deferred preserves AmpEnvelope until next block audio begins",
          "[engine][voice][pool][bug-04b]")
{
    TestBuffer dc(std::vector<float>(8192, 0.5f));
    auto pool = std::make_unique<GlobalVoicePool>();
    auto stretch = std::make_unique<engine::voice::stretch::StretcherBank>();
    pool->prepare(kRate, kBlockFrames);
    stretch->prepare(kRate, kBlockFrames);
    pool->attachStretchBank(stretch.get());
    for (int r = 0; r < 3; ++r)
        stretch->setSampleTempo(r, 0, 120.0f);

    engine::mod::AmpEnvParams fastEnv {};
    fastEnv.attack = 0;
    fastEnv.hold = 0;
    fastEnv.release = 0; // 32-frame minimum release floor: would completely vanish in 1 block if ticked while deferred

    auto params = playback(0, engine::voice::kWholeSample, true);
    params.stretch = engine::voice::StretchMode::MasterTempo;

    std::array<int, 3> slots {};
    for (int r = 0; r < 3; ++r)
    {
        engine::notes::NoteEvent ev {};
        ev.rack = static_cast<std::uint8_t>(r);
        ev.track = 0;
        ev.velocity = 127;
        ev.kind = engine::notes::NoteKind::On;
        ev.noteId = 900 + r;
        slots[static_cast<std::size_t>(r)] = pool->trigger(ev, 0, dc.get(), params, fastEnv, 0.0f, false);
        REQUIRE(slots[static_cast<std::size_t>(r)] >= 0);
    }

    auto peakOf = [](const std::array<float, kBlockFrames>& x) {
        float p = 0.0f;
        for (float v : x)
            p = std::max(p, std::fabs(v));
        return p;
    };

    // Block 0: kMaxPrimesPerBlock=2 primes Racks 0 & 1; Rack 2 is deferred by 1 block.
    stretch->beginBlock({});
    pool->prepareBlock(120.0, *stretch, 0, false, 0.0f, false, false, false, 0);
    std::array<float, kBlockFrames> l0 {}, r0 {}, l1 {}, r1 {}, l2 {}, r2 {};
    CHECK(pool->renderTrack(0, 0, l0.data(), r0.data()));
    CHECK(pool->renderTrack(1, 0, l1.data(), r1.data()));
    static_cast<void>(pool->renderTrack(2, 0, l2.data(), r2.data()));

    CHECK(peakOf(l0) > 0.1f);
    CHECK(peakOf(l1) > 0.1f);
    CHECK(peakOf(l2) == 0.0f);
    REQUIRE(pool->slotMeta(slots[2]).occupied);
    CHECK(pool->slotVoice(slots[2])->deferred());

    // Block 1: Rack 2 primes and renders full envelope-synchronized audio (NOT silently killed on block 0!).
    stretch->beginBlock({});
    pool->prepareBlock(120.0, *stretch, 0, false, 0.0f, false, false, false, 0);
    l2.fill(0.0f);
    r2.fill(0.0f);
    CHECK(pool->renderTrack(2, 0, l2.data(), r2.data()));
    CHECK_FALSE(pool->slotVoice(slots[2])->deferred());
    CHECK(peakOf(l2) > 0.1f);

    // Subsequent blocks: all 3 one-shot fastEnv voices complete and release their slots & stretch lanes.
    for (int b = 0; b < 6; ++b)
    {
        stretch->beginBlock({});
        pool->prepareBlock(120.0, *stretch, 0, false, 0.0f, false, false, false, 0);
        for (int rack = 0; rack < 3; ++rack)
        {
            l2.fill(0.0f);
            r2.fill(0.0f);
            static_cast<void>(pool->renderTrack(rack, 0, l2.data(), r2.data()));
        }
    }
    CHECK(pool->activeCount() == 0);
    CHECK(stretch->leasedLanesMask() == 0u);
}

TEST_CASE("global_voice_pool.steal_tail: cross-track steal under softVoiceCap drop fades victim over 2 ms with strict rack isolation",
          "[engine][voice][pool][steal-tail]")
{
    TestBuffer fullDc(std::vector<float>(8192, 1.0f));
    TestBuffer zeroBuf(std::vector<float>(8192, 0.0f));
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(kRate, kBlockFrames);

    // Populate 32 voices across Racks 0..1 (full-scale 1.0f DC), matching kSoftVoiceCap (32).
    for (int i = 0; i < base::kSoftVoiceCap; ++i)
    {
        const int r = i / base::kTracks;
        const int t = i % base::kTracks;
        const float envPeak = (r == 0 && t == 0) ? 0.05f : 0.90f; // lowest peak on (0, 0) for deterministic Tier-4 victim
        REQUIRE(pool->trigger(r, t, 0, fullDc.get(), playback(0, engine::voice::kWholeSample, true), 0.0f, 0, 0.0f,
                              envPeak) == i);
    }

    // Render steady state across all 32 voices; record Rack 0 Track 0 steady 1.0f block.
    std::vector<float> victimL;
    victimL.reserve(4 * kBlockFrames);
    std::array<float, kBlockFrames> l {}, r {};
    for (int rack = 0; rack < 2; ++rack)
    {
        for (int t = 0; t < base::kTracks; ++t)
        {
            l.fill(0.0f);
            r.fill(0.0f);
            REQUIRE(pool->renderTrack(rack, t, l.data(), r.data()));
            if (rack == 0 && t == 0)
                victimL.insert(victimL.end(), l.begin(), l.end());
        }
    }
    REQUIRE(victimL.back() == 1.0f);

    // Drop softVoiceCap 48 -> 32 (simulating DspBudgetGovernor dspHigh) and trigger a cross-rack steal on Rack 5 Track 7.
    pool->setSoftVoiceCap(base::kSoftVoiceCap);
    // Gate Rack 0 so (0, 0) (oldest in Rack 0) is deterministically stolen while still playing full-scale 1.0f DC.
    pool->setGatedRacksMask(static_cast<std::uint16_t>(1u << 0));

    int stolenSlot = -1;
    std::array<bool, 3> victimRendered {};
    std::array<bool, 3> thiefRendered {};
    std::array<bool, 3> otherRendered {};
    std::array<std::array<float, kBlockFrames>, 3> victimBlocksL {};
    std::array<std::array<float, kBlockFrames>, 3> thiefBlocksL {};
    std::array<std::array<float, kBlockFrames>, 3> thiefBlocksR {};
    {
        base::rt::ScopedRealtimeThread rt;
        stolenSlot = pool->trigger(5, 7, 0, zeroBuf.get(), playback(0, engine::voice::kWholeSample, true), 0.0f,
                                   /*frame=*/16, /*tailGain=*/1.0f, /*envPeak=*/0.9f);

        // Victim (0, 0) receives a click-free 2 ms (88-frame) linear fade-out tail on its own (scene, track).
        for (int b = 0; b < 3; ++b)
        {
            const auto bi = static_cast<std::size_t>(b);
            l.fill(0.0f);
            r.fill(0.0f);
            victimRendered[bi] = pool->renderTrack(0, 0, l.data(), r.data());
            victimBlocksL[bi] = l;

            thiefBlocksL[bi].fill(0.0f);
            thiefBlocksR[bi].fill(0.0f);
            thiefRendered[bi] = pool->renderTrack(5, 7, thiefBlocksL[bi].data(), thiefBlocksR[bi].data());

            std::array<float, kBlockFrames> otherL {}, otherR {};
            otherRendered[bi] = pool->renderTrack(6, 0, otherL.data(), otherR.data());
        }
    }

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
    REQUIRE(stolenSlot == 0);
    for (int b = 0; b < 3; ++b)
    {
        const auto bi = static_cast<std::size_t>(b);
        if (b < 2)
            CHECK(victimRendered[bi]); // 16 + 88 = 104 frames spans 2 blocks
        else
            CHECK_FALSE(victimRendered[bi]); // cleanly reaped after 2 blocks
        victimL.insert(victimL.end(), victimBlocksL[bi].begin(), victimBlocksL[bi].end());

        // Strict rack isolation: thief Rack 5 Track 7 (zeroBuf) MUST NEVER receive victim StealTail audio.
        REQUIRE(thiefRendered[bi]);
        for (int f = 0; f < kBlockFrames; ++f)
        {
            INFO("block " << b << " frame " << f);
            CHECK(thiefBlocksL[bi][static_cast<std::size_t>(f)] == 0.0f);
            CHECK(thiefBlocksR[bi][static_cast<std::size_t>(f)] == 0.0f);
        }

        // Unrelated silent Rack 6 Track 0 stays silent.
        CHECK_FALSE(otherRendered[bi]);
    }

    // Smooth 2 ms (88-frame) fade-out: no hard step-cut (max step <= 1/88) and reaches 0.0f after stealFrame + 88.
    CHECK(maxStep(victimL, 0, victimL.size()) <= 1.0f / 88.0f + 1e-5f);
    CHECK(victimL[kBlockFrames + 16] == Catch::Approx(1.0f).margin(0.02f));
    CHECK(victimL[kBlockFrames + 16 + 44] == Catch::Approx(0.5f).margin(0.03f));
    CHECK(victimL[kBlockFrames + 16 + 88] == 0.0f);
}
