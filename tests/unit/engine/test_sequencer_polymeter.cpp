// Forensic unit & integration tests for PR-B6A engine polymeter/polyrhythm, conditional trigs, step probability,
// splitmix32 seeding, concurrent 16x16 LFO -> seq.stepProb / seq.stepMute, recordOwn() 4-slot suppression ring,
// and MotionPlayer own-grid polymetric wrapping.
#include "SeqRig.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "model/LfoLaw.h"
#include "model/Pattern.h"
#include "model/Project.h"
#include "model/Scene.h"
#include "model/TrackLoop.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <utility>
#include <vector>

using engine::Engine;
using engine::EngineConfig;
using engine::EngineEvent;
using engine::kBlockFrames;
using engine::mod::buildMotion;
using engine::mod::destroyMotion;
using engine::mod::LfoParams;
using engine::mod::LfoStage;
using engine::mod::LfoTargetKind;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::MotionPlayer;
using engine::mod::MotionSet;
using engine::notes::LiveNote;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteRouter;
using engine::notes::NoteSource;
using engine::seq::PerfStage;
using engine::seq::ScenePatternSwitcher;
using engine::seq::Sequencer;
using engine::seq::splitmix32;
using engine::seq::stepProbHash;
using model::PhaseReset;
using model::StepCondition;
using model::TrackRate;
using params::ParamId;

namespace
{
constexpr double kRate = 44100.0;
constexpr int kVelStepBase = 10;

struct MotionDeleter
{
    void operator()(const MotionSet* s) const noexcept { destroyMotion(s); }
};
using MotionPtr = std::unique_ptr<const MotionSet, MotionDeleter>;

struct TimedSinkHit
{
    std::int64_t frame = 0;
    NoteEvent e{};
};

struct TimedCaptureSink final : engine::notes::TrackSinks
{
    std::int64_t blockStart = 0;
    std::vector<TimedSinkHit> pushed;
    void push(const NoteEvent& e) noexcept override { pushed.push_back({blockStart + e.frame, e}); }
    void setType(int, engine::notes::TrackType) noexcept override {}
    void setInput(int, int) noexcept override {}
};

struct PolymeterRig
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
    LfoStage* lfos = nullptr;
    ModMatrix* matrix = nullptr;
    PerfStage* perf = nullptr;
    TimedCaptureSink* timedSink = nullptr;
    std::vector<const engine::seq::PatternData*> owned;
    std::vector<seqtest::Hit> hits;

    explicit PolymeterRig(double bpm = 120.0)
    {
        clock.sampleRate = kRate;
        clock.bpm = bpm;
        router.prepare();
        seq.prepare(clock.sampleRate);
        seq.setConcurrentRacks(true);
        seq.setEventSink(&events);
        router.setLiveHitSink(&seq);
    }
    ~PolymeterRig()
    {
        for (const auto* p : owned)
            engine::seq::destroyPattern(p);
    }
    PolymeterRig(const PolymeterRig&) = delete;
    PolymeterRig& operator=(const PolymeterRig&) = delete;

    void setPattern(int rack, int pat, const model::Pattern& p)
    {
        const auto* d = engine::seq::buildPattern(p);
        owned.push_back(d);
        seq.install(rack, pat, d);
        sw.setPatternLength(rack, pat, p.length);
    }

    void step(const std::vector<LiveNote>& live = {})
    {
        const std::int64_t blockStart = clock.block * kBlockFrames;
        if (timedSink != nullptr)
            timedSink->blockStart = blockStart;
        timing.preCount = clock.preCount;
        const auto ctx = clock.next();
        sw.process(ctx, timing, transport, mixer, switchEvents);
        seq.syncPatternsFrom(sw);
        if (lfos != nullptr)
            lfos->prepareSeqModBlock(ctx, seq.emitRacksMask());
        seq.collect(ctx, timing, router);
        for (const auto& l : live)
            router.pushLive(l);
        if (perf != nullptr)
            perf->process(ctx, timing, router);
        for (const auto& e : router.pendingEvents())
            hits.push_back({blockStart + e.frame, e});
        router.process();
        if (perf != nullptr)
            perf->afterRouter(router);
    }

    void runUntilPpq(double ppq)
    {
        while (clock.ppqAt(clock.block) < ppq)
            step();
    }

    std::vector<seqtest::Hit> onsFor(int rack, int track, std::int64_t minFrame = 0,
                                     std::int64_t maxFrame = (1LL << 60)) const
    {
        std::vector<seqtest::Hit> out;
        for (const auto& h : hits)
            if (h.e.rack == rack && h.e.track == track && h.e.kind == NoteKind::On && h.frame >= minFrame &&
                h.frame < maxFrame)
                out.push_back(h);
        return out;
    }

    std::vector<seqtest::Hit> allFor(int rack, std::int64_t minFrame = 0, std::int64_t maxFrame = (1LL << 60)) const
    {
        std::vector<seqtest::Hit> out;
        for (const auto& h : hits)
            if (h.e.rack == rack && h.frame >= minFrame && h.frame < maxFrame)
                out.push_back(h);
        return out;
    }
};

void fillTrackStepsEncoded(model::Pattern& pat, int track, int count)
{
    const auto ti = static_cast<std::size_t>(track);
    for (int s = 0; s < count; ++s)
    {
        auto& cell = pat.cells[ti][static_cast<std::size_t>(s)];
        cell.trig = model::Trig::Full;
        cell.velocity = static_cast<std::uint8_t>(kVelStepBase + s);
    }
}

void renderEngineBlocks(Engine& eng, int blocks)
{
    std::vector<float> scratchL(static_cast<std::size_t>(kBlockFrames), 0.0f);
    std::vector<float> scratchR(static_cast<std::size_t>(kBlockFrames), 0.0f);
    std::array<float*, Engine::kOutputs> ptrs{};
    ptrs[0] = scratchL.data();
    ptrs[1] = scratchR.data();
    engine::AudioIO io;
    io.out = ptrs.data();
    io.numOut = Engine::kOutputs;
    io.frames = kBlockFrames;

    base::rt::ScopedRealtimeThread rt;
    for (int b = 0; b < blocks; ++b)
        eng.process(io);
}

struct ExpectedEvent
{
    std::int64_t frame = 0;
    int step = 0;
};

