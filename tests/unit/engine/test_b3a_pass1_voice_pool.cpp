#include "base/Limits.h"
#include "engine/voice/GlobalVoicePool.h"

#include <catch_amalgamated.hpp>

#include <memory>

using engine::voice::GlobalVoicePool;

namespace
{
// Deterministic fill: slot i gets (scene, track) spread across the rack grid, all with the same peak.
void fillSlots(GlobalVoicePool& pool, int count)
{
    for (int i = 0; i < count; ++i)
    {
        const int s = (i / base::kTracks) % base::kScenes;
        const int t = i % base::kTracks;
        REQUIRE(pool.allocateSlot(s, t, 0, 0.5f, false) == i);
    }
}
} // namespace

TEST_CASE("b3a.global_voice_pool: 64-voice allocation, stealing and softVoiceCap 48 enforcement",
          "[b3a][engine][voice][pool]")
{
    auto pool = std::make_unique<GlobalVoicePool>();
    pool->prepare(base::kEngineRate, engine::kBlockFrames);

    CHECK(base::kGlobalVoices == 64);
    CHECK(base::kSoftVoiceCap == 48);
    CHECK(pool->softVoiceCap() == base::kGlobalVoices);

    // Default cap 64: every allocation takes a free slot in order until the pool is full.
    fillSlots(*pool, base::kGlobalVoices);
    CHECK(pool->activeCount() == base::kGlobalVoices);

    // Full pool: slot 63 (MSB bit 1ULL << 63) is occupied and allocator steals deterministically (Tier 4: oldest wins).
    CHECK(pool->slotMeta(base::kGlobalVoices - 1).occupied);
    CHECK(pool->allocateSlot(4, 4, 0, 0.9f, false) == 0);
    CHECK(pool->activeCount() == base::kGlobalVoices);

    pool->hardStop();
    CHECK(pool->activeCount() == 0);

    // Governor dspHigh cap 48: the 49th voice steals an occupied slot even though 16 slots are still free.
    pool->setSoftVoiceCap(base::kSoftVoiceCap);
    CHECK(pool->softVoiceCap() == base::kSoftVoiceCap);
    fillSlots(*pool, base::kSoftVoiceCap);
    CHECK(pool->activeCount() == base::kSoftVoiceCap);
    CHECK(pool->allocateSlot(4, 4, 0, 0.9f, false) == 0);
    CHECK(pool->activeCount() == base::kSoftVoiceCap);

    // Free slots are only handed out below the cap: dropping the cap back to 64 lets the free tail fill first.
    pool->setSoftVoiceCap(base::kGlobalVoices);
    for (int i = base::kSoftVoiceCap; i < base::kGlobalVoices; ++i)
    {
        const int s = (i / base::kTracks) % base::kScenes;
        const int t = i % base::kTracks;
        REQUIRE(pool->allocateSlot(s, t, 0, 0.5f, false) == i);
    }
    CHECK(pool->activeCount() == base::kGlobalVoices);
    CHECK(pool->slotMeta(base::kGlobalVoices - 1).occupied);
    CHECK(pool->slotMeta(base::kGlobalVoices - 1).scene == ((base::kGlobalVoices - 1) / base::kTracks) % base::kScenes);
    CHECK(pool->slotMeta(base::kGlobalVoices - 1).track == (base::kGlobalVoices - 1) % base::kTracks);
    CHECK(pool->allocateSlot(4, 5, 0, 0.9f, false) == 1); // full again: next-oldest Tier-4 victim

    // Culling slot 63's (scene, track) frees only the MSB bit; next allocation reuses slot 63 cleanly.
    const int lastS = (base::kGlobalVoices - 1) / base::kTracks % base::kScenes;
    const int lastT = (base::kGlobalVoices - 1) % base::kTracks;
    pool->cullTrack(lastS, lastT);
    CHECK_FALSE(pool->slotMeta(base::kGlobalVoices - 1).occupied);
    CHECK(pool->activeCount() == base::kGlobalVoices - 1);
    CHECK(pool->allocateSlot(5, 1, 0, 0.5f, false) == base::kGlobalVoices - 1);
    CHECK(pool->activeCount() == base::kGlobalVoices);

    pool->hardStop();
    CHECK(pool->activeCount() == 0);
    for (int i = 0; i < base::kGlobalVoices; ++i)
        CHECK_FALSE(pool->slotMeta(i).occupied);
}
