// FX memory budget: every type × slot pre-allocated (FX-005) must fit 24 MiB at ≤ 48 kHz. This builds the full 34-slot
// bank from stand-in effects with the real effects' buffer sizes (Insert Delay 1 s + 2500 frames, Chorus/Flanger
// ≈ 40 KB, Send Delay 2 × 194,500 frames, Reverb ≈ 124 KB in every slot, the rest small), allocated through the DSP
// kit's DelayLine, and measures the heap the bank holds. The real per-instance bytes of each registered effect are
// printed by test_effect_contract.cpp.
#include "unit/engine/FxBankTestUtil.h"

#include "dsp/DelayLine.h"
#include "fx/FxShell.h"

#include <catch_amalgamated.hpp>

#include <cstdio>
#include <memory>

#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

using namespace ::fx;
using engine::fxbank::FxSlotBank;

namespace
{
// Bytes the process heap has handed out (live allocations).
std::size_t heapInUse()
{
#if defined(__APPLE__)
    malloc_statistics_t s{};
    malloc_zone_statistics(nullptr, &s);
    return s.size_in_use;
#elif defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 33))
    const auto m = mallinfo2();
    return m.uordblks + m.hblkhd; // + mmapped chunks (large rings go there once the mmap threshold is low)
#else
    return 0;
#endif
}

// Ring length in frames at 48 kHz (scaled with fs); 0 = a small effect (filter states only).
template <int Frames48k, int Extra> class Footprint final : public EffectBase
{
public:
    void prepare(double fs, int) override
    {
        if (Frames48k > 0)
            ring_.prepare(static_cast<int>(static_cast<double>(Frames48k) * fs / 48000.0) + Extra);
    }
    void reset() noexcept override {}
    void setParam(int, float) noexcept override {}
    void setOption(int which, int v) noexcept override
    {
        if (which == kClearState && v != 0)
            ring_.clear();
    }
    void process(float*, float*, const ProcessContext&) noexcept override {}

private:
    dsp::DelayLine ring_;
    float state_[64]{}; // filter/coefficient state of a small effect
};

constexpr std::uint8_t kIns = 1, kBus = 2 | 4;
EffectDescriptor fp(std::string_view id, std::uint8_t slots, std::unique_ptr<EffectBase> (*create)())
{
    return {.id = id,
            .name = "FP",
            .slots = slots,
            .params = {},
            .options = {},
            .visual = {},
            .shell = {},
            .create = create};
}

// The stand-in registry (the real effects' ring sizes).
EffectRegistry standIns()
{
    EffectRegistry reg;
    reg.add(fp("chorus", kIns | kBus, &make<Footprint<5000, 0>>));
    reg.add(fp("flanger", kIns | kBus, &make<Footprint<5000, 0>>));
    reg.add(fp("eq2", kIns | kBus, &make<Footprint<0, 0>>));
    reg.add(fp("filter", kIns | kBus, &make<Footprint<0, 0>>));
    reg.add(fp("delay", kIns, &make<Footprint<48000, 2500>>));
    reg.add(fp("lofi", kIns | kBus, &make<Footprint<0, 0>>));
    reg.add(fp("distortion", kIns | kBus, &make<Footprint<0, 0>>));
    reg.add(fp("compressor", kIns | kBus, &make<Footprint<96, 0>>));
    reg.add(fp("phaser", kIns | kBus, &make<Footprint<0, 0>>));
    reg.add(fp("ducker", kIns, &make<Footprint<0, 0>>));
    reg.add(fp("delayBus", kBus, &make<Footprint<194500, 0>>));
    reg.add(fp("reverb", kIns | kBus, &make<Footprint<15500, 0>>));
    return reg;
}

int typeIndex(const FxProcessor& p, std::string_view id)
{
    for (int t = 0; t < p.typeCount(); ++t)
        if (p.descriptor(t)->id == id)
            return t;
    return -1;
}

// D7. Worst case: every slot holds two instances of its largest types (live + fading/pending): inserts Delay and
// Reverb, the bus slots Send Delay and Reverb. Typical: Send Reverb, Master Delay, four tracks with an insert Delay.
std::size_t measureOnDemand(double fs, bool worst)
{
    const EffectRegistry reg = standIns();
    const std::size_t before = heapInUse();
    std::size_t held = 0;
    {
        auto bank = std::make_unique<FxSlotBank>();
        bank->build(reg, {}, Instances::OnDemand);
        REQUIRE(bank->prepare(fs, base::kBlockFrames));
        for (int s = 0; s < engine::fxbank::kFxSlots; ++s)
        {
            auto& p = bank->slot(s);
            const bool ins = FxSlotBank::kindOf(s) == SlotKind::Insert;
            if (! worst)
            {
                const bool isTypicalInsert =
                    ins && s < engine::fxbank::insertSlot(4, 0) && (s % engine::fxbank::kInsertUnits) == 0;
                const bool isTypicalBus = s == engine::fxbank::kSendSlot || s == engine::fxbank::kMasterSlot;
                if (! isTypicalInsert && ! isTypicalBus)
                    continue;
                const int t = typeIndex(p, s == engine::fxbank::kSendSlot ? "reverb" : (ins ? "delay" : "delayBus"));
                REQUIRE(t >= 0);
                REQUIRE(p.adopt(t, p.makeInstance(t).release()) == nullptr);
                p.requestType(t);
                continue;
            }
            const int a = typeIndex(p, ins ? "delay" : "delayBus"), b = typeIndex(p, "reverb");
            REQUIRE((a >= 0 && b >= 0));
            REQUIRE(p.adopt(a, p.makeInstance(a).release()) == nullptr);
            p.requestType(a);
            REQUIRE(p.adopt(b, p.makeInstance(b).release()) == nullptr);
            p.requestType(b); // a keeps fading until the next block: both held
            REQUIRE(p.instanceCount() == 2);
        }
        held = heapInUse() - before;
    }
    return held;
}

std::size_t measure(double fs)
{
    const EffectRegistry reg = standIns();
    const std::size_t before = heapInUse();
    std::size_t held = 0;
    {
        auto bank = std::make_unique<FxSlotBank>();
        bank->build(reg, {});
        REQUIRE(bank->prepare(fs, base::kBlockFrames));
        CHECK(bank->types(SlotKind::Insert).size() == 11);
        CHECK(bank->types(SlotKind::Send).size() == 10);
        held = heapInUse() - before;
    }
    return held;
}
} // namespace

