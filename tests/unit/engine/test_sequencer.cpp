// engine::seq::Sequencer at stage level (the v1 suite drove the whole engine; its timing, boundary and record cases are
// re-stated here on the switcher + sequencer + NoteRouter rig): sample-exact step frames, swing, offsets across the
// wrap, the pattern switch split, the pre-count, recording (quantise, "recorded this pass", ERASE, PAD STARTS SEQ), and
// v2's paired Offs (LENGTH, its lock, stop flush, heap overflow).
#include "SeqRig.h"

#include "engine/seq/Quantize.h"
#include "engine/voice/SlicePadLocks.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <map>

using namespace seqtest;
using engine::EngineEvent;

TEST_CASE("seq.timing: a 16-step FULL pattern at 120 BPM / 44.1 kHz fires step n on frame ⌊n × 5512.5⌋, once",
          "[seq]")
{
    Rig r;
    std::initializer_list<int> all {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    r.setPattern(0, 0, pattern(16, 3, all)); // lint-ok: 16 steps
    r.clock.play();
    r.runUntilPpq(8.0 + 0.01); // two passes and step 1 of the third
    const auto ons = r.of(NoteKind::On, 3);
    REQUIRE(ons.size() == 33);
    for (std::size_t i = 0; i < ons.size(); ++i)
    {
        INFO("step " << i);
        CHECK(ons[i].frame == frameOf(static_cast<double>(i) * 0.25));
        CHECK(ons[i].e.source == NoteSource::Sequencer);
        CHECK(ons[i].e.velocity == 100);
        CHECK(ons[i].e.ducks);
    }
    CHECK(r.of(NoteKind::Off).empty()); // a sample track has no gate: no Offs
}

TEST_CASE("seq.timing: swing 50 % delays the even steps by half a step, 75 % by three quarters; 0 is straight",
          "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 1, 2, 3})); // lint-ok: steps
    r.seq.setSwing(50);
    CHECK(r.seq.swing() == 0.5f);
    r.clock.play();
    r.runUntilPpq(1.1);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 4);
    CHECK(ons[0].frame == frameOf(0.0));
    CHECK(ons[1].frame == frameOf(0.25 + 0.125));
    CHECK(ons[2].frame == frameOf(0.5));
    CHECK(ons[3].frame == frameOf(0.75 + 0.125));
    r.seq.setSwing(90); // clamped to 75 %
    CHECK(r.seq.swing() == 0.75f);
    r.seq.setSwing(-5);
    CHECK(r.seq.swing() == 0.0f);
}

TEST_CASE("seq.timing: OFF SET −24/24 on step 1 fires at the end of the previous pass, never before the first",
          "[seq]")
{
    Rig r;
    auto p = pattern(8, 1, {0});
    p.setLock({.step = 0, .track = 1, .slot = model::LockSlot::Offset, .value = -24.0});
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(6.0 + 0.01); // 3 passes of 2 quarters
    const auto ons = r.of(NoteKind::On, 1);
    REQUIRE(ons.size() == 3); // the first pass's step 1 would be at −0.25: nothing fires
    CHECK(ons[0].frame == frameOf(2.0 - 0.25));
    CHECK(ons[1].frame == frameOf(4.0 - 0.25));
    CHECK(ons[2].frame == frameOf(6.0 - 0.25));
    // The track's OFF SET applies to steps without their own; a cell's micro timing is its own.
    Rig t;
    auto q = pattern(16, 2, {4, 8}); // lint-ok: steps
    q.cells[2][8].offset = 12;
    t.setPattern(0, 0, q);
    t.seq.setTrackOffset(0, 2, 6);
    t.clock.play();
    t.runUntilPpq(3.0);
    const auto ons2 = t.of(NoteKind::On, 2);
    REQUIRE(ons2.size() == 2);
    CHECK(ons2[0].frame == frameOf(1.0 + 0.25 * 6 / 24));
    CHECK(ons2[1].frame == frameOf(2.0 + 0.25 * 12 / 24));
}

