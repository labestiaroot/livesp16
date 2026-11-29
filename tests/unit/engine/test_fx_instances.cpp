// Plan D7, the FX instance memory policy: an OnDemand slot holds the live, the fading/pending and at most one
// prefetched instance (fx/FxProcessor.h), a type without an instance plays as Off until it arrives, and the output
// equals the pre-allocated (AllTypes) slot bit for bit whenever the instance is there before the type change. Then the
// engine path: the bridge makes the instances a slot waits for (collect), prefetches, retires the released ones.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxProcessor.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

using ::fx::FxProcessor;
using ::fx::Instances;
using ::fx::SlotKind;

namespace
{
constexpr int kN = base::kBlockFrames;

int typeOf(const FxProcessor& p, std::string_view id)
{
    for (int t = 0; t < p.typeCount(); ++t)
        if (p.descriptor(t)->id == id)
            return t;
    return -1;
}

void build(FxProcessor& p, SlotKind kind, Instances mode, double fs = 44100.0)
{
    const auto list = ::fx::listFor(::fx::EffectRegistry::builtin(), kind);
    p.build(kind, list, mode);
    REQUIRE(p.prepare(fs, kN));
}

::fx::ProcessContext context()
{
    ::fx::ProcessContext c {44100.0, 120.0, true, 0u, {}, 0};
    c.triggerOffset.fill(-1);
    return c;
}

struct Noise
{
    std::uint32_t x = 0x12345678u;
    float next() noexcept
    {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        return static_cast<float>(static_cast<std::int32_t>(x >> 8) - 0x800000) / 8388608.0f * 0.5f;
    }
};

// One block of the slot on a fixed noise input; a Send that reports silence (process false) is zeroed, as the bank
// does.
void block(FxProcessor& p, Noise& n, std::array<float, kN>& l, std::array<float, kN>& r)
{
    for (int i = 0; i < kN; ++i)
    {
        l[static_cast<std::size_t>(i)] = n.next();
        r[static_cast<std::size_t>(i)] = n.next();
    }
    base::rt::ScopedRealtimeThread rt;
    if (! p.process(l.data(), r.data(), context()))
    {
        l.fill(0.0f);
        r.fill(0.0f);
    }
}

void freeReleased(FxProcessor& p)
{
    while (auto* e = p.takeReleased())
        delete e;
}

// Gives the on-demand slot its instance of `type` now (the bridge's prefetch, without the queue).
void give(FxProcessor& p, int type)
{
    if (type < 0 || p.hasInstance(type))
        return;
    auto e = p.makeInstance(type);
    REQUIRE(e);
    auto* back = p.adopt(type, e.release());
    REQUIRE(back == nullptr);
}
} // namespace

TEST_CASE("fx.instances: an OnDemand slot starts empty and waits as Off", "[fx][d7]")
{
    FxProcessor p;
    build(p, SlotKind::Insert, Instances::OnDemand);
    CHECK(p.instanceCount() == 0);
    CHECK(p.missing() == -1);
    const int dist = typeOf(p, "distortion");
    REQUIRE(dist >= 0);
    for (int k = 0; k < base::kKnobs; ++k)
        p.setParam(dist, k, 0.8f);
    p.requestType(dist);
    CHECK(p.missing() == dist);

    // No instance: the insert passes its input untouched (= Off) and is idle.
    Noise n;
    std::array<float, kN> l {}, r {};
    Noise ref = n;
    block(p, n, l, r);
    for (int i = 0; i < kN; ++i)
    {
        const float a = ref.next(), b = ref.next();
        REQUIRE(l[static_cast<std::size_t>(i)] == a);
        REQUIRE(r[static_cast<std::size_t>(i)] == b);
    }
    CHECK(p.idle());

    // The instance arrives: the type activates with the stored parameters (FX-056) at the next block.
    give(p, dist);
    CHECK(p.missing() == -1);
    CHECK(p.instanceCount() == 1);
    CHECK_FALSE(p.idle());
    CHECK(p.shell(dist)->param(0) == 0.8f);
    bool changed = false;
    for (int b = 0; b < 8; ++b)
    {
        Noise in = n;
        block(p, n, l, r);
        for (int i = 0; i < kN; ++i)
        {
            const float a = in.next();
            in.next();
            changed = changed || l[static_cast<std::size_t>(i)] != a;
        }
    }
    CHECK(changed);
}

