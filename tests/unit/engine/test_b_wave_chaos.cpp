// Wave B Chaos storms (SoD: tests only, no src changes).
// Storm 1: DevicePool / FxSlotBank hot-swap + 64-chain saturation (zero leaks, recycling hits > 0,
//   chainAllocFailed > 0, no stale fxPlugins_ mirrors).
// Storm 2: NoteRouter 256-event burst + NoteOff/Choke/AllOff injection + SourceBank 6-way rapid fade
//   (zero stuck notes, evictedOnForOff > 0, fadeForcedDrops > 0, all outputs finite).
// Storm 3: AFS rapid owner-switch (Off/Master/Track/Rack) + deferred ping storm during Dip/Xfade
//   (ping defers cleanly, zero spurious -1 while looping, keepAliveMaster coherent).
// All assertions link against compiled symbols, zero static-string checks. Real-time paths run under
// base::rt::ScopedRealtimeThread with results captured in RT and asserted outside. No new/delete,
// no container growth, no CHECK/REQUIRE inside RT. No float->double promotion.
#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "engine/Engine.h"
#include "engine/afs/AnalogFilterSlot.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/mix/Mixer.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SourceBank.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "model/Enums.h"
#include "unit/engine/FxBankTestUtil.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>

namespace
{
constexpr int kN = base::kBlockFrames;
constexpr std::uint64_t kGrace = fx::DevicePool::kGraceBlocks;

bool allFinitePair(const float* l, const float* r, int n) noexcept
{
    for (int i = 0; i < n; ++i)
    {
        if (!std::isfinite(l[i]) || !std::isfinite(r[i]))
            return false;
    }
    return true;
}

void fillZero(float* p, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        p[i] = 0.0f;
}

// ---- Storm 1 helpers ----
class ChaosCountingEffect final : public fx::EffectBase
{
public:
    static inline int s_live = 0;
    static void resetStats() noexcept { s_live = 0; }
    ChaosCountingEffect() { ++s_live; }
    ~ChaosCountingEffect() override { --s_live; }
    void prepare(double, int) override {}
    void reset() noexcept override {}
    void setParam(int, float) noexcept override {}
    void setOption(int, int) noexcept override {}
    void process(float*, float*, const fx::ProcessContext&) noexcept override {}
};

std::unique_ptr<fx::EffectBase> makeChaosCounting()
{
    return std::make_unique<ChaosCountingEffect>();
}

fx::EffectRegistry chaosRegistry()
{
    fx::EffectRegistry reg;
    for (int i = 0; i < 2; ++i)
    {
        fx::EffectDescriptor d{};
        d.id = i == 0 ? "chaosA" : "chaosB";
        d.name = i == 0 ? "CHAOS A" : "CHAOS B";
        d.slots = fx::kAllSlotKinds;
        d.params = {"", "", "", "", "", ""};
        d.create = &makeChaosCounting;
        const bool added = reg.add(d);
        (void)added;
    }
    return reg;
}

struct ChaosPlugin final : public fx::HostedEffect
{
    float gain = 0.5f;
    void process(const fx::ProcessContext&, float* l, float* r) noexcept override
    {
        for (int i = 0; i < kN; ++i)
        {
            l[i] *= gain;
            r[i] *= gain;
        }
    }
    void setMix(float) noexcept override {}
    void setBypass(bool) noexcept override {}
    int latencySamples() const noexcept override { return 0; }
    void drop(const fx::ProcessContext&) noexcept override {}
};

// ---- Storm 2 helpers ----
engine::notes::NoteEvent makeChaosEvent(int track, engine::notes::NoteKind kind, int frame,
                                        std::int32_t noteId) noexcept
{
    engine::notes::NoteEvent e{};
    e.rack = static_cast<std::uint8_t>(0);
    e.track = static_cast<std::uint8_t>(track & 15);
    e.velocity = static_cast<std::uint8_t>(100);
    e.kind = kind;
    e.source = engine::notes::NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(frame & 63);
    e.noteId = noteId;
    return e;
}

struct ChaosFadeMock final : public engine::sources::InstrumentSource
{
    explicit ChaosFadeMock(float level) noexcept : level_(level) {}
    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        (void)ctx;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            l[i] = level_;
            r[i] = level_;
        }
        return true;
    }
    bool sounding() const noexcept override { return drops_ == 0; }
    void drop(const engine::BlockContext&) noexcept override { ++drops_; }
    float level_ = 0.0f;
    int drops_ = 0;
};

