// PR-B2-3 Pass 1 behavioural coverage (NoteRouter Off priority, AmpEnvelope drop/overwrite telemetry,
// SourceBank kFading == 4 rapid fade pool, EngineBridge per-queue drop telemetry). Every assertion links
// against compiled symbols and checks runtime state; no static string tests. Real-time paths run under
// base::rt::ScopedRealtimeThread with results captured in RT and asserted outside.
#include "base/Limits.h"
#include "base/Types.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockContext.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/AmpEnvelopeBank.h"
#include "engine/mod/AmpEnvelopeParams.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SourceBank.h"
#include "model/Enums.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>

namespace
{
engine::notes::NoteEvent makeRouterEvent(int track, engine::notes::NoteKind kind, int frame, std::int32_t noteId)
{
    engine::notes::NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(0);
    e.track = static_cast<std::uint8_t>(track & 15);
    e.velocity = static_cast<std::uint8_t>(100);
    e.kind = kind;
    e.source = engine::notes::NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(frame & 63);
    e.noteId = noteId;
    return e;
}

engine::notes::NoteEvent makeEnvTrigger(int frame, std::int32_t noteId)
{
    engine::notes::NoteEvent e {};
    e.rack = static_cast<std::uint8_t>(0);
    e.track = static_cast<std::uint8_t>(0);
    e.velocity = static_cast<std::uint8_t>(100);
    e.kind = engine::notes::NoteKind::On;
    e.source = engine::notes::NoteSource::Pad;
    e.frame = static_cast<std::uint8_t>(frame & 63);
    e.noteId = noteId;
    return e;
}

struct FadeMock final : public engine::sources::InstrumentSource
{
    explicit FadeMock(float level) noexcept : level_(level) {}
    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}
    bool render(const engine::BlockContext& ctx, float* l, float* r) noexcept override
    {
        (void) ctx;
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            l[static_cast<std::size_t>(i)] = level_;
            r[static_cast<std::size_t>(i)] = level_;
        }
        return true;
    }
    bool sounding() const noexcept override { return drops_ == 0; }
    void drop(const engine::BlockContext&) noexcept override { ++drops_; }
    float level_ = 0.0f;
    int drops_ = 0;
};

int gB2InstallDestroyed = 0;
void b2InstallDestroy(const void* p) noexcept
{
    ++gB2InstallDestroyed;
    delete static_cast<const int*>(p);
}

std::unique_ptr<engine::Engine> makeB2Engine()
{
    auto e = std::make_unique<engine::Engine>();
    e->prepare(engine::EngineConfig {});
    return e;
}

base::Scope b2TrackScope(int s, int t)
{
    return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t});
}
} // namespace