TEST_CASE("seq.timing: an 8-step pattern wraps after 8 steps; STOP rewinds to step 1", "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(8, 0, {0, 7}));
    r.clock.play();
    r.runUntilPpq(4.01);
    auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 5);
    CHECK(ons[2].frame == frameOf(2.0));
    CHECK(r.seq.playStep() == 0);
    r.clock.stop();
    r.run(4);
    r.hits.clear();
    r.clock.play();
    const auto start = r.clock.block * engine::kBlockFrames;
    r.run(2);
    ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 1);
    CHECK(ons[0].frame == start); // step 1 on the start frame
}

TEST_CASE("seq.switch: a PATTERN switch plays the old pattern before the boundary and the new one from it", "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 15})); // lint-ok: steps
    r.setPattern(0, 1, pattern(16, 1, {0, 1}));  // lint-ok: steps
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(0, 1);
    r.runUntilPpq(4.6);
    const auto old = r.of(NoteKind::On, 0);
    const auto now = r.of(NoteKind::On, 1);
    REQUIRE(old.size() == 2); // steps 1 and 16 of the first pass
    CHECK(old[1].frame == frameOf(3.75));
    REQUIRE(now.size() == 2);
    CHECK(now[0].frame == frameOf(4.0)); // the new pattern's step 1 on the boundary frame
    CHECK(now[1].frame == frameOf(4.25));
}

TEST_CASE("seq.precount: the count-in plays no pattern; step 1 sounds on PPQ 0", "[seq]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {0, 4})); // lint-ok: steps
    r.clock.play(-4.0);
    r.clock.preCount = true;
    r.runUntilPpq(-0.01);
    CHECK(r.hits.empty());
    r.clock.preCount = false;
    r.runUntilPpq(1.1);
    const auto ons = r.of(NoteKind::On, 0);
    REQUIRE(ons.size() == 2);
    CHECK(ons[0].frame == frameOf(4.0)); // the clock started at −4
}

TEST_CASE("seq.locks: the cell's LockSet travels with the step; PARAM steps are LockOnly and do not duck", "[seq]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 2}); // lint-ok: steps
    p.cells[0][2].trig = model::Trig::Param;
    p.setLock({.step = 2, .track = 0, .slot = model::LockSlot::Pitch, .value = 7.0});
    p.cells[0][4].trig = model::Trig::Half;
    r.setPattern(0, 0, p);
    r.clock.play();
    r.runUntilPpq(1.1);
    REQUIRE(r.hits.size() == 3);
    CHECK(r.hits[0].e.locks == nullptr);
    CHECK(r.hits[1].e.kind == NoteKind::LockOnly);
    CHECK_FALSE(r.hits[1].e.ducks);
    float v = 0;
    REQUIRE(r.hits[1].e.locks != nullptr);
    CHECK(r.hits[1].e.locks->get(static_cast<int>(model::LockSlot::Pitch), v));
    CHECK(v == 7.0f);
    CHECK(r.hits[2].e.kind == NoteKind::Half);
    CHECK(r.hits[2].e.ducks);
}