std::vector<ExpectedEvent> expectedOwnGrid(int len, TrackRate rate, PhaseReset reset, int patLen, int swingPct,
                                           double endPpq, double bpm)
{
    model::TrackLoops loops;
    loops.start[0] = 0;
    loops.length[0] = static_cast<std::uint8_t>(len);
    loops.rate[0] = rate;
    loops.reset = reset;
    const auto g = model::trackloop::makeGrid(loops, 0, patLen);
    const double swingPpq = g.isTriplet ? 0.0 : (static_cast<double>(swingPct) / 100.0) * g.stepPpq;
    std::vector<ExpectedEvent> out;
    for (int c = 0; static_cast<double>(c) * g.periodPpq < endPpq; ++c)
    {
        const double cycleStart = static_cast<double>(c) * g.periodPpq;
        for (int k = 0; k < g.pointsPerPeriod; ++k)
        {
            const int local = k % g.len;
            const double ppq = cycleStart + static_cast<double>(k) * g.stepPpq +
                               (((local & 1) != 0 && ! g.isTriplet) ? swingPpq : 0.0);
            if (ppq >= endPpq)
                break;
            out.push_back({seqtest::frameOf(ppq, bpm, kRate), g.start + local});
        }
    }
    return out;
}

LfoParams makeSquareSeqLfo(ParamId dest, int depth, int syncDivIndex = 4)
{
    LfoParams p;
    p.shape = model::LfoShape::Square;
    p.mode = model::LfoTriggerMode::Free;
    p.sync = true;
    p.syncTable = model::lfo::SyncTable::Steps;
    p.speed = model::lfo::syncDivisionKnob(syncDivIndex, model::lfo::SyncTable::Steps); // index 4 = 4.0 PPQ (1 bar)
    p.phase = 0;
    p.depth = 127;
    p.bypass = false;
    p.targets[0].kind = LfoTargetKind::Catalogue;
    p.targets[0].dest = dest;
    p.targets[0].depth = static_cast<std::int8_t>(depth);
    return p;
}

model::MotionLane makeMotionLane(const char* key, int pattern, std::initializer_list<model::MotionPoint> pts)
{
    model::MotionLane l;
    l.param = key;
    l.pattern = pattern;
    l.points = pts;
    return l;
}

engine::BlockContext playingAt(double ppq)
{
    engine::BlockContext c{};
    c.playing = true;
    c.ppqStart = ppq;
    c.ppqEnd = ppq + 0.01;
    c.frames = kBlockFrames;
    c.sampleRate = kRate;
    return c;
}
} // namespace