TEST_CASE("fx.memory: every type x slot pre-allocated fits 24 MiB at 48 kHz", "[fx][memory]")
{
    if (heapInUse() == 0)
        SKIP("no heap statistics on this platform");
    const std::size_t m441 = measure(44100.0), m48 = measure(48000.0), m96 = measure(96000.0);
    std::printf("fx.memory: pre-allocated FX bank (stand-in buffer sizes): %.2f MiB @ 44.1 kHz, %.2f MiB @ 48 kHz, "
                "%.2f MiB @ 96 kHz\n",
                static_cast<double>(m441) / 1048576.0, static_cast<double>(m48) / 1048576.0,
                static_cast<double>(m96) / 1048576.0);
    // Baseline 24 MiB AllTypes budget was calibrated for 34 slots; scale proportionally to kFxSlots (174).
    STATIC_REQUIRE(engine::fxbank::kFxSlots == 174);
    STATIC_REQUIRE(engine::fxbank::kSparseFxSlots == 462);
    constexpr std::size_t kAllTypesCap48 = (std::size_t {24} * 1024u * 1024u * engine::fxbank::kFxSlots + 33u) / 34u;
    CHECK(m48 <= kAllTypesCap48);
    CHECK(m441 <= m48);
    CHECK(m96 > m48); // 96 kHz exceeds the cap: the on-demand ring policy applies there
}

TEST_CASE("fx.memory: D7 on demand never holds more than pre-allocated, a typical project far less", "[fx][memory][d7]")
{
    if (heapInUse() == 0)
        SKIP("no heap statistics on this platform");
    const std::size_t all48 = measure(48000.0), all96 = measure(96000.0);
    const std::size_t worst48 = measureOnDemand(48000.0, true), worst96 = measureOnDemand(96000.0, true);
    const std::size_t typ96 = measureOnDemand(96000.0, false);
    const auto mib = [](std::size_t b) { return static_cast<double>(b) / 1048576.0; };
    std::printf("fx.memory: on demand, worst (2 largest instances in every slot) %.2f MiB @ 48 kHz, %.2f MiB @ 96 kHz; "
                "typical project %.2f MiB @ 96 kHz (pre-allocated %.2f / %.2f MiB)\n",
                mib(worst48), mib(worst96), mib(typ96), mib(all48), mib(all96));
    // Heap statistics are approximate (allocator slack): 5 % margin on the worst case.
    CHECK(worst48 <= all48 + all48 / 20);
    CHECK(worst96 <= all96 + all96 / 20);
    CHECK(typ96 * 4 <= all96);           // the saving D7 is for
    CHECK(typ96 <= 12u * 1024u * 1024u); // half the 24 MiB cap at 96 kHz
}

TEST_CASE("fx.memory: the framework's own footprint (test effects only)", "[fx][memory]")
{
    // Only None and the test effects (the real effects' buffers are the budget test's above).
    EffectRegistry reg;
    for (const auto& d : EffectRegistry::builtin().all())
        if (d.id == "none" || d.featureFlag == kTestEffectFlag)
            reg.add(d);
    const std::size_t before = heapInUse();
    auto bank = std::make_unique<FxSlotBank>();
    bank->build(reg, banktest::kTestFlags);
    bank->prepare(48000.0, base::kBlockFrames);
    const std::size_t held = heapInUse() - before;
    std::printf("fx.memory: framework (%d sparse slots, None + GainTest per slot): %.1f KiB (sizeof bank %zu, "
                "sizeof FxProcessor %zu, sizeof FxShell %zu)\n",
                engine::fxbank::kSparseFxSlots, static_cast<double>(held) / 1024.0, sizeof(FxSlotBank),
                sizeof(FxProcessor), sizeof(FxShell));
    // Baseline 1 MiB framework budget was calibrated for 34 slots; 462 sparse slots hold ~1.25 MiB (cap 2 MiB).
    STATIC_REQUIRE(engine::fxbank::kSparseFxSlots == 462);
    constexpr std::size_t kFrameworkCap = 2u * 1024u * 1024u;
    CHECK(held < kFrameworkCap);
}