TEST_CASE("seq.record: STEP quantise stores the nearest step; a hit before its step keeps it from sounding twice",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    // A pad hit at the block that starts just before step 5 (PPQ 1.0): quantised onto step 5.
    r.runUntilPpq(1.0 - 3 * engine::kBlockFrames * r.clock.ppqPerFrame());
    r.step({{.pad = 0, .track = 0, .velocity = 90}});
    r.step({{.pad = 0, .track = 0, .velocity = 0}});
    auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].track == 0);
    CHECK(rec[0].step == 4);
    CHECK(rec[0].offset24 == 0);
    CHECK(rec[0].value == 90);
    CHECK_FALSE(rec[0].pitched);
    CHECK((r.seq.recordedThisPass(0) >> 4 & 1u) == 1u);
    // The message thread writes the step; the new pattern object arrives before step 5 plays: it does not sound now.
    r.setPattern(0, 0, pattern(16, 0, {4})); // lint-ok: steps
    r.runUntilPpq(1.5);
    CHECK(r.of(NoteKind::On, 0).size() == 1); // the live hit only
    // … but it does on the next pass.
    r.runUntilPpq(5.5);
    CHECK(r.of(NoteKind::On, 0).size() == 2);
    // OFF stores the exact timing; nothing is recorded while not armed.
    r.events.events.clear();
    r.seq.setRecordQuantize(model::QuantizeUnit::Off);
    r.runUntilPpq(6.1);
    r.step({{.pad = 1, .track = 1, .velocity = 80}});
    rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    const double pos = (r.clock.ppqAt(r.clock.block - 1) - 4.0) / 0.25;
    CHECK(rec[0].step == static_cast<int>(std::floor(pos + 0.5)));
    CHECK(rec[0].offset24 == static_cast<int>(std::lround((pos - rec[0].step) * 24)));
    r.seq.setRecordArmed(false);
    r.events.events.clear();
    r.step({{.pad = 1, .track = 1, .velocity = 80}});
    CHECK(r.events.events.empty());
}

TEST_CASE("seq.record: the grid of every PAD QUANTIZE unit", "[seq][record]")
{
    using engine::seq::gridIn24ths;
    using engine::seq::quantizeHit;
    using model::QuantizeUnit;
    CHECK(gridIn24ths(QuantizeUnit::Off, 16) == 1);    // lint-ok: length
    CHECK(gridIn24ths(QuantizeUnit::Step, 16) == 24);  // lint-ok: length
    CHECK(gridIn24ths(QuantizeUnit::Beat, 16) == 96);  // lint-ok: length
    CHECK(gridIn24ths(QuantizeUnit::Bar, 16) == 384);  // lint-ok: length
    CHECK(gridIn24ths(QuantizeUnit::Pattern, 12) == 288);
    auto q = quantizeHit(5.4, 16, 24, 0.0); // lint-ok: length
    CHECK((q.step == 5 && q.offset24 == 0 && ! q.wrapped));
    q = quantizeHit(5.4, 16, 96, 0.0); // BEAT: step 5 → step 4 (beat 2) // lint-ok: length
    CHECK((q.step == 4 && q.offset24 == 0));
    q = quantizeHit(15.7, 16, 24, 0.0); // the next pass's step 1 // lint-ok: length
    CHECK((q.step == 0 && q.wrapped));
    q = quantizeHit(5.4, 16, 16, 0.0); // v1's 1/16T grid still works: 5.4 steps → 5 + 8/24 // lint-ok: length
    CHECK((q.step == 5 && q.offset24 == 8));
    q = quantizeHit(3.3, 8, 1, 0.5); // OFF on a swung step: compensated
    CHECK((q.step == 3 && q.offset24 == static_cast<int>(std::lround((3.3 - 3 - 0.5) * 24))));
    q = quantizeHit(3.2, 8, 1, 0.75); // 75% swing on an odd step: compensated, not clamped to 0.5
    CHECK((q.step == 3 && q.offset24 == static_cast<int>(std::lround((3.2 - 3.0 - 0.75) * 24))));
    CHECK(q.offset24 == -13); // (3.2 - 3 - 0.75) × 24 = -13.2; a 0.5 clamp would give -7
}

TEST_CASE("seq.record: ERASE held removes the track's triggers as the playhead passes", "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 5, {0, 4, 8})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.clock.play();
    r.runUntilPpq(0.5);
    r.seq.setErase(5, true);
    r.runUntilPpq(2.5);
    r.seq.setErase(5, false);
    r.runUntilPpq(3.9);
    CHECK(r.of(NoteKind::On, 5).size() == 1); // step 1 only
    const auto erased = r.events.of(EngineEvent::Kind::ErasedStep);
    REQUIRE(erased.size() == 2);
    CHECK(erased[0].step == 4);
    CHECK(erased[1].step == 8);
}