TEST_CASE("sequencer_polymeter.concurrent_rates_swing_and_origins: multi-rack parity, straight vs triplet swing, and "
          "focusedTrackOriginPpq",
          "[engine][sequencer][polymeter][PR-B6A]")
{
    SECTION("Simultaneous Racks 0 (7/16), 1 (1/8 & 1/4), 3 (1/8T+Bar1 & 1/16T), and 15 (5/32) with 50% swing")
    {
        constexpr double kBpm = 240.0;
        constexpr int kSwing = 50;
        constexpr double kEndPpq = 7.96; // safely includes 7.9375 (5/32) and excludes 8.0
        PolymeterRig rig(kBpm);
        rig.seq.setSwing(kSwing);

        // Rack 0 Track 0: 7/16 (Div16, Free)
        model::Pattern r0;
        r0.length = 16;
        r0.trackLoops.length[0] = 7;
        r0.trackLoops.rate[0] = TrackRate::Div16;
        r0.trackLoops.reset = PhaseReset::Free;
        fillTrackStepsEncoded(r0, 0, 7);
        rig.setPattern(0, 0, r0);

        // Rack 1: straight-rate swing parity check for Div8 and Div4
        model::Pattern r1;
        r1.length = 16;
        r1.trackLoops.length[0] = 4;
        r1.trackLoops.rate[0] = TrackRate::Div8;
        r1.trackLoops.length[1] = 4;
        r1.trackLoops.rate[1] = TrackRate::Div4;
        r1.trackLoops.reset = PhaseReset::Free;
        fillTrackStepsEncoded(r1, 0, 4);
        fillTrackStepsEncoded(r1, 1, 4);
        rig.setPattern(1, 0, r1);

        // Rack 3 Track 5: 1/8T (Div8T) length=5 + PhaseReset::Bar1 (truncates after 12 pts, resets to step 0)
        // Rack 3 Track 6: 1/16T (Div16T) length=6 + PhaseReset::Bar1 (exact 4 cycles/bar, zero swing on triplets)
        model::Pattern r3;
        r3.length = 16;
        r3.trackLoops.length[5] = 5;
        r3.trackLoops.rate[5] = TrackRate::Div8T;
        r3.trackLoops.length[6] = 6;
        r3.trackLoops.rate[6] = TrackRate::Div16T;
        r3.trackLoops.reset = PhaseReset::Bar1;
        fillTrackStepsEncoded(r3, 5, 5);
        fillTrackStepsEncoded(r3, 6, 6);
        rig.setPattern(3, 0, r3);

        // Rack 15 Track 15: 5/32 (Div32, Free)
        model::Pattern r15;
        r15.length = 16;
        r15.trackLoops.length[15] = 5;
        r15.trackLoops.rate[15] = TrackRate::Div32;
        r15.trackLoops.reset = PhaseReset::Free;
        fillTrackStepsEncoded(r15, 15, 5);
        rig.setPattern(15, 0, r15);

        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 1) | (1u << 3) | (1u << 15)));
        rig.clock.play(0.0);
        rig.runUntilPpq(kEndPpq);

        const auto checkTrack = [&](int rack, int track, int len, TrackRate rate, PhaseReset reset)
        {
            const auto expected = expectedOwnGrid(len, rate, reset, 16, kSwing, kEndPpq, kBpm);
            const auto actual = rig.onsFor(rack, track, 0, seqtest::frameOf(kEndPpq, kBpm, kRate));
            REQUIRE(actual.size() == expected.size());
            for (std::size_t i = 0; i < expected.size(); ++i)
            {
                INFO("rack=" << rack << " track=" << track << " idx=" << i);
                CHECK(actual[i].frame == expected[i].frame);
                CHECK(static_cast<int>(actual[i].e.velocity) == kVelStepBase + expected[i].step);
            }
        };

        checkTrack(0, 0, 7, TrackRate::Div16, PhaseReset::Free);
        checkTrack(1, 0, 4, TrackRate::Div8, PhaseReset::Free);
        checkTrack(1, 1, 4, TrackRate::Div4, PhaseReset::Free);
        checkTrack(3, 5, 5, TrackRate::Div8T, PhaseReset::Bar1);
        checkTrack(3, 6, 6, TrackRate::Div16T, PhaseReset::Bar1);
        checkTrack(15, 15, 5, TrackRate::Div32, PhaseReset::Free);

        // Explicit odd-step swing checks: straight rates delay odd steps by 50% of stepPpq; triplets stay exact.
        const auto r0Hits = rig.onsFor(0, 0);
        REQUIRE(r0Hits.size() >= 2);
        CHECK(r0Hits[1].frame == seqtest::frameOf(0.25 + 0.125, kBpm, kRate));
        const auto r15Hits = rig.onsFor(15, 15);
        REQUIRE(r15Hits.size() >= 2);
        CHECK(r15Hits[1].frame == seqtest::frameOf(0.125 + 0.0625, kBpm, kRate));
        const auto r1Div8 = rig.onsFor(1, 0);
        REQUIRE(r1Div8.size() >= 2);
        CHECK(r1Div8[1].frame == seqtest::frameOf(0.5 + 0.25, kBpm, kRate));
        const auto r1Div4 = rig.onsFor(1, 1);
        REQUIRE(r1Div4.size() >= 2);
        CHECK(r1Div4[1].frame == seqtest::frameOf(1.0 + 0.5, kBpm, kRate));
        const auto r3Div8T = rig.onsFor(3, 5);
        REQUIRE(r3Div8T.size() >= 13);
        CHECK(r3Div8T[1].frame == seqtest::frameOf(1.0 / 3.0, kBpm, kRate));
        // Actual emitted Bar1 phase reset: 12th point in bar 0 is k=11 (step 1); bar 1 starts at step 0, not step 2.
        CHECK(static_cast<int>(r3Div8T[11].e.velocity) == kVelStepBase + 1);
        CHECK(static_cast<int>(r3Div8T[12].e.velocity) == kVelStepBase + 0);
        CHECK(r3Div8T[12].frame == seqtest::frameOf(4.0, kBpm, kRate));
        const auto r3Div16T = rig.onsFor(3, 6);
        REQUIRE(r3Div16T.size() >= 2);
        CHECK(r3Div16T[1].frame == seqtest::frameOf(1.0 / 6.0, kBpm, kRate));
    }

    SECTION("trackOriginPpq and Engine UiFeed::focusedTrackOriginPpq track per-track loop origin across bar wrap")
    {
        auto proj = model::newProject();
        proj->settings.tempo = 240.0;
        for (int r = 0; r < base::kRacks; ++r)
        {
            proj->scenes[static_cast<std::size_t>(r)].bus.launchMode = model::LaunchMode::Layered;
            proj->scenes[static_cast<std::size_t>(r)].bus.mute = (r != 0 && r != 3);
        }
        proj->scenes[3].patterns[0].trackLoops.length[5] = 7;
        proj->scenes[3].patterns[1].trackLoops.length[5] = 7;

        auto eng = std::make_unique<Engine>();
        eng->prepare(EngineConfig{});
        engine::bridge::EngineBridge bridge(*eng);
        for (int r = 0; r < base::kRacks; ++r)
        {
            const auto img = engine::scene::buildSceneImage(*proj, r, eng->fx());
            REQUIRE(bridge.install(engine::bridge::InstallKind::Scene, r, 0,
                                   std::make_unique<engine::scene::SceneImage>(*img)));
            for (int p = 0; p < 2; ++p)
            {
                const auto* pd = engine::seq::buildPattern(
                    proj->scenes[static_cast<std::size_t>(r)].patterns[static_cast<std::size_t>(p)]);
                REQUIRE(
                    bridge.installRaw(engine::bridge::InstallKind::Pattern, r, p, pd, &engine::seq::destroyPattern));
            }
        }
        eng->switcher().setUnit(engine::seq::SwitchUnit::Off);
        eng->setFocusedRack(3);
        eng->router().setSelected(5);
        REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));

        renderEngineBlocks(*eng, 20);
        CHECK(eng->sequencer().trackOriginPpq(0, 0) == Catch::Approx(0.0).margin(1e-9));
        CHECK(eng->sequencer().trackOriginPpq(3, 5) == Catch::Approx(0.0).margin(1e-9));
        CHECK(eng->sequencer().rackOriginsPpq(3)[5] == Catch::Approx(0.0).margin(1e-9));
        CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(0.0).margin(1e-9));

        // Switch only (Rack 3, Track 5) to pattern 1 mid-bar so its own origin jumps while Rack 0 stays at 0.0.
        eng->switcher().requestForScope(model::PatternScope::Track, 3, 5, 1);
        renderEngineBlocks(*eng, 4);

        const double originR3T5 = eng->sequencer().trackOriginPpq(3, 5);
        CHECK(originR3T5 > 0.0);
        CHECK(eng->sequencer().rackOriginsPpq(3)[5] == Catch::Approx(originR3T5).margin(1e-9));
        CHECK(eng->sequencer().trackOriginPpq(0, 0) == Catch::Approx(0.0).margin(1e-9));
        CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(originR3T5).margin(1e-9));

        // Focusing (Rack 0, Track 0) switches UiFeed::focusedTrackOriginPpq to Rack 0's origin (0.0).
        eng->setFocusedRack(0);
        eng->router().setSelected(0);
        renderEngineBlocks(*eng, 1);
        CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(0.0).margin(1e-9));

        // Advance past global 16-step wrap (4.0 PPQ): patternStartPpq wraps to 4.0 while (3, 5) keeps originR3T5.
        for (int i = 0; i < 200 && eng->uiFeed().ppq < 4.2; ++i)
            renderEngineBlocks(*eng, 16);
        REQUIRE(eng->uiFeed().ppq >= 4.2);
        eng->setFocusedRack(3);
        eng->router().setSelected(5);
        renderEngineBlocks(*eng, 1);
        CHECK(eng->uiFeed().patternStartPpq == Catch::Approx(4.0).margin(1e-9));
        CHECK(eng->sequencer().trackOriginPpq(3, 5) == Catch::Approx(originR3T5).margin(1e-9));
        CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(originR3T5).margin(1e-9));
    }
}