TEST_CASE("fx.instances: OnDemand equals AllTypes bit for bit when instances come first", "[fx][d7]")
{
    for (const auto kind : {SlotKind::Insert, SlotKind::Send, SlotKind::Master})
    {
        FxProcessor all, lazy;
        build(all, kind, Instances::AllTypes);
        build(lazy, kind, Instances::OnDemand);
        REQUIRE(all.typeCount() == lazy.typeCount());
        const int types = all.typeCount();
        CAPTURE(static_cast<int>(kind), types);

        // A walk over every type, with Off between some, knob edits on the way. Each type once: a type visited again
        // starts from a fresh instance under OnDemand, as at its first use (state its reset() keeps, such as the
        // Filter's cutoff glide, does not carry over; FxProcessor.h), so only first visits are bit-exact.
        std::vector<int> walk;
        for (int t = 0; t < types; ++t)
        {
            walk.push_back(t);
            if (t % 4 == 1)
                walk.push_back(-1);
        }

        Noise na, nl;
        std::array<float, kN> al {}, ar {}, ll {}, lr {};
        int step = 0;
        std::size_t maxHeld = 0;
        for (const int t : walk)
        {
            if (t >= 0)
                for (int k = 0; k < base::kKnobs; ++k)
                {
                    const float v = static_cast<float>((step * 7 + k * 3) % 11) / 10.0f;
                    all.setParam(t, k, v);
                    lazy.setParam(t, k, v);
                }
            give(lazy, t); // the prefetch, then the type change (the bridge's post order)
            all.requestType(t);
            lazy.requestType(t);
            CAPTURE(step, t);
            for (int b = 0; b < 12; ++b)
            {
                block(all, na, al, ar);
                block(lazy, nl, ll, lr);
                for (int i = 0; i < kN; ++i)
                {
                    REQUIRE(al[static_cast<std::size_t>(i)] == ll[static_cast<std::size_t>(i)]);
                    REQUIRE(ar[static_cast<std::size_t>(i)] == lr[static_cast<std::size_t>(i)]);
                }
                maxHeld = std::max(maxHeld, static_cast<std::size_t>(lazy.instanceCount()));
                freeReleased(lazy);
            }
            ++step;
        }
        CHECK(maxHeld <= 2);
        CHECK(lazy.instanceCount() <= 1);
        CHECK(all.instanceCount() == types);
    }
}

TEST_CASE("fx.instances: at most current + pending + one prefetch, the rest released", "[fx][d7]")
{
    FxProcessor p;
    build(p, SlotKind::Insert, Instances::OnDemand);
    const int a = typeOf(p, "distortion"), b = typeOf(p, "chorus"), c = typeOf(p, "delay"), d = typeOf(p, "lofi");
    REQUIRE((a >= 0 && b >= 0 && c >= 0 && d >= 0));
    Noise n;
    std::array<float, kN> l {}, r {};

    give(p, a);
    p.requestType(a);
    block(p, n, l, r);
    CHECK(p.instanceCount() == 1);

    // a live, b prefetched; b requested (a fading); c prefetched while a still fades: 3 held.
    give(p, b);
    CHECK(p.instanceCount() == 2);
    p.requestType(b);
    give(p, c);
    CHECK(p.instanceCount() == 3);
    // A fourth prefetch replaces the third (c released): never more than 3.
    give(p, d);
    CHECK(p.instanceCount() == 3);
    CHECK_FALSE(p.hasInstance(c));
    CHECK(p.hasReleased());
    freeReleased(p);

    // The fade ends: a is released, b live, d still prefetched.
    for (int k = 0; k < 6; ++k)
        block(p, n, l, r);
    CHECK(p.current() == b);
    CHECK_FALSE(p.hasInstance(a));
    CHECK(p.hasInstance(d));
    CHECK(p.instanceCount() == 2);
    freeReleased(p);

    // Using the prefetch consumes it: after d is live, only d remains.
    p.requestType(d);
    for (int k = 0; k < 6; ++k)
        block(p, n, l, r);
    CHECK(p.current() == d);
    CHECK(p.instanceCount() == 1);
    freeReleased(p);

    // Off: d fades and is released; nothing held.
    p.requestType(-1);
    for (int k = 0; k < 6; ++k)
        block(p, n, l, r);
    CHECK(p.instanceCount() == 0);
    freeReleased(p);

    // A duplicate or a bad type comes back to the caller.
    auto e = p.makeInstance(a);
    auto* raw = e.release();
    CHECK(p.adopt(a, raw) == nullptr);
    auto dup = p.makeInstance(a);
    auto* rawDup = dup.release();
    CHECK(p.adopt(a, rawDup) == rawDup);
    delete rawDup;
    CHECK(p.adopt(p.typeCount(), raw) == raw); // already owned by the slot: not freed here
}