TEST_CASE("b2.router.off_priority: full queue evicts On for Off/Choke/AllOff, 100pct Off drops cleanly",
          "[b2][engine][notes]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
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
            const auto e = makeRouterEvent(i & 15, engine::notes::NoteKind::On, i & 63,
                                           static_cast<std::int32_t>(i + 1));
            if (! router.push(e))
                allPushed = false;
        }
    }
    CHECK(allPushed);
    CHECK(router.pending() == engine::notes::NoteRouter::kMaxEvents);
    CHECK(router.dropped() == 0u);
    CHECK(router.evictedOnForOff() == 0u);

    bool offOk = false;
    bool chokeOk = false;
    bool allOffOk = false;
    {
        base::rt::ScopedRealtimeThread rt;
        offOk = router.push(makeRouterEvent(0, engine::notes::NoteKind::Off, 10, 1));
        chokeOk = router.push(makeRouterEvent(1, engine::notes::NoteKind::Choke, 11,
                                              engine::notes::kNoNote));
        allOffOk = router.push(makeRouterEvent(2, engine::notes::NoteKind::AllOff, 12,
                                               engine::notes::kNoNote));
    }
    CHECK(offOk);
    CHECK(chokeOk);
    CHECK(allOffOk);
    CHECK(router.pending() == engine::notes::NoteRouter::kMaxEvents);
    CHECK(router.dropped() == 3u);
    CHECK(router.evictedOnForOff() == 3u);
    {
        const auto pending = router.pendingEvents();
        CHECK(pending.size() == static_cast<std::size_t>(engine::notes::NoteRouter::kMaxEvents));
        CHECK(pending[static_cast<std::size_t>(engine::notes::NoteRouter::kMaxEvents - 1)].kind ==
              engine::notes::NoteKind::AllOff);
    }

    engine::notes::NoteRouter fullOff;
    fullOff.prepare();
    bool allOffPushed = true;
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < engine::notes::NoteRouter::kMaxEvents; ++i)
        {
            const auto e = makeRouterEvent(i & 15, engine::notes::NoteKind::Off, i & 63,
                                           static_cast<std::int32_t>(i + 1));
            if (! fullOff.push(e))
                allOffPushed = false;
        }
    }
    CHECK(allOffPushed);
    CHECK(fullOff.pending() == engine::notes::NoteRouter::kMaxEvents);
    CHECK(fullOff.evictedOnForOff() == 0u);
    bool extraOffOk = true;
    bool extraChokeOk = true;
    {
        base::rt::ScopedRealtimeThread rt;
        extraOffOk = fullOff.push(makeRouterEvent(0, engine::notes::NoteKind::Off, 5, 999));
        extraChokeOk = fullOff.push(makeRouterEvent(0, engine::notes::NoteKind::Choke, 6,
                                                    engine::notes::kNoNote));
    }
    CHECK_FALSE(extraOffOk);
    CHECK_FALSE(extraChokeOk);
    CHECK(fullOff.pending() == engine::notes::NoteRouter::kMaxEvents);
    CHECK(fullOff.evictedOnForOff() == 0u);
    CHECK(fullOff.dropped() == 2u);
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.ampenv.overwrite: full queue counts overwrites and protects release/kill from triggers",
          "[b2][engine][ampenv]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    CHECK(engine::mod::AmpEnvelopeLanes<1>::kMaxEvents == 8);

    engine::mod::AmpEnvelopeLanes<1> lanes;
    lanes.prepare(44100.0);
    engine::mod::AmpEnvParams p {};
    lanes.setParams(0, p, 120.0);
    CHECK(lanes.overwrittenEvents() == 0u);
    CHECK(lanes.droppedEvents() == 0u);

    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 8; ++i)
            lanes.trigger(makeEnvTrigger(i, static_cast<std::int32_t>(i + 1)), true);
        for (int i = 0; i < 3; ++i)
            lanes.trigger(makeEnvTrigger(8 + i, static_cast<std::int32_t>(100 + i)), true);
    }
    CHECK(lanes.overwrittenEvents() == 3u);
    CHECK(lanes.droppedEvents() == 3u);
    CHECK(lanes.droppedEvents() == lanes.overwrittenEvents());

    engine::mod::AmpEnvelopeLanes<1> rel;
    rel.prepare(44100.0);
    rel.setParams(0, p, 120.0);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 8; ++i)
            rel.trigger(makeEnvTrigger(i, static_cast<std::int32_t>(i + 1)), true);
        rel.release(0, 60);
    }
    CHECK(rel.overwrittenEvents() == 1u);
    CHECK(rel.droppedEvents() == 1u);
    {
        std::array<float, engine::kBlockFrames> gains {};
        gains.fill(0.0f);
        engine::mod::AmpEnvStage stageAfter = engine::mod::AmpEnvStage::Idle;
        {
            base::rt::ScopedRealtimeThread rt;
            rel.renderGain(0, gains.data());
            stageAfter = rel.stage(0);
        }
        CHECK(stageAfter == engine::mod::AmpEnvStage::Release);
    }

    engine::mod::AmpEnvelopeLanes<1> kil;
    kil.prepare(44100.0);
    kil.setParams(0, p, 120.0);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 8; ++i)
            kil.trigger(makeEnvTrigger(i, static_cast<std::int32_t>(i + 1)), true);
        kil.kill(0, 60);
    }
    CHECK(kil.overwrittenEvents() == 1u);
    CHECK(kil.droppedEvents() == 1u);
    {
        std::array<float, engine::kBlockFrames> gains {};
        gains.fill(0.0f);
        engine::mod::AmpEnvStage stageAfter = engine::mod::AmpEnvStage::Idle;
        {
            base::rt::ScopedRealtimeThread rt;
            kil.renderGain(0, gains.data());
            stageAfter = kil.stage(0);
        }
        CHECK(stageAfter == engine::mod::AmpEnvStage::Kill);
    }

    engine::mod::AmpEnvelopeLanes<1> trig;
    trig.prepare(44100.0);
    trig.setParams(0, p, 120.0);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int i = 0; i < 7; ++i)
            trig.trigger(makeEnvTrigger(i, static_cast<std::int32_t>(i + 1)), true);
        trig.release(0, 63);
        trig.trigger(makeEnvTrigger(0, 999), true);
    }
    CHECK(trig.overwrittenEvents() == 1u);
    CHECK(trig.droppedEvents() == 1u);
    {
        std::array<float, engine::kBlockFrames> gains {};
        gains.fill(0.0f);
        engine::mod::AmpEnvStage stageAfter = engine::mod::AmpEnvStage::Idle;
        {
            base::rt::ScopedRealtimeThread rt;
            trig.renderGain(0, gains.data());
            stageAfter = trig.stage(0);
        }
        CHECK(stageAfter == engine::mod::AmpEnvStage::Release);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.sourcebank.fading: kFading 4 holds 4 tails, 5th rapid swap evicts the quietest",
          "[b2][engine][plugin]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    CHECK(engine::sources::SourceBank::kFading == 4);

    engine::sources::SourceBank bank;
    bank.prepare(44100.0, engine::kBlockFrames);
    engine::BlockContext ctx {};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    ctx.bpm = 120.0;
    bank.setContext(&ctx);
    bank.setRackType(0, 0, model::TrackType::Plugin);

    FadeMock base(0.800f);
    FadeMock c0(0.100f);
    FadeMock c1(0.500f);
    FadeMock c2(0.600f);
    FadeMock c3(0.700f);
    FadeMock c4(0.900f);
    std::array<float, engine::kBlockFrames> zero {};
    zero.fill(0.0f);
    std::array<const float*, 2> in {};
    in[0] = zero.data();
    in[1] = zero.data();
    std::array<float, engine::kBlockFrames> outL {}, outR {};
    outL.fill(0.0f);
    outR.fill(0.0f);

    {
        base::rt::ScopedRealtimeThread rt;
        bank.setInstrument(0, 0, &base, false);
        bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
    }
    CHECK(bank.fadingInstruments(0, 0) == 0);
    CHECK(bank.fadeForcedDrops() == 0u);
    CHECK(base.drops_ == 0);

    FadeMock* chain[5] = {&c0, &c1, &c2, &c3, &c4};
    for (int k = 0; k < 4; ++k)
    {
        base::rt::ScopedRealtimeThread rt;
        bank.setInstrument(0, 0, chain[static_cast<std::size_t>(k)], true);
        bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
    }
    CHECK(bank.fadingInstruments(0, 0) == 4);
    CHECK(bank.fadeForcedDrops() == 0u);
    CHECK(base.drops_ == 0);
    CHECK(c0.drops_ == 0);
    CHECK(c1.drops_ == 0);
    CHECK(c2.drops_ == 0);
    CHECK(c3.drops_ == 0);

    {
        base::rt::ScopedRealtimeThread rt;
        bank.setInstrument(0, 0, chain[4], true);
        bank.render(0, 0, in.data(), 2, outL.data(), outR.data());
    }
    CHECK(bank.fadingInstruments(0, 0) == 4);
    CHECK(bank.fadeForcedDrops() == 1u);
    CHECK(c0.drops_ == 1);
    CHECK(base.drops_ == 0);
    CHECK(c1.drops_ == 0);
    CHECK(c2.drops_ == 0);
    CHECK(c3.drops_ == 0);
    CHECK(c4.drops_ == 0);
    {
        base::rt::ScopedRealtimeThread rt;
        bank.setInstrument(0, 0, &base, false);
        bank.forget(&c0);
        bank.forget(&c1);
        bank.forget(&c2);
        bank.forget(&c3);
        bank.forget(&c4);
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}

TEST_CASE("b2.bridge.queue_drops: cmd/install/note saturation increments per-queue telemetry without leaks",
          "[b2][engine][bridge]")
{
    [[maybe_unused]] const std::size_t violationsBefore = base::rt::violationCount();
    CHECK(engine::bridge::EngineBridge::kMsgCapacity == static_cast<std::size_t>(4096));
    CHECK(engine::bridge::EngineBridge::kNoteCapacity == static_cast<std::size_t>(256));

    {
        auto e = makeB2Engine();
        engine::bridge::EngineBridge b(*e);
        int okCount = 0;
        int failCount = 0;
        for (int i = 0; i < 5000; ++i)
        {
            if (b.setParam(params::ParamId::TrackVolume, b2TrackScope(0, 0), 1.0f))
                ++okCount;
            else
                ++failCount;
        }
        CHECK(okCount > 0);
        CHECK(failCount > 0);
        CHECK(b.cmdDropped() == static_cast<std::uint64_t>(failCount));
        CHECK(b.installDropped() == 0u);
        CHECK(b.noteDropped() == 0u);
        CHECK(b.dropped() == static_cast<std::uint64_t>(failCount));
        CHECK(b.dropped() == b.cmdDropped() + b.installDropped() + b.noteDropped());
    }

    {
        gB2InstallDestroyed = 0;
        int okCount = 0;
        int failCount = 0;
        {
            auto e = makeB2Engine();
            engine::bridge::EngineBridge b(*e);
            for (int i = 0; i < 5000; ++i)
            {
                int* obj = new int(i);
                if (b.installRaw(engine::bridge::InstallKind::Chain, 0, 0, obj, &b2InstallDestroy))
                    ++okCount;
                else
                    ++failCount;
            }
            CHECK(okCount > 0);
            CHECK(failCount > 0);
            CHECK(b.installDropped() == static_cast<std::uint64_t>(failCount));
            CHECK(b.cmdDropped() == 0u);
            CHECK(b.noteDropped() == 0u);
            CHECK(b.dropped() == static_cast<std::uint64_t>(failCount));
            CHECK(b.dropped() == b.cmdDropped() + b.installDropped() + b.noteDropped());
        }
        CHECK(gB2InstallDestroyed == okCount + failCount);
    }

    {
        auto e = makeB2Engine();
        engine::bridge::EngineBridge b(*e);
        int okCount = 0;
        int failCount = 0;
        for (int i = 0; i < 1000; ++i)
        {
            engine::notes::LiveNote n {};
            n.track = static_cast<std::uint8_t>(0);
            n.velocity = static_cast<std::uint8_t>(100);
            n.key = static_cast<std::uint8_t>(60);
            if (b.postNote(n))
                ++okCount;
            else
                ++failCount;
        }
        CHECK(okCount == static_cast<int>(engine::bridge::EngineBridge::kNoteCapacity));
        CHECK(failCount > 0);
        CHECK(b.noteDropped() == static_cast<std::uint64_t>(failCount));
        CHECK(b.cmdDropped() == 0u);
        CHECK(b.installDropped() == 0u);
        CHECK(b.dropped() == static_cast<std::uint64_t>(failCount));
        CHECK(b.dropped() == b.cmdDropped() + b.installDropped() + b.noteDropped());
    }
#if APP_RT_CHECKS
    CHECK(base::rt::violationCount() == violationsBefore);
#endif
}