TEST_CASE("seq.record: PAD STARTS SEQ — the first hit while stopped and armed is step 1 and starts the transport",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.step({{.pad = 2, .track = 2, .velocity = 100}});
    CHECK(r.events.events.empty()); // off by default
    CHECK_FALSE(r.seq.takeStartRequest());
    r.seq.setPadStartsSequence(true);
    r.step({{.pad = 2, .track = 2, .velocity = 100}});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 0);
    CHECK(r.seq.takeStartRequest());
    CHECK_FALSE(r.seq.takeStartRequest());
    // Step 1 does not sound a second time when the pass starts, though the pattern now holds it.
    r.setPattern(0, 0, pattern(16, 2, {0})); // lint-ok: steps
    r.clock.play();
    r.run(4);
    for (const auto& h : r.of(NoteKind::On, 2))
        CHECK(h.e.source == NoteSource::Pad); // the two live hits; no sequencer step
}

TEST_CASE("seq.gate: a gated track pairs every On with an Off of its noteId LENGTH steps later", "[seq][gate]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 4, {0, 2, 3})); // lint-ok: steps
    r.seq.setGateSteps(0, 4, 1.0f);
    r.seq.setGateSteps(0, 5, 0.0f);
    r.clock.play();
    r.runUntilPpq(1.5);
    const auto ons = r.of(NoteKind::On, 4);
    const auto offs = r.of(NoteKind::Off, 4);
    REQUIRE(ons.size() == 3);
    REQUIRE(offs.size() == 3);
    const auto gate = static_cast<std::int64_t>(std::llround(0.25 / r.clock.ppqPerFrame()));
    for (std::size_t i = 0; i < ons.size(); ++i)
    {
        INFO("note " << i);
        CHECK(ons[i].e.noteId != engine::notes::kNoNote);
        CHECK(offs[i].e.noteId == ons[i].e.noteId);
        CHECK(offs[i].frame == ons[i].frame + gate);
        CHECK(offs[i].e.source == NoteSource::Sequencer);
    }
    // Step 3's Off and step 4's On share a frame: the Off is pushed first (the router's sort is stable).
    const auto it3 = std::find_if(r.hits.begin(), r.hits.end(), [&](const Hit& h) { return h.e.noteId == ons[1].e.noteId && h.e.kind == NoteKind::Off; });
    const auto it4 = std::find_if(r.hits.begin(), r.hits.end(), [&](const Hit& h) { return h.e.noteId == ons[2].e.noteId; });
    CHECK(it3 < it4);
    CHECK(r.seq.pendingOffs() == 0);
    CHECK(r.seq.gateSteps(0, 4) == 1.0f);
    r.seq.setGateSteps(0, 4, 500.0f);
    CHECK(r.seq.gateSteps(0, 4) == 64.0f);
    r.seq.setGateSteps(0, 4, 0.1f);
    CHECK(r.seq.gateSteps(0, 4) == 0.25f);
}

TEST_CASE("seq.gate: a step's LENGTH lock overrides the track's; overlapping notes keep their own Offs", "[seq][gate]")
{
    Rig r;
    auto p = pattern(16, 1, {0, 1, 2}); // lint-ok: steps
    p.setLock({.step = 1, .track = 1, .slot = model::LockSlot::MidiLength, .value = 0.5});
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 1, 8.0f); // 2 quarters: every note overlaps the next
    r.clock.play();
    r.runUntilPpq(3.0);
    const auto ons = r.of(NoteKind::On, 1);
    REQUIRE(ons.size() == 3);
    std::map<std::int32_t, std::int64_t> offAt;
    for (const auto& h : r.of(NoteKind::Off, 1))
        offAt[h.e.noteId] = h.frame;
    REQUIRE(offAt.size() == 3);
    const double ppf = r.clock.ppqPerFrame();
    CHECK(offAt[ons[0].e.noteId] == ons[0].frame + std::llround(8 * 0.25 / ppf));
    CHECK(offAt[ons[1].e.noteId] == ons[1].frame + std::llround(0.5 * 0.25 / ppf));
    CHECK(offAt[ons[2].e.noteId] == ons[2].frame + std::llround(8 * 0.25 / ppf));
}

