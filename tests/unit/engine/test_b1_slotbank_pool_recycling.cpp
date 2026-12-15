// B1 slot-bank pool recycling: hot-swap instances flow retireReleased -> DevicePool::collect ->
// DevicePool::acquire with their descriptor intact, and a full retire ring retains outbox entries
// until collect() frees space. Engine DAG: FxSlotBank plus fx registry helpers only.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/fx/FxSlotBank.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr std::uint64_t kGrace = fx::DevicePool::kGraceBlocks;

class BankCountingEffect final : public fx::EffectBase
{
public:
    static inline int s_live = 0;

    static void resetStats() noexcept { s_live = 0; }

    BankCountingEffect() { ++s_live; }
    ~BankCountingEffect() override { --s_live; }

    void prepare(double, int) override {}
    void reset() noexcept override {}
    void setParam(int, float) noexcept override {}
    void setOption(int, int) noexcept override {}
    void process(float* left, float* right, const fx::ProcessContext&) noexcept override
    {
        (void) left;
        (void) right;
    }
};

std::unique_ptr<fx::EffectBase> makeBankCounting()
{
    return std::make_unique<BankCountingEffect>();
}

fx::EffectRegistry countingRegistry()
{
    fx::EffectRegistry reg;
    for (int i = 0; i < 2; ++i)
    {
        fx::EffectDescriptor d{};
        d.id = i == 0 ? "b1bankA" : "b1bankB";
        d.name = i == 0 ? "B1 BANK A" : "B1 BANK B";
        d.slots = fx::kAllSlotKinds;
        d.params = {"", "", "", "", "", ""};
        d.create = &makeBankCounting;
        const bool added = reg.add(d);
        (void) added;
    }
    return reg;
}

int typeIndex(std::span<const fx::EffectDescriptor* const> list, std::string_view id)
{
    return fx::typeIndexOf(list, id);
}
} // namespace

TEST_CASE("b1.slotbank: hot-swap recycling keeps descriptor and hits without destroying", "[b1][pool]")
{
    BankCountingEffect::resetStats();
    const fx::EffectRegistry reg = countingRegistry();

    engine::fxbank::FxSlotBank bank;
    bank.build(reg, {}, fx::Instances::OnDemand);
    REQUIRE(bank.prepare(44100.0, kN));
    CHECK(bank.instances() == fx::Instances::OnDemand);

    const int phys = 0;
    const auto types = bank.types(fx::SlotKind::Insert);
    const int tA = typeIndex(types, "b1bankA");
    const int tB = typeIndex(types, "b1bankB");
    REQUIRE(tA >= 0);
    REQUIRE(tB >= 0);
    const fx::EffectDescriptor* descA = types[static_cast<std::size_t>(tA)];

    auto& pool = bank.devicePool();
    CHECK(pool.createdCount() == 0);
    CHECK(pool.recycledCount() == 0);
    CHECK(pool.destroyedCount() == 0);

    auto instA = bank.acquireInstancePhysical(phys, tA);
    REQUIRE(instA != nullptr);
    CHECK(pool.createdCount() == 1);
    CHECK(pool.acquireMisses() == 1);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.adoptPhysical(phys, tA, instA.release()) == nullptr);
    }

    auto instB = bank.acquireInstancePhysical(phys, tB);
    REQUIRE(instB != nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.adoptPhysical(phys, tB, instB.release()) == nullptr);
    }
    CHECK(bank.physicalSlot(phys).hasReleased());

    const std::uint64_t block = 100;
    bank.retireReleased(block);
    CHECK_FALSE(bank.physicalSlot(phys).hasReleased());

    CHECK(pool.collect(block) == 0);
    CHECK(pool.collect(block + 1) == 0);
    CHECK(pool.collect(block + kGrace) == 1);
    CHECK(pool.pendingCount() == 0);
    CHECK(pool.recycledCount() == 1);
    CHECK(pool.destroyedCount() == 0);
    CHECK(pool.pooledCount() == 1);

    auto reacquired = bank.acquireInstancePhysical(phys, tA);
    REQUIRE(reacquired != nullptr);
    CHECK(reacquired.get() != nullptr);
    CHECK(pool.acquireHits() > 0);
    CHECK(pool.recycledCount() > 0);
    CHECK(pool.destroyedCount() == 0);
    CHECK(pool.createdCount() == 2);
    CHECK(descA != nullptr);

    reacquired.reset();
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}