TEST_CASE("sequencer_polymeter.muted_rack_zero_cost_and_reentry: muted Rack emits 0 hits across bars and re-enters "
          "phase-locked",
          "[engine][sequencer][polymeter][gate][PR-B6A]")
{
    constexpr double kBpm = 240.0;
    PolymeterRig rig(kBpm);

    model::Pattern r0;
    r0.length = 16;
    r0.trackLoops.length[0] = 7;
    r0.trackLoops.rate[0] = TrackRate::Div16;
    fillTrackStepsEncoded(r0, 0, 7);
    rig.setPattern(0, 0, r0);

    // Rack 2 Track 6: 5/16 (Free, period 1.25 PPQ) -> at PPQ 8.0, 8.0 / 1.25 = 6.4 => step 2 (NOT step 0!).
    model::Pattern r2;
    r2.length = 16;
    r2.trackLoops.length[6] = 5;
    r2.trackLoops.rate[6] = TrackRate::Div16;
    r2.trackLoops.reset = PhaseReset::Free;
    fillTrackStepsEncoded(r2, 6, 5);
    rig.setPattern(2, 0, r2);

    // Rack 3 Track 5: 1/8T (len 5, Bar1) -> muted across bars 0 and 1, re-enters at PPQ 8.0 on step 0.
    model::Pattern r3;
    r3.length = 16;
    r3.trackLoops.length[5] = 5;
    r3.trackLoops.rate[5] = TrackRate::Div8T;
    r3.trackLoops.reset = PhaseReset::Bar1;
    fillTrackStepsEncoded(r3, 5, 5);
    rig.setPattern(3, 0, r3);

    model::Pattern r15;
    r15.length = 16;
    r15.trackLoops.length[15] = 5;
    r15.trackLoops.rate[15] = TrackRate::Div32;
    fillTrackStepsEncoded(r15, 15, 5);
    rig.setPattern(15, 0, r15);

    // Bar 0 [0, 3.95): Racks 0, 2, 15 active; Rack 3 muted.
    rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 2) | (1u << 15)));
    rig.clock.play(0.0);
    rig.runUntilPpq(3.95);
    CHECK(rig.allFor(3).empty());
    CHECK_FALSE(rig.onsFor(2, 6).empty());

    // Mute both Rack 2 and Rack 3 across bar 1 [3.95, 7.90) while Racks 0 and 15 continue firing normally.
    const std::int64_t muteStartFrame = rig.clock.block * kBlockFrames;
    rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 15)));
    rig.runUntilPpq(7.90);
    const double unmutePpq = rig.clock.ppqAt(rig.clock.block);
    const std::int64_t unmuteFrame = rig.clock.block * kBlockFrames;
    REQUIRE(unmutePpq > 7.75);
    REQUIRE(unmutePpq < 7.98);

    CHECK(rig.allFor(3, 0, unmuteFrame).empty());
    CHECK(rig.allFor(2, muteStartFrame, unmuteFrame).empty());

    // Unmute Racks 2 and 3 right before PPQ 8.0 and run through PPQ 9.50.
    rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 2) | (1u << 3) | (1u << 15)));
    rig.runUntilPpq(9.50);

    // Unmuted Racks 0 and 15 must match the full uninterrupted timeline across [0, 9.50).
    const auto expR0 = expectedOwnGrid(7, TrackRate::Div16, PhaseReset::Free, 16, 0, 9.50, kBpm);
    const auto actR0 = rig.onsFor(0, 0, 0, seqtest::frameOf(9.50, kBpm, kRate));
    REQUIRE(actR0.size() == expR0.size());
    const auto expR15 = expectedOwnGrid(5, TrackRate::Div32, PhaseReset::Free, 16, 0, 9.50, kBpm);
    const auto actR15 = rig.onsFor(15, 15, 0, seqtest::frameOf(9.50, kBpm, kRate));
    REQUIRE(actR15.size() == expR15.size());

    // Rack 2 (5/16 Free): exact phase re-entry at PPQ 8.0 is step 2 (zero catch-up avalanche).
    const auto expR2All = expectedOwnGrid(5, TrackRate::Div16, PhaseReset::Free, 16, 0, 9.50, kBpm);
    std::vector<ExpectedEvent> expR2After;
    for (const auto& ev : expR2All)
        if (ev.frame >= unmuteFrame)
            expR2After.push_back(ev);
    const auto actR2After = rig.onsFor(2, 6, unmuteFrame, seqtest::frameOf(9.50, kBpm, kRate));
    REQUIRE(actR2After.size() == expR2After.size());
    REQUIRE(actR2After.size() >= 1);
    CHECK(actR2After[0].frame == seqtest::frameOf(8.0, kBpm, kRate));
    CHECK(static_cast<int>(actR2After[0].e.velocity) == kVelStepBase + 2);
    for (std::size_t i = 0; i < expR2After.size(); ++i)
    {
        CHECK(actR2After[i].frame == expR2After[i].frame);
        CHECK(static_cast<int>(actR2After[i].e.velocity) == kVelStepBase + expR2After[i].step);
    }

    // Rack 3 (1/8T Bar1): zero hits before unmute; exact re-entry at PPQ 8.0 on step 0.
    const auto expR3All = expectedOwnGrid(5, TrackRate::Div8T, PhaseReset::Bar1, 16, 0, 9.50, kBpm);
    std::vector<ExpectedEvent> expR3After;
    for (const auto& ev : expR3All)
        if (ev.frame >= unmuteFrame)
            expR3After.push_back(ev);
    const auto actR3After = rig.onsFor(3, 5, unmuteFrame, seqtest::frameOf(9.50, kBpm, kRate));
    REQUIRE(actR3After.size() == expR3After.size());
    REQUIRE(actR3After.size() >= 1);
    CHECK(actR3After[0].frame == seqtest::frameOf(8.0, kBpm, kRate));
    CHECK(static_cast<int>(actR3After[0].e.velocity) == kVelStepBase + 0);
    for (std::size_t i = 0; i < expR3After.size(); ++i)
    {
        CHECK(actR3After[i].frame == expR3After[i].frame);
        CHECK(static_cast<int>(actR3After[i].e.velocity) == kVelStepBase + expR3After[i].step);
    }
}

