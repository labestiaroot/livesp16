// GlobalVoicePool (TWL-02.1): 48-voice shared pool across all 16 scenes x 16 tracks, 3-tier deterministic stealing,
// 2 ms click-free cut/release fades, adversarial boundary guards, NaN/denormal sanitization, Engine integration, and
// zero RT allocations under ScopedRealtimeThread.
#include "VoiceHarness.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/voice/GlobalVoicePool.h"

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
