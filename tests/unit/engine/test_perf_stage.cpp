// PerfStage (SEQ-030; ported from v1 test_perf_stage / test_perf_engine): per scene/track RETRIGGER values and lock
// overrides, the block's pending events walked in frame order, choke groups, STOP / scene cuts, and — on the
// sequencer rig — ratchets of a gated track paired with Offs so no key overlaps itself and no note is left on.
#include "SeqRig.h"

#include "engine/seq/PerfStage.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <vector>

using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteSource;
namespace seq = engine::seq;

namespace
{
struct Block
{
    engine::BlockContext ctx {};
    engine::BlockBuffers::Timing timing {};
    Block(double bpm, bool playing = true)
    {
        ctx.bpm = bpm;
        ctx.playing = playing;
    }
};

NoteEvent stepEvent(int track, int frame, NoteKind kind = NoteKind::On)
{
    NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track);
    e.velocity = 100;
    e.kind = kind;
    e.source = NoteSource::Sequencer;
    e.frame = static_cast<std::uint8_t>(frame);
    return e;
}

std::vector<int> retrigFrames(const engine::notes::NoteRouter& router, int track = -1)
{
    std::vector<int> out;
    for (const auto& ev : router.blockEvents())
        if (ev.source == NoteSource::Retrigger && (track < 0 || ev.track == track))
            out.push_back(ev.frame);
    return out;
}
// 1/8 step = 10 frames: a step is 80 frames.
constexpr double kFastBpm = 15.0 * 44100.0 / 80.0;
} // namespace

TEST_CASE("perf.stage: RETRIGGER values per scene and track, clamped; a step's locks override them", "[perf][stage]")
{
    seq::PerfStage s;
    CHECK(s.trackRetrig(0, 0).count == 1);
    CHECK(s.trackRetrig(0, 0).speedIndex == seq::kDefaultRetrigSpeed);
    s.setRetrig(2, 5, 9, 7);  // speed clamped to 5
    s.setRetrig(3, 5, 0, -1); // count clamped to 1, speed to 0
    CHECK(s.trackRetrig(2, 5).count == 9);
    CHECK(s.trackRetrig(2, 5).speedIndex == 5);
    CHECK(s.trackRetrig(3, 5).count == 1);
    CHECK(s.trackRetrig(3, 5).speedIndex == 0);
    CHECK(s.trackRetrig(0, 5).count == 1);
    s.setRetrig(2, 5, 40, 2);
    CHECK(s.trackRetrig(2, 5).count == seq::kMaxRetrigCount);

    std::vector<float> values(model::kLockSlotCount, 0.0f);
    values[seq::kLockSlotRetrigCount] = 3.0f;
    values[seq::kLockSlotRetrigSpeed] = 0.0f;
    const engine::notes::LockSet set {1ull << seq::kLockSlotRetrigCount | 1ull << seq::kLockSlotRetrigSpeed,
                                      values.data(), nullptr};
    NoteEvent e = stepEvent(5, 0);
    CHECK(s.specOf(2, e).count == 16);
    e.locks = &set;
    CHECK(s.specOf(2, e).count == 3);
    CHECK(s.specOf(2, e).speedIndex == 0);
}

TEST_CASE("perf.stage: pending events in frame order — the previous step's repeats before the new step", "[perf][stage]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    Block b(kFastBpm);
    s.setRetrig(0, 1, 16, 0);
    REQUIRE(router.push(stepEvent(1, 0)));
    s.process(b.ctx, b.timing, router);
    CHECK(s.repeatsThisBlock() == 6); // 10, 20, …, 60
    router.process();
    // Next block: a new step at frame 25 cancels the repeats from 30 on; its own start at 35, 45, 55.
    REQUIRE(router.push(stepEvent(1, 25)));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(retrigFrames(router) == std::vector<int> {6, 16, 35, 45, 55});
}

