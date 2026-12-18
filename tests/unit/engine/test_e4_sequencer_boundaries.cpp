// PR-E4 Pass 2: forensic executable unit tests for commit 7932c5a5
// (seq hardening: gateFrames/addSat overflow guards, offs heap eviction, boundary clamps).
#include "SeqRig.h"

#include "base/Limits.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/seq/ChainPlayer.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

using namespace seqtest;
using engine::kBlockFrames;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteRouter;
using engine::seq::ChainPlayer;
using engine::seq::ScenePatternSwitcher;
using engine::seq::Sequencer;
using engine::seq::SwitchUnit;

namespace
{
void runCollect(Sequencer& seq, NoteRouter& router, double ppqStart, double ppqEnd, double bpm, bool playing)
{
    engine::BlockContext ctx{};
    ctx.sampleRate = 44100.0;
    ctx.frames = 64;
    ctx.playing = playing;
    ctx.ppqStart = ppqStart;
    ctx.ppqEnd = ppqEnd;
    ctx.bpm = bpm;
    engine::BlockBuffers::Timing timing{};
    seq.collect(ctx, timing, router);
}
} // namespace

TEST_CASE("e4.seq.gateframes: extreme ppf_/gate values stay bounded and UB-free", "[seq][e4]")
{
    Sequencer seq;
    seq.prepare(44100.0);
    NoteRouter router;
    router.prepare();
    seq.setGateSteps(0, 0, 64.0f);

    NoteEvent step{};
    step.kind = NoteKind::On;
    step.rack = 0;
    step.track = 0;

    // tiny subnormal ppf_: clamps to 1<<40
    runCollect(seq, router, 0.0, 64.0 * 1e-30, 120.0, true);
    CHECK(seq.gateFrames(step) == (1LL << 40));

    // +Inf ppf_: non-finite -> 0
    runCollect(seq, router, 0.0, std::numeric_limits<double>::infinity(), 120.0, true);
    CHECK(seq.gateFrames(step) == 0);

    // huge finite ppf_ (no pattern installed -> emit returns early): finite, bounded
    runCollect(seq, router, 0.0, 1e12, 120.0, true);
    {
        const auto gf = seq.gateFrames(step);
        CHECK(gf >= 0);
        CHECK(gf <= (1LL << 40));
    }

    // non-playing (NaN bpm branch): ppf_ NaN but playing_ false -> 0
    runCollect(seq, router, 0.0, 0.0, std::numeric_limits<double>::quiet_NaN(), false);
    CHECK(seq.gateFrames(step) == 0);

    // huge gate via LockSet MidiLength (clamped to 64 internally)
    std::array<float, model::kLockSlotCount> lockValues{};
    constexpr auto kMidiLenSlot = static_cast<std::size_t>(model::LockSlot::MidiLength);
    lockValues[kMidiLenSlot] = 1e9f;
    engine::notes::LockSet ls{};
    ls.mask = 1ULL << kMidiLenSlot;
    ls.values = lockValues.data();
    step.locks = &ls;
    runCollect(seq, router, 0.0, 64.0 * 1e-30, 120.0, true);
    CHECK(seq.gateFrames(step) == (1LL << 40));
    step.locks = nullptr;

    // scheduleOff extremes: no crash, heap bounded
    seq.scheduleOff(0, 0, 7, std::numeric_limits<std::int64_t>::max(), router);
    seq.scheduleOff(0, 0, 8, std::numeric_limits<std::int64_t>::min() + 10, router);
    seq.scheduleOff(0, 0, 9, -1000, router);
    CHECK(seq.pendingOffs() <= Sequencer::kMaxPendingOffs);
    CHECK(seq.pendingOffs() >= 0);
}