TEST_CASE("sequencer_polymeter.conditions_prob_and_prng: 1ST, !1ST, A:B, 0/50/100% probability, and splitmix32 "
          "determinism",
          "[engine][sequencer][polymeter][probability][PR-B6A]")
{
    SECTION("Conditional trigs First, NotFirst, R1of2, R2of3, R8of8 on global grid and own-grid Bar1 track")
    {
        constexpr double kBpm = 240.0;
        PolymeterRig rig(kBpm);

        model::Pattern p;
        p.length = 4; // 1.0 PPQ per pass
        for (int t = 0; t < 5; ++t)
        {
            p.cells[static_cast<std::size_t>(t)][0].trig = model::Trig::Full;
            p.cells[static_cast<std::size_t>(t)][0].velocity = 100;
        }
        p.stepExtras.trackCond[0] = StepCondition::First;
        p.stepExtras.trackCond[1] = StepCondition::NotFirst;
        p.stepExtras.trackCond[2] = StepCondition::R1of2;
        p.stepExtras.trackCond[3] = StepCondition::R2of3;
        p.stepExtras.trackCond[4] = StepCondition::R8of8;
        rig.setPattern(0, 0, p);

        // Own-grid Rack 1: 5-step Div8T + PhaseReset::Bar1 => step 0 fires at k=0,5,10 (3 passes per bar).
        model::Pattern own;
        own.length = 16;
        own.trackLoops.length[0] = 5;
        own.trackLoops.rate[0] = TrackRate::Div8T;
        own.trackLoops.reset = PhaseReset::Bar1;
        own.cells[0][0].trig = model::Trig::Full;
        own.cells[0][0].velocity = 100;
        own.stepExtras.setOverride(0, 0, 100, StepCondition::R2of3);
        rig.setPattern(1, 0, own);

        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 1)));
        rig.clock.play(0.0);
        rig.runUntilPpq(15.95); // passes 0..15 of Rack 0, bars 0..3 of Rack 1

        auto passesOf = [&](int track)
        {
            std::vector<int> out;
            for (const auto& h : rig.onsFor(0, track, 0, seqtest::frameOf(15.95, kBpm, kRate)))
            {
                const double ppq = static_cast<double>(h.frame) * (kBpm / (60.0 * kRate));
                out.push_back(static_cast<int>(std::llround(ppq)));
            }
            return out;
        };

        CHECK(passesOf(0) == std::vector<int>{0});
        CHECK(passesOf(1) == std::vector<int>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15});
        CHECK(passesOf(2) == std::vector<int>{0, 2, 4, 6, 8, 10, 12, 14});
        CHECK(passesOf(3) == std::vector<int>{1, 4, 7, 10, 13});
        CHECK(passesOf(4) == std::vector<int>{7, 15});

        // Rack 1 step 0 passIndex in bar 0: 0,1,2 -> fires at k=5 (5/3 PPQ); bar 1: 3,4,5 -> fires at 4+5/3 PPQ; etc.
        const auto r1Hits = rig.onsFor(1, 0, 0, seqtest::frameOf(15.95, kBpm, kRate));
        REQUIRE(r1Hits.size() == 4);
        for (int bar = 0; bar < 4; ++bar)
            CHECK(r1Hits[static_cast<std::size_t>(bar)].frame ==
                  seqtest::frameOf(static_cast<double>(bar) * 4.0 + 5.0 / 3.0, kBpm, kRate));
    }

    SECTION("Step probability 0%, 50%, 100% and splitmix32 deterministic vs live PLAY reseed")
    {
        constexpr double kBpm = 240.0;
        constexpr std::uint32_t kSeedA = 0xCAFEBABEu;
        constexpr std::uint32_t kSeedB = 0x87654321u;

        auto makeProbPattern = []
        {
            model::Pattern p;
            p.length = 64;
            for (int t = 0; t < 3; ++t)
                fillTrackStepsEncoded(p, t, 64);
            p.stepExtras.trackProb[0] = 0;
            p.stepExtras.trackProb[1] = 100;
            p.stepExtras.trackProb[2] = 50;
            return p;
        };

        auto runOnce = [&](std::uint32_t seed, bool deterministic)
        {
            PolymeterRig rig(kBpm);
            rig.setPattern(0, 0, makeProbPattern());
            rig.seq.setEmitRacksMask(1u);
            rig.seq.setRenderSeed(seed, deterministic);
            CHECK(rig.seq.renderSeed() == seed);
            CHECK(rig.seq.deterministicRender() == deterministic);
            rig.clock.play(0.0);
            rig.runUntilPpq(31.95); // 2 full 64-step passes = 128 steps per track
            return rig.hits;
        };

        const auto runA1 = runOnce(kSeedA, true);
        const auto runA2 = runOnce(kSeedA, true);
        const auto runB = runOnce(kSeedB, true);

        auto extract = [](const std::vector<seqtest::Hit>& hits, int track, std::int64_t startFrame, double durPpq)
        {
            std::vector<std::pair<std::int64_t, int>> out;
            const auto endFrame = startFrame + seqtest::frameOf(durPpq, kBpm, kRate);
            for (const auto& h : hits)
                if (h.e.rack == 0 && h.e.track == track && h.e.kind == NoteKind::On && h.frame >= startFrame &&
                    h.frame < endFrame)
                    out.emplace_back(h.frame - startFrame, static_cast<int>(h.e.velocity));
            return out;
        };

        const auto t0 = extract(runA1, 0, 0, 31.95);
        const auto t1 = extract(runA1, 1, 0, 31.95);
        const auto t2A1 = extract(runA1, 2, 0, 31.95);
        const auto t2A2 = extract(runA2, 2, 0, 31.95);
        const auto t2B = extract(runB, 2, 0, 31.95);

        CHECK(t0.empty());
        CHECK(t1.size() == 128);
        CHECK(t2A1.size() > 0);
        CHECK(t2A1.size() < 128);
        CHECK(t2A1 == t2A2); // bit-identical repeatability under deterministic render seed
        CHECK(t2A1 != t2B);  // different seeds diverge

        // Exact cross-check against splitmix32/stepProbHash SSOT contract.
        std::vector<std::pair<std::int64_t, int>> expectedT2;
        for (std::uint64_t pass = 0; pass < 2; ++pass)
            for (int s = 0; s < 64; ++s)
                if ((stepProbHash(kSeedA, pass, 0, 2, s, 0u) % 100u) < 50u)
                {
                    const double ppq = static_cast<double>(pass * 64 + static_cast<std::uint64_t>(s)) * 0.25;
                    expectedT2.emplace_back(seqtest::frameOf(ppq, kBpm, kRate), kVelStepBase + s);
                }
        CHECK(t2A1 == expectedT2);

        // Non-deterministic mode: equal-length separate PLAY restarts reseed via splitmix32.
        PolymeterRig liveRig(kBpm);
        liveRig.setPattern(0, 0, makeProbPattern());
        liveRig.seq.setEmitRacksMask(1u);
        liveRig.seq.setRenderSeed(kSeedA, false);
        REQUIRE_FALSE(liveRig.seq.deterministicRender());

        const std::int64_t startFrame1 = liveRig.clock.block * kBlockFrames;
        liveRig.clock.play(0.0);
        liveRig.runUntilPpq(15.95); // pass 0 (64 steps)
        const auto livePass1 = extract(liveRig.hits, 2, startFrame1, 15.95);
        CHECK(livePass1.size() > 0);
        CHECK(livePass1.size() < 64);

        liveRig.clock.stop();
        liveRig.step();
        liveRig.hits.clear();

        const std::int64_t startFrame2 = liveRig.clock.block * kBlockFrames;
        liveRig.clock.play(0.0);
        liveRig.runUntilPpq(15.95); // pass 0 (64 steps) after second PLAY edge
        const auto livePass2 = extract(liveRig.hits, 2, startFrame2, 15.95);
        CHECK(livePass2.size() > 0);
        CHECK(livePass2.size() < 64);
        CHECK(livePass1 != livePass2);
        CHECK(splitmix32(0x13579BDFu ^ 1u) != splitmix32(0x13579BDFu ^ 2u));
    }
}

