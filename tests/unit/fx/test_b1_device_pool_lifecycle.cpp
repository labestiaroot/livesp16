// B1 DevicePool lifecycle: rate-aware re-prepare with a single reset, pool-full drops with
// acquire hits/misses, and FxProcessor trim outbox-full pressure. Pure fx DAG: no engine includes.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "fx/DevicePool.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <string>

namespace
{
constexpr int kN = base::kBlockFrames;

class CountingEffect final : public fx::EffectBase
{
public:
    static inline int s_live = 0;
    static inline int s_prepareCalls = 0;
    static inline int s_resetCalls = 0;
    static inline double s_lastRate = 0.0;
    static inline int s_lastBlock = 0;

    static void resetStats() noexcept
    {
        s_live = 0;
        s_prepareCalls = 0;
        s_resetCalls = 0;
        s_lastRate = 0.0;
        s_lastBlock = 0;
    }

    CountingEffect() { ++s_live; }
    ~CountingEffect() override { --s_live; }

    void prepare(double sampleRate, int maxBlock) override
    {
        ++s_prepareCalls;
        s_lastRate = sampleRate;
        s_lastBlock = maxBlock;
    }
    void reset() noexcept override { ++s_resetCalls; }
    void setParam(int, float) noexcept override {}
    void setOption(int, int) noexcept override {}
    void process(float* left, float* right, const fx::ProcessContext&) noexcept override
    {
        (void) left;
        (void) right;
    }
};

std::unique_ptr<fx::EffectBase> makeCounting()
{
    return std::make_unique<CountingEffect>();
}

fx::EffectDescriptor countingDesc(std::string_view id)
{
    fx::EffectDescriptor d{};
    d.id = id;
    d.name = "B1 COUNT";
    d.slots = fx::kAllSlotKinds;
    d.params = {"", "", "", "", "", ""};
    d.create = &makeCounting;
    return d;
}

void drainProcOutbox(fx::FxProcessor& proc)
{
    while (auto* e = proc.takeReleased())
        delete e;
}
} // namespace