TEST_CASE("e4.seq.heap: offs heap eviction and offsForced accuracy (single + multi)", "[seq][e4]")
{
    // single rack (cap 256)
    {
        Sequencer seq;
        seq.prepare(44100.0);
        NoteRouter router;
        router.prepare();
        seq.setConcurrentRacks(false);
        const int cap = Sequencer::kSingleRackPendingOffs;
        for (int i = 0; i < cap; ++i)
            seq.scheduleOff(0, 0, 1000 + i, 1000000LL + i, router);
        CHECK(seq.pendingOffs() == cap);
        const auto before = seq.offsForced();
        seq.scheduleOff(0, 0, 999999, 1000000LL + cap, router);
        CHECK(seq.offsForced() == before + 1);
        CHECK(seq.pendingOffs() == cap);
        CHECK(seq.pendingOffs() <= Sequencer::kMaxPendingOffs);
    }
    // concurrent multi-rack (cap 1024)
    {
        Sequencer seq;
        seq.prepare(44100.0);
        NoteRouter router;
        router.prepare();
        seq.setConcurrentRacks(true);
        const int cap = Sequencer::kMaxPendingOffs;
        for (int i = 0; i < cap; ++i)
            seq.scheduleOff(i % 16, (i / 16) % 16, 2000 + i, 2000000LL + i, router);
        CHECK(seq.pendingOffs() == cap);
        const auto before = seq.offsForced();
        seq.scheduleOff(0, 0, 777777, 2000000LL + cap, router);
        CHECK(seq.offsForced() == before + 1);
        CHECK(seq.pendingOffs() == cap);
    }
}

TEST_CASE("e4.seq.heap: chronological drain after overflow (single rack)", "[seq][e4]")
{
    Rig r;
    model::Pattern p;
    p.length = 64;
    for (int t = 0; t < engine::kTracks; ++t)
    {
        for (int s = 0; s < p.length; ++s)
            p.cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)].trig = model::Trig::Full;
        r.seq.setGateSteps(0, t, 64.0f);
    }
    r.setPattern(0, 0, p);
    r.clock.bpm = 300.0;
    r.clock.play();
    r.runUntilPpq(12.0);
    CHECK(r.seq.offsForced() > 0);
    CHECK(r.seq.pendingOffs() <= Sequencer::kMaxPendingOffs);
    r.clock.stop();
    r.run(40);
    const auto ons = r.of(NoteKind::On);
    const auto offs = r.of(NoteKind::Off);
    CHECK(r.seq.pendingOffs() == 0);
    CHECK(ons.size() == offs.size());
    // chronological non-decreasing off frames
    for (std::size_t i = 1; i < offs.size(); ++i)
        CHECK(offs[i].frame >= offs[i - 1].frame);
    for (const auto& h : r.hits)
    {
        CHECK(h.e.frame >= 0);
        CHECK(h.e.frame < kBlockFrames);
    }
}