TEST_CASE("seq.gate: STOP and pause send every pending Off at once; a lone PARAM step gets none", "[seq][gate]")
{
    Rig r;
    auto p = pattern(16, 0, {0, 4}); // lint-ok: steps
    p.cells[0][4].trig = model::Trig::Param;
    r.setPattern(0, 0, p);
    r.seq.setGateSteps(0, 0, 64.0f);
    r.clock.play();
    r.runUntilPpq(1.5);
    CHECK(r.seq.pendingOffs() == 1);
    CHECK(r.of(NoteKind::Off).empty());
    r.clock.stop();
    const auto stopAt = r.clock.block * engine::kBlockFrames;
    r.step();
    const auto offs = r.of(NoteKind::Off, 0);
    REQUIRE(offs.size() == 1);
    CHECK(offs[0].frame == stopAt);
    CHECK(r.seq.pendingOffs() == 0);
}

TEST_CASE("seq.gate: a full Off heap sends its earliest Off early; every On still gets its Off", "[seq][gate]")
{
    Rig r;
    model::Pattern p;
    p.length = 64; // lint-ok: steps
    for (int t = 0; t < engine::kTracks; ++t)
    {
        for (int s = 0; s < p.length; ++s)
            p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)].trig = model::Trig::Full;
        r.seq.setGateSteps(0, t, 64.0f); // lint-ok: steps
    }
    r.setPattern(0, 0, p);
    r.clock.bpm = 300.0;
    r.clock.play();
    r.runUntilPpq(12.0); // 48 steps × 16 tracks = 768 overlapping notes
    CHECK(r.seq.offsForced() > 0);
    CHECK(r.seq.pendingOffs() <= engine::seq::Sequencer::kMaxPendingOffs);
    r.clock.stop();
    r.run(40); // the router takes 64 events a block
    const auto ons = r.of(NoteKind::On);
    const auto offs = r.of(NoteKind::Off);
    CHECK(r.seq.pendingOffs() == 0);
    std::map<std::int32_t, int> paired;
    for (const auto& h : ons)
        ++paired[h.e.noteId];
    for (const auto& h : offs)
        --paired[h.e.noteId];
    int unpaired = 0;
    for (const auto& [id, n] : paired)
        unpaired += n != 0;
    CHECK(unpaired == 0);
    CHECK(ons.size() == offs.size());
}

