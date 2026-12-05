// fx::DevicePool: OnDemand vs AllTypes allocation policy, acquire/prewarm, wait-free retire, and kGraceBlocks = 2.
#include "fx/DevicePool.h"

#include "base/rt/RealtimeContract.h"
#include "fx/EffectRegistry.h"

#include <catch_amalgamated.hpp>

#include <memory>
#include <vector>

TEST_CASE("fx.DevicePool: acquire, prewarm, wait-free retire and kGraceBlocks=2 under OnDemand vs AllTypes",
          "[fx][device-pool]")
{
    const auto* filterDesc = fx::EffectRegistry::builtin().find("filter");
    REQUIRE(filterDesc != nullptr);
    STATIC_REQUIRE(fx::DevicePool::kGraceBlocks == 2);

    SECTION("OnDemand prewarms, acquires, enforces grace >= 2 blocks, and recycles up to maxPooledPerType")
    {
        fx::DevicePool pool;
        pool.prepare(44100.0, base::kBlockFrames, fx::AllocationMode::OnDemand, /*maxPooledPerType=*/2);
        CHECK(pool.mode() == fx::AllocationMode::OnDemand);

        // Prewarm up to cap (requesting 4 when cap is 2 creates 2).
        CHECK(pool.prewarm(filterDesc, 4) == 2);
        CHECK(pool.pooledCount() == 2);
        CHECK(pool.createdCount() == 2);

        // Acquire reuses prewarmed instances without new creation.
        auto instA = pool.acquire(filterDesc);
        auto instB = pool.acquire(filterDesc);
        REQUIRE(instA != nullptr);
        REQUIRE(instB != nullptr);
        CHECK(pool.pooledCount() == 0);
        CHECK(pool.createdCount() == 2);

        // Acquiring a 3rd creates one more.
        auto instC = pool.acquire(filterDesc);
        REQUIRE(instC != nullptr);
        CHECK(pool.createdCount() == 3);

        // Audio thread retires instA at block 10, instB at block 10, instC at block 10 (wait-free).
        fx::EffectBase* rawA = instA.release();
        fx::EffectBase* rawB = instB.release();
        fx::EffectBase* rawC = instC.release();
        {
            base::rt::ScopedRealtimeThread rt;
            CHECK(pool.retire(rawA, filterDesc, 10));
            CHECK(pool.retire(rawB, filterDesc, 10));
            CHECK(pool.retire(rawC, filterDesc, 10));
        }

        // Before 2 blocks (block 10 and block 11): nothing is recycled or destroyed.
        CHECK(pool.collect(10) == 0);
        CHECK(pool.pendingCount() == 3);
        CHECK(pool.pooledCount() == 0);
        CHECK(pool.recycledCount() == 0);
        CHECK(pool.destroyedCount() == 0);

        CHECK(pool.collect(11) == 0);
        CHECK(pool.pendingCount() == 3);
        CHECK(pool.recycledCount() == 0);
        CHECK(pool.destroyedCount() == 0);

        // At block 12 (>= retiredAt + 2): 2 are recycled (cap=2), 1 excess is destroyed.
        CHECK(pool.collect(12) == 3);
        CHECK(pool.pendingCount() == 0);
        CHECK(pool.pooledCount() == 2);
        CHECK(pool.recycledCount() == 2);
        CHECK(pool.destroyedCount() == 1);

        // Acquiring again reuses a recycled instance without increasing createdCount().
        auto reused = pool.acquire(filterDesc);
        REQUIRE(reused != nullptr);
        CHECK(pool.createdCount() == 3);
        CHECK(pool.pooledCount() == 1);
    }

    SECTION("AllTypes destroys retired instances once grace >= 2 blocks expires")
    {
        fx::DevicePool pool;
        pool.prepare(44100.0, base::kBlockFrames, fx::AllocationMode::AllTypes, 4);
        CHECK(pool.mode() == fx::AllocationMode::AllTypes);

        auto inst = pool.acquire(filterDesc);
        REQUIRE(inst != nullptr);
        fx::EffectBase* raw = inst.release();
        {
            base::rt::ScopedRealtimeThread rt;
            CHECK(pool.retire(raw, filterDesc, 5));
        }
        CHECK(pool.collect(6) == 0);
        CHECK(pool.pendingCount() == 1);
        CHECK(pool.collect(7) == 1);
        CHECK(pool.pendingCount() == 0);
        CHECK(pool.pooledCount() == 0);
        CHECK(pool.recycledCount() == 0);
        CHECK(pool.destroyedCount() == 1);
    }
}