TEST_CASE("b1.devicePool: recycled instance re-prepares on rate change with a single reset", "[b1][pool]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    CountingEffect::resetStats();
    const fx::EffectDescriptor desc = countingDesc("b1Counting");

    fx::DevicePool pool;
    pool.prepare(44100.0, kN, fx::AllocationMode::OnDemand, /*maxPooledPerType=*/16);

    auto inst = pool.acquire(&desc);
    REQUIRE(inst != nullptr);
    CHECK(pool.createdCount() == 1);
    CHECK(pool.acquireMisses() == 1);
    CHECK(pool.acquireHits() == 0);
    CHECK(CountingEffect::s_prepareCalls == 1);
    CHECK(CountingEffect::s_resetCalls == 1);
    CHECK(CountingEffect::s_lastRate == 44100.0);
    CHECK(CountingEffect::s_lastBlock == kN);

    const int preparesAfterAcquire = CountingEffect::s_prepareCalls;
    const int resetsAfterAcquire = CountingEffect::s_resetCalls;

    fx::EffectBase* raw = inst.release();
    bool retired = false;
    {
        base::rt::ScopedRealtimeThread rt;
        retired = pool.retire(raw, &desc, 10, 44100.0, kN);
    }
    CHECK(retired);

    CHECK(pool.collect(10) == 0);
    CHECK(pool.pendingCount() == 1);
    CHECK(CountingEffect::s_resetCalls == resetsAfterAcquire);
    CHECK(pool.collect(11) == 0);
    CHECK(pool.pendingCount() == 1);
    CHECK(CountingEffect::s_resetCalls == resetsAfterAcquire);

    CHECK(pool.collect(12) == 1);
    CHECK(pool.pendingCount() == 0);
    CHECK(pool.pooledCount() == 1);
    CHECK(pool.recycledCount() == 1);
    CHECK(pool.destroyedCount() == 0);
    CHECK(CountingEffect::s_resetCalls == resetsAfterAcquire);
    CHECK(CountingEffect::s_prepareCalls == preparesAfterAcquire);

    pool.setFormat(48000.0, 128);
    CHECK(pool.pooledCount() == 1);

    auto reacquired = pool.acquire(&desc);
    REQUIRE(reacquired != nullptr);
    CHECK(pool.rePreparedCount() == 1);
    CHECK(CountingEffect::s_prepareCalls == preparesAfterAcquire + 1);
    CHECK(CountingEffect::s_lastRate == 48000.0);
    CHECK(CountingEffect::s_lastBlock == 128);
    CHECK(CountingEffect::s_resetCalls == resetsAfterAcquire + 1);
    CHECK(pool.acquireHits() == 1);
    CHECK(pool.acquireMisses() == 1);
    CHECK(pool.createdCount() == 1);

    reacquired.reset();
    CHECK(CountingEffect::s_live == 0);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.devicePool: pool-full drops beyond cap with hits versus misses", "[b1][pool]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    CountingEffect::resetStats();
    const fx::EffectDescriptor desc = countingDesc("b1CountingCap");

    fx::DevicePool pool;
    pool.prepare(44100.0, kN, fx::AllocationMode::OnDemand, /*maxPooledPerType=*/2);

    auto a = pool.acquire(&desc);
    auto b = pool.acquire(&desc);
    auto c = pool.acquire(&desc);
    auto d = pool.acquire(&desc);
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);
    REQUIRE(c != nullptr);
    REQUIRE(d != nullptr);
    CHECK(pool.createdCount() == 4);
    CHECK(pool.acquireMisses() == 4);
    CHECK(pool.acquireHits() == 0);

    fx::EffectBase* ra = a.release();
    fx::EffectBase* rb = b.release();
    fx::EffectBase* rc = c.release();
    fx::EffectBase* rd = d.release();
    bool r1 = false;
    bool r2 = false;
    bool r3 = false;
    bool r4 = false;
    {
        base::rt::ScopedRealtimeThread rt;
        r1 = pool.retire(ra, &desc, 20, 44100.0, kN);
        r2 = pool.retire(rb, &desc, 20, 44100.0, kN);
        r3 = pool.retire(rc, &desc, 20, 44100.0, kN);
        r4 = pool.retire(rd, &desc, 20, 44100.0, kN);
    }
    CHECK(r1);
    CHECK(r2);
    CHECK(r3);
    CHECK(r4);

    CHECK(pool.collect(22) == 4);
    CHECK(pool.pendingCount() == 0);
    CHECK(pool.pooledCount() == 2);
    CHECK(pool.recycledCount() == 2);
    CHECK(pool.destroyedCount() == 2);
    CHECK(pool.poolFullDrops() == 2);
    CHECK(pool.poolFullDrops() > 0);

    auto h1 = pool.acquire(&desc);
    auto h2 = pool.acquire(&desc);
    REQUIRE(h1 != nullptr);
    REQUIRE(h2 != nullptr);
    CHECK(pool.createdCount() == 4);
    CHECK(pool.acquireHits() == 2);
    CHECK(pool.acquireMisses() == 4);
    CHECK(pool.pooledCount() == 0);

    h1.reset();
    h2.reset();
    CHECK(CountingEffect::s_live == 0);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b1.trim: outbox-full pressure reports deferred and drops without leaking", "[b1][pool]")
{
    STATIC_REQUIRE(fx::FxProcessor::kOutbox == 8);
    CountingEffect::resetStats();

    std::array<std::string, 12> ids{};
    for (std::size_t i = 0; i < ids.size(); ++i)
        ids[i] = "b1trim" + std::to_string(i);
    std::array<fx::EffectDescriptor, 12> descs{};
    for (std::size_t i = 0; i < descs.size(); ++i)
    {
        descs[i].id = ids[i];
        descs[i].name = "B1 TRIM";
        descs[i].slots = fx::kAllSlotKinds;
        descs[i].params = {"", "", "", "", "", ""};
        descs[i].create = &makeCounting;
    }
    std::array<const fx::EffectDescriptor*, 12> ptrs{};
    for (std::size_t i = 0; i < ptrs.size(); ++i)
        ptrs[i] = &descs[i];

    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    {
        fx::FxProcessor proc;
        proc.build(fx::SlotKind::Insert, ptrs, fx::Instances::OnDemand);
        REQUIRE(proc.prepare(44100.0, kN));

        for (int t = 0; t < static_cast<int>(ptrs.size()); ++t)
        {
            auto e = proc.makeInstance(t);
            REQUIRE(e != nullptr);
            fx::EffectBase* raw = e.release();
            fx::EffectBase* rejected = nullptr;
            {
                base::rt::ScopedRealtimeThread rt;
                rejected = proc.adopt(t, raw);
            }
            CHECK(rejected == nullptr);
        }

        CHECK(proc.outboxCount() == fx::FxProcessor::kOutbox);
        CHECK(proc.trimDeferredCount() > 0);
        CHECK(proc.outboxFullDrops() == 0);

        auto overflow = proc.makeInstance(0);
        REQUIRE(overflow != nullptr);
        fx::EffectBase* rawOverflow = overflow.release();
        bool pushed = true;
        {
            base::rt::ScopedRealtimeThread rt;
            pushed = proc.pushReleased({rawOverflow, ptrs[0]});
        }
        CHECK_FALSE(pushed);
        CHECK(proc.outboxFullDrops() > 0);
        CHECK(proc.outboxCount() == fx::FxProcessor::kOutbox);
        delete rawOverflow;

        fx::FxProcessor::ReleasedInstance got{};
        {
            base::rt::ScopedRealtimeThread rt;
            got = proc.takeReleasedWithDescriptor();
        }
        REQUIRE(got.instance != nullptr);
        CHECK(got.descriptor != nullptr);
        delete got.instance;
        got.instance = nullptr;

        fx::EffectBase* tail = nullptr;
        bool emptyPush = false;
        {
            base::rt::ScopedRealtimeThread rt;
            tail = proc.takeReleased();
            emptyPush = proc.pushReleased({nullptr, nullptr});
        }
        REQUIRE(tail != nullptr);
        CHECK(emptyPush);
        delete tail;
        drainProcOutbox(proc);
        CHECK(proc.outboxCount() == 0);
    }
    CHECK(CountingEffect::s_live == 0);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}