TEST_CASE("seq.pattern: buildPattern compiles the model pattern", "[seq]")
{
    model::Pattern p;
    p.length = 200;
    p.trackMutes[3] = true;
    p.trackSolos[0] = p.trackSolos[15] = true; // lint-ok: track 16
    p.cells[2][5].trig = model::Trig::Half;
    p.cells[2][5].velocity = 0; // clamped to 1
    p.cells[2][6].trig = model::Trig::Full;
    p.cells[2][6].retrig = 3;
    p.cells[2][7].trig = model::Trig::Full;
    p.cells[2][7].offset = 5;
    p.setLock({.step = 7, .track = 2, .slot = model::LockSlot::Offset, .value = -30.0}); // the lock wins, clamped
    p.setLock({.step = 7, .track = 2, .slot = model::LockSlot::RetriggerSpeed, .value = 4.0});
    p.setLock({.step = 7, .track = 2, .slot = model::LockSlot::Volume, .value = 90.0, .change = model::LockChange::Hold});
    p.setLock({.step = 9, .track = 1, .slot = model::LockSlot::Pitch, .value = -3.0});
    const auto* d = engine::seq::buildPattern(p);
    CHECK(d->length == 64);
    CHECK(d->trackMutes == 0x0008);
    CHECK(d->trackSolos == 0x8001);
    CHECK(d->triggerMask[2] == ((1ull << 5) | (1ull << 6) | (1ull << 7)));
    CHECK(d->triggerMask[1] == 0); // a lock without a trigger is no content
    const auto& half = d->cells[5][2];
    CHECK(half.kind == engine::notes::NoteKind::Half);
    CHECK(half.velocity == 1);
    CHECK_FALSE(half.ownOffset());
    CHECK(d->cells[6][2].retrigCount == 3);
    const auto& c = d->cells[7][2];
    CHECK(c.ownOffset());
    CHECK(c.offset24 == -24);
    CHECK(c.retrigSpeed == 5);
    REQUIRE(d->locks.size() == 2);
    const auto* l = d->lockOf(c);
    REQUIRE(l != nullptr);
    float v = 0;
    CHECK(l->get(static_cast<int>(model::LockSlot::Volume), v));
    CHECK(v == 90.0f);
    CHECK(l->change[static_cast<int>(model::LockSlot::Volume)] == static_cast<std::uint8_t>(model::LockChange::Hold));
    CHECK_FALSE(l->get(static_cast<int>(model::LockSlot::Pitch), v));
    CHECK(d->lockOf(d->cells[9][1]) != nullptr);
    CHECK(d->lockOf(d->cells[0][0]) == nullptr);
    engine::seq::destroyPattern(d);
}

namespace
{
// A live pad hit that was heard `ppqBack` before the block being rendered (the output latency back, as
// Engine::heardOffset says it): its recordFrames.
engine::notes::LiveNote heardHit(Rig& r, int track, double ppqBack)
{
    engine::notes::LiveNote n {.pad = static_cast<std::int8_t>(track), .track = static_cast<std::uint8_t>(track),
                                .velocity = 100};
    n.recordFrames = -static_cast<std::int32_t>(std::lround(ppqBack / r.clock.ppqPerFrame()));
    return n;
}
} // namespace

TEST_CASE("seq.record: a pad hit is recorded on the step that was heard, not the one being rendered", "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    // The render is at step 6 (PPQ 1.27); the listener heard step 5 (PPQ 1.06) when the pad was hit, 0.21 PPQ
    // (≈ 77 ms at 120 BPM: two 1536-frame periods) earlier.
    r.runUntilPpq(1.27);
    const double p0 = r.clock.ppqAt(r.clock.block);
    r.step({heardHit(r, 0, p0 - 1.06)});
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].step == 4); // step 5, where it was heard (the render's step 6 without the latency)
    CHECK(rec[0].scene == 0);
    CHECK(rec[0].pattern == 0);
}

TEST_CASE("seq.record: a hit heard on the last step before the wrap and taken after it stays on that step",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    r.runUntilPpq(4.05); // the second pass has begun
    const double p0 = r.clock.ppqAt(r.clock.block);
    r.step({heardHit(r, 0, p0 - 3.76)}); // heard on step 16 of the first pass
    const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1); // was dropped (taken for a count-in hit)
    CHECK(rec[0].step == 15);
}

TEST_CASE("seq.record: a hit heard before a PATTERN switch and taken after it goes to the old pattern",
          "[seq][record]")
{
    Rig r;
    r.setPattern(0, 0, pattern(16, 0, {})); // lint-ok: steps
    r.setPattern(0, 1, pattern(16, 0, {})); // lint-ok: steps
    r.seq.setRecordArmed(true);
    r.seq.setRecordQuantize(model::QuantizeUnit::Step);
    r.clock.play();
    r.runUntilPpq(1.0);
    r.sw.request(0, 1);
    r.runUntilPpq(4.08); // pattern 2 plays from PPQ 4
    const double p0 = r.clock.ppqAt(r.clock.block);
    r.step({heardHit(r, 0, p0 - 3.78)}); // heard on pattern 1's step 16
    auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].pattern == 0);
    CHECK(rec[0].step == 15);
    // A hit heard in the new pattern is the new pattern's.
    r.events.events.clear();
    r.runUntilPpq(4.6);
    r.step({heardHit(r, 0, r.clock.ppqAt(r.clock.block - 1) - 4.5)});
    rec = r.events.of(EngineEvent::Kind::RecordedHit);
    REQUIRE(rec.size() == 1);
    CHECK(rec[0].pattern == 1);
    CHECK(rec[0].step == 2);
}