TEST_CASE("sequencer_polymeter.lfo_seq_mod: concurrent 16x16 LFO -> seq.stepProb clamping and seq.stepMute "
          "suppression vs live pad passthrough",
          "[engine][sequencer][lfo][PR-B6A]")
{
    SECTION("seq.stepProb modulates Rack 0 and Rack 7 concurrently and clamps excursions to [0..100]")
    {
        constexpr double kBpm = 240.0;
        PolymeterRig rig(kBpm);
        LfoStage lfos;
        ModMatrix matrix;
        lfos.prepare(kRate);
        matrix.prepare();
        rig.lfos = &lfos;
        rig.matrix = &matrix;
        rig.seq.attachModulation(&lfos, &matrix);

        // Rack 0 Track 0: baseProb=20, two stacked +100% SeqStepProb slots -> +200% in [0,2) PPQ, -200% in [2,4) PPQ.
        model::Pattern r0;
        r0.length = 16;
        fillTrackStepsEncoded(r0, 0, 16);
        r0.stepExtras.trackProb[0] = 20;
        rig.setPattern(0, 0, r0);

        LfoParams p0 = makeSquareSeqLfo(ParamId::SeqStepProb, 100);
        p0.targets[1].kind = LfoTargetKind::Catalogue;
        p0.targets[1].dest = ParamId::SeqStepProb;
        p0.targets[1].depth = 100;
        lfos.setParams(0, 0, p0);

        // Rack 7 Track 2: baseProb=80, inverted -100% slot -> -100% in [0,2) PPQ, +100% in [2,4) PPQ.
        model::Pattern r7;
        r7.length = 16;
        fillTrackStepsEncoded(r7, 2, 16);
        r7.stepExtras.trackProb[2] = 80;
        rig.setPattern(7, 0, r7);

        LfoParams p7 = makeSquareSeqLfo(ParamId::SeqStepProb, -100);
        lfos.setParams(7, 2, p7);

        // Direct clamping check on out-of-range int8_t depth (>100 / <-100).
        LfoParams clampHi = makeSquareSeqLfo(ParamId::SeqStepProb, 120);
        LfoStage probe;
        probe.prepare(kRate);
        probe.setParams(2, 1, clampHi);
        engine::BlockContext startCtx{};
        startCtx.playing = true;
        startCtx.startedThisBlock = true;
        startCtx.bpm = kBpm;
        startCtx.sampleRate = kRate;
        startCtx.frames = kBlockFrames;
        startCtx.ppqStart = 0.0;
        startCtx.ppqEnd = 0.01;
        probe.prepareSeqModBlock(startCtx, static_cast<std::uint16_t>(1u << 2));
        float probDelta = 0.0f;
        bool stepMuted = false;
        probe.evalSeqMod(2, 1, probDelta, stepMuted);
        CHECK(probDelta == Catch::Approx(100.0f).margin(1e-5f));
        CHECK_FALSE(stepMuted);

        LfoParams clampLo = makeSquareSeqLfo(ParamId::SeqStepProb, -120);
        probe.setParams(2, 1, clampLo);
        probe.prepareSeqModBlock(startCtx, static_cast<std::uint16_t>(1u << 2));
        probe.evalSeqMod(2, 1, probDelta, stepMuted);
        CHECK(probDelta == Catch::Approx(-100.0f).margin(1e-5f));
        CHECK_FALSE(stepMuted);

        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 7)));
        rig.clock.play(0.0);
        rig.runUntilPpq(3.95);

        // LFO is evaluated once per 64-frame block at ppqStart (Lfo.h). At 240 BPM / 44.1 kHz,
        // step 8 at 2.0 PPQ (frame 22050) lands inside block 344 [22016, 22080) whose ppqStart < 2.0,
        // so it still sees the first half-cycle (+1.0) before block 345 flips to -1.0.
        const auto half = seqtest::frameOf(2.0, kBpm, kRate);
        const auto secondStart = seqtest::frameOf(2.25, kBpm, kRate);
        const auto end = seqtest::frameOf(3.95, kBpm, kRate);
        CHECK(rig.onsFor(0, 0, 0, half).size() == 8);           // steps 0..7: 20 + 200 clamped -> 100%
        CHECK(rig.onsFor(0, 0, half, secondStart).size() == 1); // step 8 in block 344 (ppqStart < 2.0): still +1.0
        CHECK(rig.onsFor(0, 0, secondStart, end).empty());      // steps 9..15: 20 - 200 clamped -> 0%
        CHECK(rig.onsFor(7, 2, 0, half).empty());               // steps 0..7: 80 - 100 clamped -> 0%
        CHECK(rig.onsFor(7, 2, half, secondStart).empty());     // step 8 in block 344 (ppqStart < 2.0): still +1.0
        CHECK(rig.onsFor(7, 2, secondStart, end).size() == 7);  // steps 9..15: 80 + 100 clamped -> 100%
    }

    SECTION("seq.stepMute suppresses scheduled steps, locks, and ratchets without blocking live pad passthrough")
    {
        constexpr double kBpm = 240.0;
        PolymeterRig rig(kBpm);
        LfoStage lfos;
        ModMatrix matrix;
        PerfStage perf;
        TimedCaptureSink sink;
        lfos.prepare(kRate);
        matrix.prepare();
        perf.prepare(kRate);
        perf.setSequencer(&rig.seq);
        rig.lfos = &lfos;
        rig.matrix = &matrix;
        rig.perf = &perf;
        rig.timedSink = &sink;
        rig.router.attach(&sink, nullptr);
        rig.seq.attachModulation(&lfos, &matrix);

        auto lockedPattern = [](int track)
        {
            model::Pattern p;
            p.length = 16;
            fillTrackStepsEncoded(p, track, 16);
            for (int s = 0; s < 16; ++s)
                p.setLock({static_cast<std::uint8_t>(s), static_cast<std::uint8_t>(track), model::LockSlot::Volume,
                           64.0, model::LockChange::Revert});
            return p;
        };

        // Rack 0 Track 1: muted in [0, 2.0), active in [2.0, 4.0).
        rig.setPattern(0, 0, lockedPattern(1));
        perf.setRetrig(0, 1, 4, 0);
        lfos.setParams(0, 1, makeSquareSeqLfo(ParamId::SeqStepMute, 100));

        // Rack 7 Track 3: active in [0, 2.0), muted in [2.0, 4.0).
        rig.setPattern(7, 0, lockedPattern(3));
        perf.setRetrig(7, 3, 4, 0);
        lfos.setParams(7, 3, makeSquareSeqLfo(ParamId::SeqStepMute, -100));

        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 7)));
        rig.clock.play(0.0);

        // First half [0, 1.95): Rack 0 Track 1 muted; inject a live pad hit on Rack 0 Track 1.
        rig.runUntilPpq(0.50);
        LiveNote padR0{};
        padR0.pad = 1;
        padR0.rack = 0;
        padR0.track = 1;
        padR0.velocity = 111;
        rig.step({padR0});
        rig.runUntilPpq(1.95);

        // Second half [1.95, 3.95): Rack 7 Track 3 muted; inject a live pad hit on Rack 7 Track 3.
        rig.runUntilPpq(2.50);
        LiveNote padR7{};
        padR7.pad = 3;
        padR7.rack = 7;
        padR7.track = 3;
        padR7.velocity = 112;
        rig.step({padR7});
        rig.runUntilPpq(3.95);

        const auto firstEnd = seqtest::frameOf(1.95, kBpm, kRate);
        const auto secondStart = seqtest::frameOf(2.25, kBpm, kRate); // skip tail of step 7's ratchet
        const auto secondEnd = seqtest::frameOf(3.95, kBpm, kRate);

        auto tally = [&](int rack, int track, std::int64_t lo, std::int64_t hi)
        {
            struct Counts
            {
                int seq = 0, locks = 0, retrig = 0, pad = 0;
            } c;
            for (const auto& h : sink.pushed)
            {
                if (h.e.rack != rack || h.e.track != track || h.frame < lo || h.frame >= hi)
                    continue;
                if (h.e.source == NoteSource::Sequencer)
                {
                    ++c.seq;
                    if (h.e.locks != nullptr)
                        ++c.locks;
                }
                else if (h.e.source == NoteSource::Retrigger)
                    ++c.retrig;
                else if (h.e.source == NoteSource::Pad && h.e.kind == NoteKind::On)
                    ++c.pad;
            }
            return c;
        };

        const auto r0Muted = tally(0, 1, 0, firstEnd);
        CHECK(r0Muted.seq == 0);
        CHECK(r0Muted.locks == 0);
        CHECK(r0Muted.retrig == 0);
        CHECK(r0Muted.pad == 1);

        const auto r7Active = tally(7, 3, 0, firstEnd);
        CHECK(r7Active.seq == 8);
        CHECK(r7Active.locks == 8);
        CHECK(r7Active.retrig > 0);

        const auto r0Active = tally(0, 1, secondStart, secondEnd);
        CHECK(r0Active.seq == 7); // steps 9..15 inside [2.25, 3.95)
        CHECK(r0Active.locks == 7);
        CHECK(r0Active.retrig > 0);

        const auto r7Muted = tally(7, 3, secondStart, secondEnd);
        CHECK(r7Muted.seq == 0);
        CHECK(r7Muted.locks == 0);
        CHECK(r7Muted.retrig == 0);
        CHECK(r7Muted.pad == 1);
    }
}