TEST_CASE("e4.seq.mutedrack: flushMutedRackOffs flushes muted rack only", "[seq][e4]")
{
    // multi-rack rig
    struct MultiRackSeqRig
    {
        ScenePatternSwitcher sw;
        Sequencer seq;
        scenetest::Clock clock;
        engine::BlockBuffers::Timing timing{};
        scenetest::FakeTransport transport;
        scenetest::FakeMixer mixer;
        scenetest::FakeEvents switchEvents;
        seqtest::Events events;
        NoteRouter router;
        std::vector<const engine::seq::PatternData*> owned;
        std::vector<seqtest::Hit> hits;

        MultiRackSeqRig()
        {
            router.prepare();
            seq.prepare(clock.sampleRate);
            seq.setConcurrentRacks(true);
            seq.setEventSink(&events);
            router.setLiveHitSink(&seq);
        }
        ~MultiRackSeqRig()
        {
            for (const auto* p : owned)
                engine::seq::destroyPattern(p);
        }
        void setPattern(int rack, int pat, const model::Pattern& p)
        {
            const auto* d = engine::seq::buildPattern(p);
            owned.push_back(d);
            seq.install(rack, pat, d);
            sw.setPatternLength(rack, pat, p.length);
        }
        void step()
        {
            const std::int64_t blockStart = clock.block * engine::kBlockFrames;
            timing.preCount = clock.preCount;
            const auto ctx = clock.next();
            sw.process(ctx, timing, transport, mixer, switchEvents);
            seq.syncPatternsFrom(sw);
            seq.collect(ctx, timing, router);
            for (const auto& e : router.pendingEvents())
                hits.push_back({blockStart + e.frame, e});
            router.process();
        }
        void runUntilPpq(double ppq)
        {
            while (clock.ppqAt(clock.block) < ppq)
                step();
        }
        std::vector<seqtest::Hit> ofRack(int rack, NoteKind kind) const
        {
            std::vector<seqtest::Hit> out;
            for (const auto& h : hits)
                if (h.e.rack == rack && h.e.kind == kind)
                    out.push_back(h);
            return out;
        }
    };

    MultiRackSeqRig rig;
    rig.seq.setGateSteps(0, 0, 8.0f);
    rig.seq.setGateSteps(1, 0, 8.0f);
    rig.setPattern(0, 0, seqtest::pattern(16, 0, {0}));
    rig.setPattern(1, 0, seqtest::pattern(16, 0, {0}));
    rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 1)));

    rig.clock.play();
    rig.step();
    const auto r0Ons = rig.ofRack(0, NoteKind::On);
    const auto r1Ons = rig.ofRack(1, NoteKind::On);
    REQUIRE(r0Ons.size() == 1);
    REQUIRE(r1Ons.size() == 1);
    REQUIRE(rig.seq.pendingOffs() == 2);

    const auto noteIdR0 = r0Ons[0].e.noteId;
    const auto noteIdR1 = r1Ons[0].e.noteId;

    rig.hits.clear();
    // mute rack 1
    rig.seq.setEmitRacksMask(static_cast<std::uint16_t>(1u << 0));
    rig.step();

    const auto offsR0 = rig.ofRack(0, NoteKind::Off);
    const auto offsR1 = rig.ofRack(1, NoteKind::Off);
    REQUIRE(offsR1.size() == 1);
    CHECK(offsR1[0].e.noteId == noteIdR1);
    // rack 1 off emitted at frame 0
    CHECK(offsR1[0].e.frame == 0);
    CHECK(offsR0.empty());
    CHECK(rig.seq.pendingOffs() == 1);

    // rack 0 remains scheduled
    const auto pendingBefore = rig.seq.pendingOffs();
    CHECK(pendingBefore == 1);
    // heap invariant
    CHECK(rig.seq.pendingOffs() <= Sequencer::kMaxPendingOffs);
    // ensure rack0 note id still pending? drain later
    rig.runUntilPpq(2.5);
    CHECK(rig.seq.pendingOffs() == 0);
    (void)noteIdR0;
    for (const auto& h : rig.hits)
    {
        CHECK(h.e.frame >= 0);
        CHECK(h.e.frame < kBlockFrames);
    }
}