TEST_CASE("perf.stage: an On of a choke-group member cuts the others' repeats from its frame; Choke cancels the track",
          "[perf][stage][choke]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    router.setChoke(0, 1, 3);
    router.setChoke(0, 2, 3);
    Block b(kFastBpm);
    s.setRetrig(0, 1, 16, 0);
    s.setRetrig(0, 4, 16, 0);
    REQUIRE(router.push(stepEvent(1, 0)));
    REQUIRE(router.push(stepEvent(4, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK(retrigFrames(router, 1).size() == 6u);

    // A pad hit on track 2 (same group) at frame 0 of the next block: track 1's repeats end; track 4 keeps going.
    NoteEvent pad {};
    pad.track = 2;
    pad.velocity = 100;
    pad.kind = NoteKind::On;
    pad.source = NoteSource::Pad;
    pad.frame = 0;
    REQUIRE(router.push(pad));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(retrigFrames(router, 1) == std::vector<int> {});
    CHECK(retrigFrames(router, 4) == std::vector<int> {6, 16, 26, 36, 46, 56});
    CHECK_FALSE(s.retrig.pending(1));

    // A Choke event of track 4 at frame 30: its repeats before 30 fire, the rest are cancelled.
    NoteEvent choke {};
    choke.track = 4;
    choke.kind = NoteKind::Choke;
    choke.source = NoteSource::Pad;
    choke.frame = 30;
    REQUIRE(router.push(choke));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(retrigFrames(router, 4) == std::vector<int> {2, 12, 22});
    CHECK(s.retrig.pendingMask() == 0);
}

TEST_CASE("perf.stage: a repeat that chokes another group member cancels that track's later repeats", "[perf][stage][choke]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    router.setChoke(0, 6, 1);
    router.setChoke(0, 7, 1);
    Block b(kFastBpm);
    s.setRetrig(0, 6, 16, 0); // repeats every 10 frames
    s.setRetrig(0, 7, 16, 5); // repeats every 80 frames
    REQUIRE(router.push(stepEvent(7, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    REQUIRE(router.push(stepEvent(6, 0))); // the On cuts track 7 at once
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK_FALSE(s.retrig.pending(7));
    CHECK(s.retrig.pending(6));
    // Track 7 re-armed by a HALF step (no cut of its own): track 6's next repeat (an On of the group) cancels it from
    // the next block on.
    REQUIRE(router.push(stepEvent(7, 63, NoteKind::Half)));
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK(s.retrig.pending(7)); // armed at 63, after track 6's repeats of this block
    s.process(b.ctx, b.timing, router);
    router.process();
    s.afterRouter(router);
    CHECK_FALSE(s.retrig.pending(7));
}

TEST_CASE("perf.stage: STOP, pause and a start edge drop every ratchet; a scene switch cuts at its boundary",
          "[perf][stage]")
{
    seq::PerfStage s;
    engine::notes::NoteRouter router;
    router.prepare();
    Block b(kFastBpm);
    for (int sc = 0; sc < 2; ++sc)
        s.setRetrig(sc, 3, 16, 0);
    REQUIRE(router.push(stepEvent(3, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    CHECK(s.retrig.pending(3));
    Block stopped(kFastBpm, false);
    s.process(stopped.ctx, stopped.timing, router);
    router.process();
    CHECK(s.retrig.pendingMask() == 0);

    REQUIRE(router.push(stepEvent(3, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    Block start(kFastBpm);
    start.ctx.startedThisBlock = true;
    s.process(start.ctx, start.timing, router);
    router.process();
    CHECK(retrigFrames(router).empty());
    CHECK(s.retrig.pendingMask() == 0);

    // Scene 0 → 1 with the boundary at frame 32: the old ratchet fires at 6, 16, 26 only.
    REQUIRE(router.push(stepEvent(3, 0)));
    s.process(b.ctx, b.timing, router);
    router.process();
    Block sw(kFastBpm);
    sw.timing.scene = 1;
    sw.timing.boundary.has = true;
    sw.timing.boundary.frame = 32;
    s.process(sw.ctx, sw.timing, router);
    router.process();
    CHECK(retrigFrames(router) == std::vector<int> {6, 16, 26});
    CHECK(s.scene() == 1);
    CHECK(s.retrig.pendingMask() == 0);
}

TEST_CASE("perf.stage: on the sequencer, a step's RETRIGGER CNT lock ratchets it at 1/4 step", "[perf][stage][seq]")
{
    seqtest::Rig rig;
    seq::PerfStage perf;
    perf.setSequencer(&rig.seq);
    rig.perf = &perf;
    auto p = seqtest::pattern(16, 2, {0, 8});
    p.setLock(model::StepLock {0, 2, model::LockSlot::RetriggerCount, 4.0, model::LockChange::Revert});
    rig.setPattern(0, 0, p);
    rig.clock.play();
    rig.runUntilPpq(3.9); // one pass, not the next pass's step 1
    const auto ons = rig.of(NoteKind::On, 2);
    REQUIRE(ons.size() == 5u); // step 0 + 3 repeats, step 8
    const double step = seq::stepSamplesAt(44100.0, 120.0);
    for (int k = 1; k < 4; ++k)
    {
        CHECK(ons[static_cast<std::size_t>(k)].e.source == NoteSource::Retrigger);
        CHECK(ons[static_cast<std::size_t>(k)].frame == static_cast<std::int64_t>(k * step / 4.0 + 0.5));
    }
    CHECK(ons[4].e.source == NoteSource::Sequencer);
    CHECK(rig.of(NoteKind::Off, 2).empty()); // a sample track: ungated
}

TEST_CASE("perf.stage: ratchets of a gated track pair every note with an Off; a ratchet never overlaps itself",
          "[perf][stage][seq][gate]")
{
    for (const float gateSteps : {0.25f, 1.0f, 4.0f})
        for (const int speed : {2, 4})
        {
            INFO("gate " << gateSteps << " speed " << speed);
            seqtest::Rig rig;
            seq::PerfStage perf;
            perf.setSequencer(&rig.seq);
            rig.perf = &perf;
            rig.seq.setGateSteps(0, 2, gateSteps);
            perf.setRetrig(0, 2, 4, speed);
            rig.setPattern(0, 0, seqtest::pattern(16, 2, {0, 4, 8, 12}));
            rig.clock.play();
            rig.runUntilPpq(8.0);
            rig.clock.stop();
            rig.run(2); // the stop flushes whatever is still pending
            CHECK(rig.seq.pendingOffs() == 0);

            const auto ons = rig.of(NoteKind::On, 2);
            const auto offs = rig.of(NoteKind::Off, 2);
            CHECK(ons.size() >= 16u);
            REQUIRE(ons.size() == offs.size());
            std::map<std::int32_t, std::int64_t> onAt, offAt;
            for (const auto& h : ons)
            {
                REQUIRE(h.e.noteId != engine::notes::kNoNote);
                CHECK(onAt.emplace(h.e.noteId, h.frame).second);
            }
            for (const auto& h : offs)
                CHECK(offAt.emplace(h.e.noteId, h.frame).second);
            CHECK(onAt.size() == offAt.size());
            // Every note of a ratchet ends before (or as) its next repeat starts, and lasts at most its gate.
            const double gateFrames = static_cast<double>(gateSteps) * seq::stepSamplesAt(44100.0, 120.0);
            for (std::size_t i = 0; i < ons.size(); ++i)
            {
                const auto id = ons[i].e.noteId;
                REQUIRE(offAt.count(id) == 1u);
                const auto end = offAt[id];
                CHECK(end > ons[i].frame);
                CHECK(static_cast<double>(end - ons[i].frame) <= gateFrames + 1.0);
                if (i + 1 < ons.size() && ons[i + 1].e.source == NoteSource::Retrigger)
                    CHECK(end <= ons[i + 1].frame); // inside one ratchet (separate steps may overlap, as without it)
            }
        }
}