TEST_CASE("sequencer_polymeter.record_own_suppression_ring: 4-timestamp ring suppresses double triggers at 1/32 "
          "length 3 and evicts oldest on 5th hit",
          "[engine][sequencer][polymeter][record][PR-B6A]")
{
    constexpr double kBpm = 120.0;
    const double ppf = kBpm / (60.0 * kRate);

    auto makeOwn32Len3 = []
    {
        model::Pattern p;
        p.length = 16;
        p.trackLoops.start[0] = 0;
        p.trackLoops.length[0] = 3;
        p.trackLoops.rate[0] = TrackRate::Div32; // stepPpq = 0.125, periodPpq = 0.375
        p.trackLoops.reset = PhaseReset::Free;
        fillTrackStepsEncoded(p, 0, 3);
        return p;
    };

    SECTION("4 simultaneous early hits are all suppressed while 5th distinct grid point fires")
    {
        PolymeterRig rig(kBpm);
        rig.setPattern(0, 0, makeOwn32Len3());
        rig.seq.setEmitRacksMask(1u);
        rig.seq.setRecordArmed(true);
        rig.seq.setRecordQuantize(model::QuantizeUnit::Step);

        rig.clock.play(0.0);
        rig.step(); // block 0 emits step 0 at PPQ 0.0

        const double p0 = rig.clock.ppqAt(rig.clock.block);
        auto earlyHit = [&](double targetGridPpq, std::uint8_t vel)
        {
            const double hitPpq = targetGridPpq - 0.025; // strictly inside forward-quantize window of targetGridPpq
            LiveNote n{};
            n.pad = 0;
            n.rack = 0;
            n.track = 0;
            n.velocity = vel;
            n.recordFrames = static_cast<std::int32_t>(std::llround((hitPpq - p0) / ppf));
            return n;
        };

        rig.step({
            earlyHit(0.125, 101), // k=1, cycle 0 -> step 1
            earlyHit(0.250, 102), // k=2, cycle 0 -> step 2
            earlyHit(0.375, 103), // k=0, cycle 1 -> step 0
            earlyHit(0.500, 104), // k=1, cycle 1 -> step 1
        });
        rig.runUntilPpq(0.70);

        const auto recorded = rig.events.of(EngineEvent::Kind::RecordedHit);
        REQUIRE(recorded.size() == 4);
        CHECK(recorded[0].step == 1);
        CHECK(recorded[1].step == 2);
        CHECK(recorded[2].step == 0);
        CHECK(recorded[3].step == 1);

        // Sequencer must suppress 0.125, 0.250, 0.375, 0.500 and still emit 0.0 (block 0) and 0.625 (distinct 5th).
        std::vector<std::int64_t> seqFrames;
        for (const auto& h : rig.onsFor(0, 0, 0, seqtest::frameOf(0.70, kBpm, kRate)))
            if (h.e.source == NoteSource::Sequencer)
                seqFrames.push_back(h.frame);
        REQUIRE(seqFrames.size() == 2);
        CHECK(seqFrames[0] == seqtest::frameOf(0.0, kBpm, kRate));
        CHECK(seqFrames[1] == seqtest::frameOf(0.625, kBpm, kRate));
    }

    SECTION("5th early hit wraps the 4-slot ring, evicting the oldest (0.125) while keeping the newest 4 suppressed")
    {
        PolymeterRig rig(kBpm);
        rig.setPattern(0, 0, makeOwn32Len3());
        rig.seq.setEmitRacksMask(1u);
        rig.seq.setRecordArmed(true);
        rig.seq.setRecordQuantize(model::QuantizeUnit::Step);

        rig.clock.play(0.0);
        rig.step();

        const double p0 = rig.clock.ppqAt(rig.clock.block);
        auto earlyHit = [&](double targetGridPpq)
        {
            const double hitPpq = targetGridPpq - 0.025;
            LiveNote n{};
            n.pad = 0;
            n.rack = 0;
            n.track = 0;
            n.velocity = 110;
            n.recordFrames = static_cast<std::int32_t>(std::llround((hitPpq - p0) / ppf));
            return n;
        };

        rig.step({
            earlyHit(0.125),
            earlyHit(0.250),
            earlyHit(0.375),
            earlyHit(0.500),
            earlyHit(0.625),
        });
        rig.runUntilPpq(0.80); // covers through 0.750 (cycle 2, step 0)

        std::vector<std::int64_t> seqFrames;
        for (const auto& h : rig.onsFor(0, 0, 0, seqtest::frameOf(0.80, kBpm, kRate)))
            if (h.e.source == NoteSource::Sequencer)
                seqFrames.push_back(h.frame);
        // Expected: 0.0 (initial), 0.125 (evicted from 4-slot ring), and 0.750 (unrecorded next cycle).
        REQUIRE(seqFrames.size() == 3);
        CHECK(seqFrames[0] == seqtest::frameOf(0.0, kBpm, kRate));
        CHECK(seqFrames[1] == seqtest::frameOf(0.125, kBpm, kRate));
        CHECK(seqFrames[2] == seqtest::frameOf(0.750, kBpm, kRate));
    }

    SECTION("Late hit (after grid line) records without suppressing subsequent cycle")
    {
        PolymeterRig rig(kBpm);
        rig.setPattern(0, 0, makeOwn32Len3());
        rig.seq.setEmitRacksMask(1u);
        rig.seq.setRecordArmed(true);
        rig.seq.setRecordQuantize(model::QuantizeUnit::Step);

        rig.clock.play(0.0);
        rig.runUntilPpq(0.15); // step 1 at 0.125 already fired
        LiveNote late{};
        late.pad = 0;
        late.rack = 0;
        late.track = 0;
        late.velocity = 120;
        rig.step({late});
        rig.runUntilPpq(0.55);

        const auto recorded = rig.events.of(EngineEvent::Kind::RecordedHit);
        REQUIRE(recorded.size() == 1);
        CHECK(recorded[0].step == 1);
        CHECK(recorded[0].value == 120);

        bool cycle1Step1Fired = false;
        for (const auto& h : rig.onsFor(0, 0))
            if (h.e.source == NoteSource::Sequencer && std::llabs(h.frame - seqtest::frameOf(0.500, kBpm, kRate)) <= 1)
                cycle1Step1Fired = true;
        CHECK(cycle1Step1Fired);
    }
}