TEST_CASE("b1.slotbank: full retire ring retains outbox and drains cleanly after collect", "[b1][pool]")
{
    BankCountingEffect::resetStats();
    const fx::EffectRegistry reg = countingRegistry();

    engine::fxbank::FxSlotBank bank;
    bank.build(reg, {}, fx::Instances::OnDemand);
    REQUIRE(bank.prepare(44100.0, kN));

    const int phys = 0;
    const auto types = bank.types(fx::SlotKind::Insert);
    const int tA = typeIndex(types, "b1bankA");
    const int tB = typeIndex(types, "b1bankB");
    REQUIRE(tA >= 0);
    REQUIRE(tB >= 0);
    const fx::EffectDescriptor* descA = types[static_cast<std::size_t>(tA)];
    REQUIRE(descA != nullptr);

    auto& pool = bank.devicePool();

    auto instA = bank.acquireInstancePhysical(phys, tA);
    auto instB = bank.acquireInstancePhysical(phys, tB);
    REQUIRE(instA != nullptr);
    REQUIRE(instB != nullptr);
    {
        base::rt::ScopedRealtimeThread rt;
        CHECK(bank.adoptPhysical(phys, tA, instA.release()) == nullptr);
        CHECK(bank.adoptPhysical(phys, tB, instB.release()) == nullptr);
    }
    REQUIRE(bank.physicalSlot(phys).hasReleased());
    [[maybe_unused]] const int outboxBefore = bank.physicalSlot(phys).outboxCount();
    CHECK(outboxBefore == 1);

    std::size_t filled = 0;
    for (std::size_t i = 0; i < fx::DevicePool::kRetireCapacity; ++i)
    {
        auto e = descA->create();
        REQUIRE(e != nullptr);
        e->prepare(44100.0, kN);
        bool ok = false;
        {
            base::rt::ScopedRealtimeThread rt;
            ok = pool.retire(e.release(), descA, 0, 44100.0, kN);
        }
        if (! ok)
            break;
        ++filled;
    }
    CHECK(filled == fx::DevicePool::kRetireCapacity);
    CHECK_FALSE(pool.canRetire());

    {
        auto extra = descA->create();
        REQUIRE(extra != nullptr);
        extra->prepare(44100.0, kN);
        fx::EffectBase* rawExtra = extra.release();
        bool ok = true;
        {
            base::rt::ScopedRealtimeThread rt;
            ok = pool.retire(rawExtra, descA, 0, 44100.0, kN);
        }
        CHECK_FALSE(ok);
        CHECK(pool.retireFullCount() > 0);
        delete rawExtra;
    }

    const std::uint64_t block = 50;
    bank.retireReleased(block);
    CHECK(bank.physicalSlot(phys).hasReleased());
    CHECK(bank.physicalSlot(phys).outboxCount() == outboxBefore);
    CHECK(pool.retireFullCount() > 0);

    CHECK(pool.collect(block + kGrace) == filled);
    CHECK(pool.pendingCount() == 0);
    CHECK(pool.canRetire());
    CHECK(bank.physicalSlot(phys).hasReleased());

    bank.retireReleased(block);
    CHECK_FALSE(bank.physicalSlot(phys).hasReleased());
    CHECK(bank.physicalSlot(phys).outboxCount() == 0);

    [[maybe_unused]] const std::uint64_t recycledBefore = pool.recycledCount();
    [[maybe_unused]] const std::uint64_t destroyedBefore = pool.destroyedCount();
    CHECK(pool.collect(block + kGrace) == 1);
    CHECK(pool.pendingCount() == 0);
    CHECK(pool.recycledCount() + pool.destroyedCount() == recycledBefore + destroyedBefore + 1);
    CHECK(pool.canRetire());
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == 0);
#endif
}