struct ChaosNoteMock final : public engine::sources::InstrumentSource
{
    explicit ChaosNoteMock(float level) noexcept : level_(level) {}
    void push(const engine::notes::NoteEvent& e) noexcept override
    {
        if (e.kind == engine::notes::NoteKind::On)
            ++active_;
        else if (e.kind == engine::notes::NoteKind::Off)
        {
            if (active_ > 0)
                --active_;
        }
        else if (e.kind == engine::notes::NoteKind::Choke || e.kind == engine::notes::NoteKind::AllOff)
            active_ = 0;
    }
    void allNotesOff(int) noexcept override { active_ = 0; }
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        (void)ctx;
        if (active_ == 0)
        {
            for (int i = 0; i < engine::kBlockFrames; ++i)
            {
                l[i] = 0.0f;
                r[i] = 0.0f;
            }
            return false;
        }
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            l[i] = level_;
            r[i] = level_;
        }
        return true;
    }
    bool sounding() const noexcept override { return active_ > 0; }
    void drop(const engine::BlockContext&) noexcept override {}
    float level_ = 0.0f;
    int active_ = 0;
};

// ---- Storm 3 helpers ----
constexpr int kAfsDelay = 200;
constexpr std::size_t kAfsRing = 8192;

void fillRetFromRing(const std::array<float, kAfsRing>& ring, int totalSent, float* ret) noexcept
{
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        const int src = totalSent + i - kAfsDelay;
        if (src < 0)
            ret[i] = 0.0f;
        else
            ret[i] = ring[static_cast<std::size_t>(src) % kAfsRing];
    }
}

void pushSendToRing(std::array<float, kAfsRing>& ring, int& writePos, const float* send) noexcept
{
    for (int i = 0; i < engine::kBlockFrames; ++i)
        ring[static_cast<std::size_t>(writePos + i) % kAfsRing] = send[i];
    writePos = (writePos + engine::kBlockFrames) % static_cast<int>(kAfsRing);
}
} // namespace