TEST_CASE("seq.record: onLiveHit with LockSlot::Slice emits EngineEvent::slice (playing and padStarts_ step 0)",
          "[seq][record][slice]")
{
    // Direct Sequencer::onLiveHit while playing and via NoteRouter + SlicePadLocks.
    {
        Rig r;
        r.setPattern(0, 0, pattern(16, 2, {})); // lint-ok: steps
        engine::voice::SlicePadLocks slicePads;
        r.router.setSlicePads(&slicePads);
        r.router.setPadMode(engine::notes::PadMode::Slice);
        r.router.setSelected(2);
        r.seq.setRecordArmed(true);
        r.seq.setRecordQuantize(model::QuantizeUnit::Step);
        r.clock.play();
        r.runUntilPpq(0.5); // step 2

        engine::notes::LiveNote padHit {};
        padHit.pad = 5;
        padHit.track = 0; // SLICE mode routes to pads_.selected (track 2)
        padHit.velocity = 96;
        r.step({padHit});
        slicePads.endBlock();

        const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
        REQUIRE(rec.size() == 1);
        CHECK(rec[0].track == 2);
        CHECK(rec[0].step == 2);
        CHECK(rec[0].slice == 5);
        CHECK(rec[0].value == 96);

        // Direct onLiveHit with LockSlot::Slice on another slice index (11).
        r.events.events.clear();
        std::array<float, model::kLockSlotCount> vals {};
        constexpr int kSliceSlot = static_cast<int>(model::LockSlot::Slice);
        vals[static_cast<std::size_t>(kSliceSlot)] = 11.0f;
        const engine::notes::LockSet locks {std::uint64_t {1} << kSliceSlot, vals.data(), nullptr};
        NoteEvent direct {};
        direct.track = 2;
        direct.velocity = 88;
        direct.kind = NoteKind::On;
        direct.source = NoteSource::Pad;
        direct.frame = 0;
        direct.locks = &locks;
        r.runUntilPpq(1.0); // step 4
        r.seq.onLiveHit(direct, false);
        const auto recDirect = r.events.of(EngineEvent::Kind::RecordedHit);
        REQUIRE(recDirect.size() == 1);
        CHECK(recDirect[0].track == 2);
        CHECK(recDirect[0].step == 4);
        CHECK(recDirect[0].slice == 11);
    }

    // Stopped with padStartsSequence(true): records onto step 0 with slice preserved.
    {
        Rig r;
        r.setPattern(0, 0, pattern(16, 4, {})); // lint-ok: steps
        engine::voice::SlicePadLocks slicePads;
        r.router.setSlicePads(&slicePads);
        r.router.setPadMode(engine::notes::PadMode::Slice);
        r.router.setSelected(4);
        r.seq.setRecordArmed(true);
        r.seq.setPadStartsSequence(true);

        engine::notes::LiveNote padHit {};
        padHit.pad = 7;
        padHit.track = 0;
        padHit.velocity = 110;
        r.step({padHit});
        slicePads.endBlock();

        CHECK(r.seq.takeStartRequest());
        const auto rec = r.events.of(EngineEvent::Kind::RecordedHit);
        REQUIRE(rec.size() == 1);
        CHECK(rec[0].track == 4);
        CHECK(rec[0].step == 0);
        CHECK(rec[0].slice == 7);
    }
}