TEST_CASE("sequencer_polymeter.motion_player_own_grid: MotionPlayer wraps own-grid lanes independently of global "
          "pattern length",
          "[engine][motion][polymeter][PR-B6A]")
{
    auto scene = std::make_unique<model::Scene>();

    // Pattern 0 (Free): Track 0 global 16-step Div16 (period 4.0); Track 2 own-grid start=2 len=5 Div8 (period 2.5).
    scene->patterns[0].length = 16;
    scene->patterns[0].trackLoops.reset = PhaseReset::Free;
    scene->patterns[0].trackLoops.start[2] = 2;
    scene->patterns[0].trackLoops.length[2] = 5;
    scene->patterns[0].trackLoops.rate[2] = TrackRate::Div8;
    scene->tracks[0].motion.push_back(makeMotionLane("track.volume", 0, {{0.0, 0.0, {}}, {16.0, 127.0, {}}}));
    scene->tracks[2].motion.push_back(makeMotionLane("track.volume", 0, {{2.0, 0.0, {}}, {7.0, 127.0, {}}}));

    // Pattern 1 (Bar1 reset): Track 4 own-grid start=0 len=5 Div8 (period 4.0, 8 pts -> resets to 0 at bar boundary).
    scene->patterns[1].length = 16;
    scene->patterns[1].trackLoops.reset = PhaseReset::Bar1;
    scene->patterns[1].trackLoops.start[4] = 0;
    scene->patterns[1].trackLoops.length[4] = 5;
    scene->patterns[1].trackLoops.rate[4] = TrackRate::Div8;
    scene->tracks[4].motion.push_back(makeMotionLane("track.volume", 1, {{0.0, 0.0, {}}, {5.0, 127.0, {}}}));

    MotionPtr set0{buildMotion(*scene, 0)};
    MotionPtr set1{buildMotion(*scene, 1)};
    REQUIRE(set0 != nullptr);
    REQUIRE(set1 != nullptr);
    CHECK(set0->ownGridMask == static_cast<std::uint16_t>(1u << 2));
    CHECK(((set1->ownGridMask >> 4) & 1u) != 0);

    ModMatrix matrix;
    matrix.prepare();
    MotionPlayer player;
    player.install(0, 0, set0.get());
    player.install(0, 1, set1.get());

    engine::BlockBuffers::Timing timing{};
    timing.scene = 0;
    timing.pattern = 0;
    timing.patternStartPpq = 0.0;

    std::array<double, base::kTracks> rackOrigins{};
    rackOrigins[2] = 0.5; // Track 2 loop origin shifted +0.5 PPQ relative to global pattern start

    {
        base::rt::ScopedRealtimeThread rt;
        player.process(playingAt(0.5), timing, matrix, rackOrigins.data());
    }
    CHECK(player.playheadSteps() == Catch::Approx(2.0).margin(1e-6));
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(2.0 / 16.0).margin(1e-5));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.0).margin(1e-5));

    // PPQ 1.75: global = 7.0 steps; Track 2 rel = 1.25 PPQ = 2.5 Div8 steps -> laneStep 4.5 => 0.5 normalized.
    player.process(playingAt(1.75), timing, matrix, rackOrigins.data());
    CHECK(player.playheadSteps() == Catch::Approx(7.0).margin(1e-6));
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(7.0 / 16.0).margin(1e-5));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.5).margin(1e-5));

    // PPQ 3.0: global = 12.0 steps; Track 2 rel = 2.5 PPQ = 1 full cycle => wraps back to laneStep 2.0 (0.0).
    player.process(playingAt(3.0), timing, matrix, rackOrigins.data());
    CHECK(player.playheadSteps() == Catch::Approx(12.0).margin(1e-6));
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(12.0 / 16.0).margin(1e-5));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.0).margin(1e-5));

    // PPQ 4.0: global wraps to 0.0; Track 2 rel = 3.5 PPQ => 1.0 PPQ into cycle 1 => laneStep 4.0 (0.4).
    player.process(playingAt(4.0), timing, matrix, rackOrigins.data());
    CHECK(player.playheadSteps() == Catch::Approx(0.0).margin(1e-6));
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.0).margin(1e-5));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(2.0 / 5.0).margin(1e-5));

    // Null trackOriginsPpq falls back to timing.patternStartPpq (0.0): global = 10.0 steps, Track 2 cycle 1 start.
    player.process(playingAt(2.5), timing, matrix, nullptr);
    CHECK(matrix.contribution(0, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(10.0 / 16.0).margin(1e-5));
    CHECK(matrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.0).margin(1e-5));

    // Pattern 1 (Bar1 reset): Track 4 wraps modulo 5 within bar (PPQ 3.0 -> step 6 % 5 = 1 => 0.2) and resets at 4.0.
    timing.pattern = 1;
    player.process(playingAt(3.0), timing, matrix, nullptr);
    CHECK(matrix.contribution(4, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(1.0 / 5.0).margin(1e-5));
    player.process(playingAt(4.0), timing, matrix, nullptr);
    CHECK(matrix.contribution(4, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.0).margin(1e-5));
}