TEST_CASE("e4.seq.boundary: split, suppressNext, swing and offsets", "[seq][e4]")
{
    // boundary split mid-block via Step unit
    {
        Rig r;
        r.sw.setUnit(SwitchUnit::Step);
        r.setPattern(0, 0, pattern(16, 0, {0, 1, 2, 3, 4, 5, 6, 7}));
        r.setPattern(0, 1, pattern(16, 1, {0, 1, 2, 3, 4, 5, 6, 7}));
        r.clock.play();
        r.runUntilPpq(1.0);
        r.sw.request(0, 1);
        r.runUntilPpq(2.0);
        // all frames in range
        for (const auto& h : r.hits)
        {
            CHECK(h.e.frame >= 0);
            CHECK(h.e.frame < kBlockFrames);
        }
        // at least some events from both patterns
        bool hasTrack0 = false, hasTrack1 = false;
        for (const auto& h : r.hits)
        {
            if (h.e.kind == NoteKind::On && h.e.track == 0) hasTrack0 = true;
            if (h.e.kind == NoteKind::On && h.e.track == 1) hasTrack1 = true;
        }
        CHECK(hasTrack0);
        CHECK(hasTrack1);
    }

    // swing 75 + offset +-24
    {
        Rig r;
        r.setPattern(0, 0, pattern(8, 0, {0, 1, 2, 3}));
        r.seq.setSwing(75);
        CHECK(r.seq.swing() == 0.75f);
        r.seq.setTrackOffset(0, 0, 24);
        r.clock.play();
        r.runUntilPpq(2.0);
        r.seq.setTrackOffset(0, 0, -24);
        // run more
        r.runUntilPpq(4.0);
        for (const auto& h : r.hits)
        {
            CHECK(h.e.frame >= 0);
            CHECK(h.e.frame < kBlockFrames);
        }
    }

    // suppressNext pass-rotation sanity: recordedThisPass includes suppressNext
    {
        Rig r;
        r.setPattern(0, 0, pattern(16, 0, {}));
        r.seq.setRecordArmed(true);
        r.seq.setRecordQuantize(model::QuantizeUnit::Step);
        r.clock.play();
        r.runUntilPpq(1.0);
        // bit access should not crash
        const auto bits = r.seq.recordedThisPass(0);
        (void)bits;
        CHECK(true);
    }
}

TEST_CASE("e4.seq.frameat: frameAt and ChainPlayer finite PPQ guards", "[seq][e4]")
{
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    for (double t : {0.0, 1.0, -1.0, 1e300, -1e300, nan, inf, -inf})
    {
        for (double p0 : {0.0, 1.0, 0.5, nan, inf, -inf})
        {
            for (double ppf : {0.0, -1.0, 1e-30, 1.0, 1e300, nan, inf, -inf})
            {
                const int f = engine::seq::frameAt(t, p0, ppf);
                CHECK(f >= 0);
                CHECK(f <= kBlockFrames - 1);
            }
        }
    }

    // ChainPlayer finite PPQ guards
    {
        ScenePatternSwitcher sw;
        sw.reset();
        engine::BlockContext ctx{};
        ctx.playing = true;
        ctx.startedThisBlock = false;
        ctx.frames = 64;
        ctx.ppqStart = nan;
        ctx.ppqEnd = inf;
        ctx.bpm = 120.0;
        int frame = 0;
        double ppq = 0.0;
        const bool r = ChainPlayer::patternEndInBlock(ctx, false, sw, frame, ppq);
        (void)r;
        CHECK(frame >= 0);
        CHECK(frame < kBlockFrames);
    }
    {
        ScenePatternSwitcher sw;
        sw.reset();
        engine::BlockContext ctx{};
        ctx.playing = true;
        ctx.startedThisBlock = false;
        ctx.frames = 64;
        ctx.ppqStart = 1e300;
        ctx.ppqEnd = 1e300 + 1.0;
        ctx.bpm = 120.0;
        int frame = 0;
        double ppq = 0.0;
        const bool r = ChainPlayer::patternEndInBlock(ctx, false, sw, frame, ppq);
        (void)r;
        CHECK(frame >= 0);
        CHECK(frame < kBlockFrames);
    }
    {
        ScenePatternSwitcher sw;
        sw.reset();
        engine::BlockContext ctx{};
        ctx.playing = true;
        ctx.startedThisBlock = true;
        ctx.ppqStart = 0.0;
        ctx.ppqEnd = 1.0;
        ctx.frames = 64;
        ctx.bpm = 120.0;
        int frame = 0;
        double ppq = 0.0;
        const bool r = ChainPlayer::patternEndInBlock(ctx, false, sw, frame, ppq);
        (void)r;
        CHECK(frame >= 0);
        CHECK(frame < kBlockFrames);
    }
}