TEST_CASE("fx.instances: a Send slot without its instance is Off (silent return)", "[fx][d7]")
{
    FxProcessor p;
    build(p, SlotKind::Send, Instances::OnDemand);
    const int rev = typeOf(p, "reverb");
    REQUIRE(rev >= 0);
    p.requestType(rev);
    Noise n;
    std::array<float, kN> l {}, r {};
    for (int b = 0; b < 6; ++b)
        block(p, n, l, r);
    float peak = 0.0f;
    for (int i = 0; i < kN; ++i)
        peak = std::max(peak, std::abs(l[static_cast<std::size_t>(i)]) + std::abs(r[static_cast<std::size_t>(i)]));
    CHECK(peak == 0.0f);
    CHECK(p.missing() == rev);
    give(p, rev);
    for (int b = 0; b < 40; ++b)
        block(p, n, l, r);
    peak = 0.0f;
    for (int i = 0; i < kN; ++i)
        peak = std::max(peak, std::abs(l[static_cast<std::size_t>(i)]) + std::abs(r[static_cast<std::size_t>(i)]));
    CHECK(peak > 0.0f);
}

// ---- the engine path ----

namespace
{
void runBlocks(engine::Engine& e, int blocks)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::array<const float*, 2> in {l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

int totalInstances(const engine::Engine& e)
{
    int n = 0;
    for (int s = 0; s < engine::fxbank::kFxSlots; ++s)
        n += e.fx().slot(s).instanceCount();
    return n;
}
} // namespace

TEST_CASE("fx.instances: the engine on demand, through the bridge", "[engine][bridge][d7]")
{
    auto e = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg;
    cfg.fxInstances = Instances::OnDemand;
    e->prepare(cfg);
    engine::bridge::EngineBridge bridge(*e);
    CHECK(totalInstances(*e) == 0);

    using engine::bridge::FxMsg;
    using engine::bridge::FxOp;
    const int slot = engine::fxbank::insertSlot(3, 0);
    const int send = engine::fxbank::kSendSlot;
    const int dist = typeOf(e->fx().slot(slot), "distortion");
    const int chorus = typeOf(e->fx().slot(slot), "chorus");
    const int rev = typeOf(e->fx().slot(send), "reverb");
    REQUIRE((dist >= 0 && chorus >= 0 && rev >= 0));

    // A type change without a prefetch: the slot waits, collect() makes the instance, it activates.
    REQUIRE(bridge.post(FxMsg {FxOp::Type, 0, static_cast<std::uint8_t>(slot), static_cast<std::int8_t>(dist), 0, 0.0f}));
    runBlocks(*e, 1);
    CHECK(e->fx().slot(slot).missing() == dist);
    CHECK(bridge.serviceFx() == 1);
    CHECK(bridge.serviceFx() == 0); // on its way: not sent twice
    runBlocks(*e, 1);
    CHECK(e->fx().slot(slot).hasInstance(dist));
    CHECK(e->fx().slot(slot).missing() == -1);

    // With a prefetch first, the type finds its instance at once; the old one is retired and freed.
    CHECK(bridge.prefetchFx(slot, chorus));
    CHECK_FALSE(bridge.prefetchFx(slot, chorus)); // on its way
    REQUIRE(bridge.post(FxMsg {FxOp::Type, 0, static_cast<std::uint8_t>(slot), static_cast<std::int8_t>(chorus), 0, 0.0f}));
    runBlocks(*e, 1);
    CHECK(e->fx().slot(slot).hasInstance(chorus));
    CHECK(e->fx().slot(slot).missing() == -1);
    runBlocks(*e, 8);
    CHECK_FALSE(e->fx().slot(slot).hasInstance(dist));
    CHECK(e->fx().slot(slot).instanceCount() == 1);
    runBlocks(*e, 4);
    CHECK(bridge.collect() >= 1); // the distortion instance, retired at the drain after its release

    // A scene's FX prefetched in one call.
    engine::fxbank::FxSlotState sc {};
    for (auto& st : sc.slot)
        st.type = -1;
    sc.slot[static_cast<std::size_t>(send)].type = static_cast<std::int8_t>(rev);
    sc.slot[static_cast<std::size_t>(slot)].type = static_cast<std::int8_t>(chorus); // held: skipped
    CHECK(bridge.prefetchFxScene(sc) == 1);
    runBlocks(*e, 1);
    CHECK(e->fx().slot(send).hasInstance(rev));
    CHECK(totalInstances(*e) == 2);
}

TEST_CASE("fx.instances: AllTypes engine keeps the v1 policy, the bridge sends nothing", "[engine][bridge][d7]")
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*e);
    CHECK(e->fx().slot(0).instanceCount() == e->fx().slot(0).typeCount());
    CHECK(bridge.serviceFx() == 0);
    CHECK_FALSE(bridge.prefetchFx(0, 1));
}