TEST_CASE("b-chaos.devicepool.64chain.hotswap.saturation", "[b-chaos][engine][pool]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    ChaosCountingEffect::resetStats();

    // Phase A: rapid hot-swap recycling on an OnDemand bank.
    {
        const fx::EffectRegistry reg = chaosRegistry();
        engine::fxbank::FxSlotBank bank;
        bank.build(reg, banktest::kTestFlags, fx::Instances::OnDemand);
        REQUIRE(bank.prepare(44100.0, kN));
        const int phys = 0;
        const auto types = bank.types(fx::SlotKind::Insert);
        int tA = -1;
        int tB = -1;
        for (std::size_t i = 0; i < types.size(); ++i)
        {
            if (types[i]->id == "chaosA")
                tA = static_cast<int>(i);
            if (types[i]->id == "chaosB")
                tB = static_cast<int>(i);
        }
        REQUIRE(tA >= 0);
        REQUIRE(tB >= 0);
        auto& pool = bank.devicePool();
        CHECK(pool.createdCount() == 0u);

        const std::uint64_t blockBase = 1000u;
        for (int round = 0; round < 16; ++round)
        {
            auto instA = bank.acquireInstancePhysical(phys, tA);
            REQUIRE(instA != nullptr);
            fx::EffectBase* rawA = instA.release();
            bool adoptedA = false;
            {
                base::rt::ScopedRealtimeThread rt;
                adoptedA = (bank.adoptPhysical(phys, tA, rawA) == nullptr);
            }
            CHECK(adoptedA);
            auto instB = bank.acquireInstancePhysical(phys, tB);
            REQUIRE(instB != nullptr);
            fx::EffectBase* rawB = instB.release();
            bool adoptedB = false;
            {
                base::rt::ScopedRealtimeThread rt;
                adoptedB = (bank.adoptPhysical(phys, tB, rawB) == nullptr);
            }
            CHECK(adoptedB);
            const std::uint64_t blk = blockBase + static_cast<std::uint64_t>(round) * 8u;
            bank.retireReleased(blk);
            const std::size_t collected = pool.collect(blk + kGrace);
            (void)collected;
        }
        CHECK(pool.createdCount() > 0u);
        CHECK(pool.recycledCount() > 0u);
        CHECK(pool.acquireHits() > 0u);
        CHECK(pool.destroyedCount() == 0u);
        CHECK(pool.pendingCount() == 0u);
        // Drain any remaining pending through the grace window.
        const std::size_t drained = pool.collect(blockBase + 16u * 8u + kGrace * 4u);
        (void)drained;
        CHECK(pool.pendingCount() == 0u);
    }
    CHECK(ChaosCountingEffect::s_live == 0);

    // Phase B: 64-chain saturation storm on a fresh bank (AllTypes, test flags).
    {
        engine::fxbank::FxSlotBank bank;
        banktest::build(bank);
        const int gainIdx = fx::typeIndexOf(bank.types(fx::SlotKind::Insert), "gainTest");
        REQUIRE(gainIdx >= 0);
        CHECK(bank.allocatedChainCount() == 0);
        CHECK(bank.chainAllocFailed() == 0u);
        bool firstOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            firstOk = bank.setTrackType(0, 7, 0, gainIdx);
        }
        REQUIRE(firstOk);
        CHECK(bank.allocatedChainCount() == 1);
        bool allOk = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int r = 0; r < 4; ++r)
            {
                for (int t = 0; t < base::kTracks; ++t)
                {
                    if (r == 0 && t == 7)
                        continue;
                    if (!bank.setTrackType(r, t, 0, gainIdx))
                        allOk = false;
                }
            }
        }
        CHECK(allOk);
        CHECK(bank.allocatedChainCount() == 64);
        CHECK(bank.chainPoolExhausted());
        const std::uint64_t failedBefore = bank.chainAllocFailed();
        bool extraOk = true;
        {
            base::rt::ScopedRealtimeThread rt;
            extraOk = bank.setTrackType(4, 0, 0, gainIdx);
        }
        CHECK_FALSE(extraOk);
        CHECK(bank.trackChainFor(4, 0) == -1);
        CHECK(bank.chainAllocFailed() == failedBefore + 1u);
        CHECK(bank.chainAllocFailed() > 0u);
        bool extraBypass = true;
        bool extraKnob = true;
        {
            base::rt::ScopedRealtimeThread rt;
            extraBypass = bank.setTrackBypass(4, 0, 0, true);
            extraKnob = bank.setTrackKnob(4, 0, 0, gainIdx, 0, 0.5f);
        }
        CHECK_FALSE(extraBypass);
        CHECK_FALSE(extraKnob);
        CHECK(bank.chainAllocFailed() == failedBefore + 1u);
    }

    // Phase C: Engine 64-chain exhaustion leaves no stale fxPlugins_ mirrors.
    {
        auto e = std::make_unique<engine::Engine>();
        engine::EngineConfig cfg;
        cfg.sampleRate = 44100.0;
        e->prepare(cfg);
        for (int r = 0; r < 4; ++r)
        {
            for (int t = 0; t < base::kTracks; ++t)
            {
                const int chain = e->fx().allocateTrackChain(r, t);
                REQUIRE(chain >= 0);
            }
        }
        REQUIRE(e->fx().allocatedChainCount() == 64);
        REQUIRE(e->fx().chainPoolExhausted());
        ChaosPlugin okPlugin;
        ChaosPlugin rejectedPlugin;
        const int slot00 = engine::fxbank::insertSlot(0, 0);
        bool okAlloc = false;
        {
            base::rt::ScopedRealtimeThread rt;
            okAlloc = e->setFxPlugin(0, slot00, &okPlugin);
        }
        CHECK(okAlloc);
        CHECK(e->fxPlugin(0, slot00) == &okPlugin);
        bool okExhausted = true;
        {
            base::rt::ScopedRealtimeThread rt;
            okExhausted = e->setFxPlugin(7, slot00, &rejectedPlugin);
        }
        CHECK_FALSE(okExhausted);
        CHECK(e->fxPlugin(7, slot00) == nullptr);
        CHECK(e->fxPlugin(0, slot00) == &okPlugin);
        const int phys00 = e->fx().insertSlotForRack(0, 0, 0);
        REQUIRE(phys00 >= 0);
        CHECK(e->fx().plugin(phys00) == &okPlugin);
        bool okOob1 = true;
        bool okOob2 = true;
        {
            base::rt::ScopedRealtimeThread rt;
            okOob1 = e->setFxPlugin(0, engine::fxbank::kFxSlots, &rejectedPlugin);
            okOob2 = e->setFxPlugin(0, -1, &rejectedPlugin);
        }
        CHECK_FALSE(okOob1);
        CHECK_FALSE(okOob2);
        CHECK(e->fxPlugin(0, slot00) == &okPlugin);
    }

    CHECK(ChaosCountingEffect::s_live == 0);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b-chaos.noterouter.256burst.sourcebank.6way.fade", "[b-chaos][engine][notes]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();

    // Phase A: 256-event burst + Off/Choke/AllOff injection (eviction accounting).
    {
        engine::notes::NoteRouter router;
        router.prepare();
        CHECK(router.pending() == 0);
        CHECK(router.dropped() == 0u);
        CHECK(router.evictedOnForOff() == 0u);
        bool allPushed = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
            {
                const auto ev = makeChaosEvent(i & 15, engine::notes::NoteKind::On, i & 63,
                                              static_cast<std::int32_t>(i + 1));
                if (!router.push(ev))
                    allPushed = false;
            }
        }
        CHECK(allPushed);
        CHECK(router.pending() == engine::notes::NoteRouter::kMaxEvents);
        bool offOk = false;
        bool chokeOk = false;
        bool allOffOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            offOk = router.push(makeChaosEvent(0, engine::notes::NoteKind::Off, 10, 1));
            chokeOk = router.push(
                makeChaosEvent(1, engine::notes::NoteKind::Choke, 11, engine::notes::kNoNote));
            allOffOk = router.push(
                makeChaosEvent(2, engine::notes::NoteKind::AllOff, 12, engine::notes::kNoNote));
        }
        CHECK(offOk);
        CHECK(chokeOk);
        CHECK(allOffOk);
        CHECK(router.pending() == engine::notes::NoteRouter::kMaxEvents);
        CHECK(router.evictedOnForOff() > 0u);
        CHECK(router.evictedOnForOff() == 3u);
        CHECK(router.dropped() == 3u);
        // 100% Off queue drops cleanly without eviction.
        engine::notes::NoteRouter fullOff;
        fullOff.prepare();
        bool fullPushed = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
            {
                const auto ev = makeChaosEvent(i & 15, engine::notes::NoteKind::Off, i & 63,
                                              static_cast<std::int32_t>(i + 1));
                if (!fullOff.push(ev))
                    fullPushed = false;
            }
        }
        CHECK(fullPushed);
        CHECK(fullOff.evictedOnForOff() == 0u);
        bool extraOff = true;
        {
            base::rt::ScopedRealtimeThread rt;
            extraOff = fullOff.push(makeChaosEvent(0, engine::notes::NoteKind::Off, 5, 999));
        }
        CHECK_FALSE(extraOff);
        CHECK(fullOff.evictedOnForOff() == 0u);
    }

    // Phase B: SourceBank 6-way rapid fade storm (kFading 4 holds, 5th+ evict quietest).
    // Phase C: zero stuck notes + finite outputs folded into the same bank.
    {
        CHECK(engine::sources::SourceBank::kFading == 4);
        engine::sources::SourceBank bank;
        bank.prepare(44100.0, engine::kBlockFrames);
        engine::BlockContext ctx{};
        ctx.sampleRate = 44100.0;
        ctx.frames = engine::kBlockFrames;
        ctx.bpm = 120.0;
        bank.setContext(&ctx);
        bank.setRackType(0, 0, model::TrackType::Plugin);

        ChaosFadeMock base(0.800f);
        ChaosFadeMock c0(0.100f);
        ChaosFadeMock c1(0.500f);
        ChaosFadeMock c2(0.600f);
        ChaosFadeMock c3(0.700f);
        ChaosFadeMock c4(0.900f);
        ChaosFadeMock c5(0.200f);
        std::array<float, engine::kBlockFrames> zero{};
        zero.fill(0.0f);
        std::array<const float*, 2> in{};
        in[0] = zero.data();
        in[1] = zero.data();
        std::array<float, engine::kBlockFrames> outL{};
        std::array<float, engine::kBlockFrames> outR{};
        outL.fill(0.0f);
        outR.fill(0.0f);

        {
            base::rt::ScopedRealtimeThread rt;
            bank.setInstrument(0, 0, &base, false);
            bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
        }
        CHECK(bank.fadingInstruments(0, 0) == 0);
        CHECK(bank.fadeForcedDrops() == 0u);

        ChaosFadeMock* chain[6] = {&c0, &c1, &c2, &c3, &c4, &c5};
        for (int k = 0; k < 4; ++k)
        {
            base::rt::ScopedRealtimeThread rt;
            bank.setInstrument(0, 0, chain[k], true);
            bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
        }
        CHECK(bank.fadingInstruments(0, 0) == 4);
        CHECK(bank.fadeForcedDrops() == 0u);

        {
            base::rt::ScopedRealtimeThread rt;
            bank.setInstrument(0, 0, chain[4], true);
            bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
        }
        CHECK(bank.fadingInstruments(0, 0) == 4);
        CHECK(bank.fadeForcedDrops() == 1u);
        CHECK(c0.drops_ == 1);

        bool sixthFaded = false;
        {
            base::rt::ScopedRealtimeThread rt;
            bank.setInstrument(0, 0, chain[5], true);
            sixthFaded = bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
        }
        (void)sixthFaded;
        CHECK(bank.fadingInstruments(0, 0) == 4);
        CHECK(bank.fadeForcedDrops() > 1u);
        CHECK(bank.fadeForcedDrops() == 2u);

        // Zero stuck notes: detach the faded current so nothing sounds, then verify silence + finite.
        bool silentAfterStop = false;
        bool finiteAfterStop = false;
        {
            base::rt::ScopedRealtimeThread rt;
            bank.setInstrument(0, 0, nullptr, false);
            bank.forget(chain[0]);
            bank.forget(chain[1]);
            bank.forget(chain[2]);
            bank.forget(chain[3]);
            bank.forget(chain[4]);
            bank.forget(chain[5]);
            bank.forget(&base);
            bank.stopPlayback(true);
            const bool rendered =
                bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
            silentAfterStop = !rendered;
            finiteAfterStop = allFinitePair(outL.data(), outR.data(), engine::kBlockFrames);
        }
        CHECK(silentAfterStop);
        CHECK(finiteAfterStop);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            CHECK(std::isfinite(outL[static_cast<std::size_t>(i)]));
            CHECK(std::isfinite(outR[static_cast<std::size_t>(i)]));
        }
        CHECK_FALSE(bank.sounding(0, 0));

        // Router-driven stuck-note sweep on a dedicated note-tracking mock: On then AllOff leaves nothing sounding.
        ChaosNoteMock noteMock(0.400f);
        engine::notes::NoteRouter router;
        engine::mix::Mixer mixer;
        mixer.prepare(44100.0, engine::kBlockFrames);
        router.attach(&bank, &mixer);
        router.prepare();
        bank.setRackType(0, 1, model::TrackType::Plugin);
        {
            base::rt::ScopedRealtimeThread rt;
            bank.setInstrument(0, 1, &noteMock, false);
        }
        CHECK_FALSE(bank.sounding(0, 1));
        {
            base::rt::ScopedRealtimeThread rt;
            router.push(makeChaosEvent(1, engine::notes::NoteKind::On, 0, 4242));
            router.process();
        }
        CHECK(router.blockEvents().size() == 1u);
        {
            base::rt::ScopedRealtimeThread rt;
            router.push(makeChaosEvent(1, engine::notes::NoteKind::AllOff, 0, engine::notes::kNoNote));
            router.process();
        }
        int stuck = 0;
        bool burstFinite = true;
        {
            base::rt::ScopedRealtimeThread rt;
            for (int t = 0; t < base::kTracks; ++t)
            {
                if (bank.sounding(0, t))
                    ++stuck;
            }
            std::array<float, engine::kBlockFrames> rl{};
            std::array<float, engine::kBlockFrames> rr{};
            rl.fill(0.0f);
            rr.fill(0.0f);
            for (int t = 0; t < base::kTracks; ++t)
            {
                bank.render(0, t, in.data(), 2, rl.data(), rr.data());
                if (!allFinitePair(rl.data(), rr.data(), engine::kBlockFrames))
                    burstFinite = false;
            }
        }
        CHECK(stuck == 0);
        CHECK(burstFinite);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b-chaos.afs.owner.switch.ping.defer", "[b-chaos][engine][afs]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();

    engine::afs::AnalogFilterSlot slot;
    slot.prepare(44100.0);
    slot.setLoopLatencyFrames(0);
    std::array<float, engine::kBlockFrames> retL{};
    std::array<float, engine::kBlockFrames> retR{};
    std::array<float, engine::kBlockFrames> ioL{};
    std::array<float, engine::kBlockFrames> ioR{};
    retL.fill(0.1f);
    retR.fill(0.1f);
    fillZero(ioL.data(), engine::kBlockFrames);
    fillZero(ioR.data(), engine::kBlockFrames);

    // Establish Master looping.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
        slot.setConfig({.active = true, .track = -1});
    }
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK(slot.keepAliveMaster());
    CHECK(slot.measuredLatency() == 0);

    // Rapid owner-switch: Master -> Track(2) dip keeps both awake, settles to Track.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    bool dipSaw = false;
    bool dipKeepMaster = false;
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
        dipSaw = slot.dipActive();
        dipKeepMaster = slot.keepAliveMaster();
    }
    CHECK(dipSaw);
    CHECK(dipKeepMaster);
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK_FALSE(slot.keepAliveMaster());

    // Track -> Rack(1) -> Master -> Off sweep stays coherent, never leaks keep-alive.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Rack, 1, -1, true, true);
    }
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    bool rackDip = false;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int b = 0; b < 8; ++b)
        {
            slot.beginBlock(true, retL.data(), retR.data());
            slot.endBlock();
        }
        rackDip = slot.looping();
    }
    CHECK(rackDip);
    CHECK(slot.keepAliveRacksMask() == static_cast<std::uint16_t>(1u << 1));
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Master, 0, -1, true, false);
    }
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK(slot.keepAliveMaster());

    // Deferred ping storm during Dip: Master -> Track ping defers, auto-fires, completes.
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setConfig({.active = true, .track = 2, .postFx = true});
    }
    bool pendingAfterPing = false;
    bool pingingAfterPing = true;
    int latencyAfterPing = -99;
    {
        base::rt::ScopedRealtimeThread rt;
        slot.ping();
        pendingAfterPing = slot.pingPending();
        pingingAfterPing = slot.loop().pinging();
        latencyAfterPing = slot.measuredLatency();
    }
    CHECK(pendingAfterPing);
    CHECK_FALSE(pingingAfterPing);
    CHECK(latencyAfterPing == 0);

    std::array<float, kAfsRing> ringL{};
    std::array<float, kAfsRing> ringR{};
    ringL.fill(0.0f);
    ringR.fill(0.0f);
    int writePos = 0;
    int totalSent = 0;
    bool sawAutoFire = false;
    for (int b = 0; b < 12; ++b)
    {
        fillRetFromRing(ringL, totalSent, retL.data());
        fillRetFromRing(ringR, totalSent, retR.data());
        bool pending = false;
        bool pinging = false;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, retL.data(), retR.data());
            slot.processAt(engine::afs::Route::Master, 0, -1, ioL.data(), ioR.data());
            slot.processAt(engine::afs::Route::TrackPostFx, 0, 2, ioL.data(), ioR.data());
            slot.endBlock();
            pending = slot.pingPending();
            pinging = slot.loop().pinging();
        }
        pushSendToRing(ringL, writePos, slot.loop().sendL());
        pushSendToRing(ringR, writePos, slot.loop().sendR());
        totalSent += engine::kBlockFrames;
        if (!pending && pinging)
        {
            sawAutoFire = true;
            break;
        }
    }
    CHECK(sawAutoFire);
    CHECK_FALSE(slot.pingPending());

    bool completed = false;
    int finalLatency = -99;
    bool sawSpuriousMinusOneWhileLooping = false;
    for (int b = 0; b < 200 && !completed; ++b)
    {
        fillRetFromRing(ringL, totalSent, retL.data());
        fillRetFromRing(ringR, totalSent, retR.data());
        bool pinging = true;
        std::uint32_t pings = 0u;
        int latency = -99;
        bool loopingNow = false;
        {
            base::rt::ScopedRealtimeThread rt;
            slot.beginBlock(true, retL.data(), retR.data());
            slot.processAt(engine::afs::Route::TrackPostFx, 0, 2, ioL.data(), ioR.data());
            slot.endBlock();
            pinging = slot.loop().pinging();
            pings = slot.loop().pingCount();
            latency = slot.measuredLatency();
            loopingNow = slot.looping();
        }
        pushSendToRing(ringL, writePos, slot.loop().sendL());
        pushSendToRing(ringR, writePos, slot.loop().sendR());
        totalSent += engine::kBlockFrames;
        if (loopingNow && latency == -1)
            sawSpuriousMinusOneWhileLooping = true;
        if (!pinging && pings == 1u)
        {
            completed = true;
            finalLatency = latency;
        }
    }
    CHECK(completed);
    CHECK(finalLatency >= 0);
    CHECK_FALSE(sawSpuriousMinusOneWhileLooping);
    CHECK(slot.loop().pingCount() == 1u);
    CHECK_FALSE(slot.pingPending());
    // Settled Track(2) does not keep Master awake; returning to Master does.
    CHECK_FALSE(slot.keepAliveMaster());
    {
        base::rt::ScopedRealtimeThread rt;
        slot.setTarget(model::AfsTargetKind::Master, 0, -1, true, false);
    }
    for (int b = 0; b < 8; ++b)
    {
        base::rt::ScopedRealtimeThread rt;
        slot.beginBlock(true, retL.data(), retR.data());
        slot.endBlock();
    }
    CHECK(slot.looping());
    CHECK(slot.keepAliveMaster());

#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}
