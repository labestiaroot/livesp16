// Concurrent Multi-Rack Sequencer, NoteRouter 2D, ScenePatternSwitcher 3-Scope, PerfStage Ratchets,
// Arranger rackMask, Muted-Rack Zero-Cost Gate & Phase-Locked Resume (MR-02.1..02.3, MR-02.5, M-MR-01, M-MR-03).
#include "SeqRig.h"
#include "VoiceHarness.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mix/Mixer.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/ArrangementPlan.h"
#include "engine/seq/Arranger.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/PerfStage.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "engine/voice/GlobalVoicePool.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using engine::kBlockFrames;
using engine::notes::NoteEvent;
using engine::notes::NoteKind;
using engine::notes::NoteRouter;
using engine::notes::NoteSource;
using engine::notes::TrackField;
using engine::seq::Arranger;
using engine::seq::ArrangementPlan;
using engine::seq::PerfStage;
using engine::seq::ScenePatternSwitcher;
using engine::seq::Sequencer;
using engine::voice::GlobalVoicePool;
using voicetest::TestBuffer;
using voicetest::kRate;

namespace
{
struct CaptureSink final : engine::notes::TrackSinks
{
    std::vector<NoteEvent> pushed;
    void push(const NoteEvent& e) noexcept override { pushed.push_back(e); }
    void setType(int, engine::notes::TrackType) noexcept override {}
    void setInput(int, int) noexcept override {}
};

struct MultiRackSeqRig
{
    ScenePatternSwitcher sw;
    Sequencer seq;
    scenetest::Clock clock;
    engine::BlockBuffers::Timing timing {};
    scenetest::FakeTransport transport;
    scenetest::FakeMixer mixer;
    scenetest::FakeEvents switchEvents;
    seqtest::Events events;
    NoteRouter router;
    std::vector<const engine::seq::PatternData*> owned;
    std::vector<seqtest::Hit> hits;
    PerfStage* perf = nullptr;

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
    MultiRackSeqRig(const MultiRackSeqRig&) = delete;
    MultiRackSeqRig& operator= (const MultiRackSeqRig&) = delete;

    void setPattern(int rack, int pat, const model::Pattern& p)
    {
        const auto* d = engine::seq::buildPattern(p);
        owned.push_back(d);
        seq.install(rack, pat, d);
        sw.setPatternLength(rack, pat, p.length);
    }

    void step()
    {
        const std::int64_t blockStart = clock.block * kBlockFrames;
        timing.preCount = clock.preCount;
        const auto ctx = clock.next();
        sw.process(ctx, timing, transport, mixer, switchEvents);
        seq.syncPatternsFrom(sw);
        seq.collect(ctx, timing, router);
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

    std::vector<seqtest::Hit> ofRack(int rack, NoteKind kind = NoteKind::On) const
    {
        std::vector<seqtest::Hit> out;
        for (const auto& h : hits)
            if (h.e.rack == rack && h.e.kind == kind)
                out.push_back(h);
        return out;
    }
};

float peakAbs(const std::vector<float>& buf) noexcept
{
    float p = 0.0f;
    for (const float v : buf)
        p = std::max(p, std::fabs(v));
    return p;
}

std::vector<float> renderEngineBlocks(engine::Engine& engine, int blocks)
{
    std::vector<float> outL;
    outL.reserve(static_cast<std::size_t>(blocks * kBlockFrames));
    std::vector<float> scratchL(kBlockFrames, 0.0f);
    std::vector<float> scratchR(kBlockFrames, 0.0f);
    std::array<float*, engine::Engine::kOutputs> ptrs {};
    ptrs[0] = scratchL.data();
    ptrs[1] = scratchR.data();
    engine::AudioIO io;
    io.out = ptrs.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = kBlockFrames;

    base::rt::ScopedRealtimeThread rt;
    for (int b = 0; b < blocks; ++b)
    {
        engine.process(io);
        outL.insert(outL.end(), scratchL.begin(), scratchL.end());
    }
    return outL;
}
} // namespace

TEST_CASE("multirack_sequencer.concurrent: Rack M + Rack N emit simultaneously with sample-exact audio & LaunchMode::Exclusive",
          "[engine][multirack][sequencer][MR-02.1]")
{
    SECTION("Unit Sequencer concurrent emission across Racks 2, 9, 15 with swing, offsets, gates, and OOB rejection")
    {
        MultiRackSeqRig rig;
        rig.seq.setSwing(50);
        rig.seq.setGateSteps(2, 1, 1.0f);
        rig.seq.setGateSteps(9, 4, 2.0f);
        rig.seq.setTrackOffset(15, 0, -6);

        rig.setPattern(2, 0, seqtest::pattern(16, 1, {0, 1}, 110));
        rig.setPattern(9, 0, seqtest::pattern(16, 4, {0, 2}, 95));
        rig.setPattern(15, 0, seqtest::pattern(16, 0, {1}, 120));

        // Mask only Racks 2, 9, 15 active; OOB rack checks do not crash or leak into valid Racks.
        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 2) | (1u << 9) | (1u << 15)));
        rig.seq.setActivePattern(-1, 0, 1);
        rig.seq.setActivePattern(base::kRacks, 0, 1);
        CHECK(rig.seq.activePattern(-1, 0) == 0);
        CHECK(rig.seq.activePattern(base::kRacks, 0) == 0);

        NoteEvent oobLow {};
        oobLow.rack = static_cast<std::uint8_t>(base::kRacks);
        CHECK(rig.router.push(oobLow));
        CHECK(rig.router.pending() == 0);

        rig.clock.play();
        rig.runUntilPpq(1.0); // first 4 steps

        const auto r2Ons = rig.ofRack(2, NoteKind::On);
        const auto r9Ons = rig.ofRack(9, NoteKind::On);
        const auto r15Ons = rig.ofRack(15, NoteKind::On);
        REQUIRE(r2Ons.size() == 2);
        REQUIRE(r9Ons.size() == 2);
        REQUIRE(r15Ons.size() == 1);

        // Step 0 at PPQ 0, step 1 with 50% swing at 0.375 PPQ, step 2 at 0.5 PPQ, step 1 with -6/24 at 0.3125 PPQ.
        CHECK(r2Ons[0].frame == seqtest::frameOf(0.0));
        CHECK(r2Ons[1].frame == seqtest::frameOf(0.375));
        CHECK(r9Ons[0].frame == seqtest::frameOf(0.0));
        CHECK(r9Ons[1].frame == seqtest::frameOf(0.5));
        CHECK(r15Ons[0].frame == seqtest::frameOf(0.25 + (-6.0 / 24.0) * 0.25 + 0.125));

        // Paired Offs must stay distinct across Racks without noteId collisions.
        const auto r2Offs = rig.ofRack(2, NoteKind::Off);
        const auto r9Offs = rig.ofRack(9, NoteKind::Off);
        REQUIRE(r2Offs.size() >= 1);
        REQUIRE(r9Offs.size() >= 1);
        CHECK(r2Offs[0].e.noteId == r2Ons[0].e.noteId);
        CHECK(r9Offs[0].e.noteId == r9Ons[0].e.noteId);
        CHECK(r2Offs[0].e.noteId != r9Offs[0].e.noteId);
    }

    SECTION("End-to-end Engine: Concurrent Racks 2 and 9 render simultaneous audio with zero RT allocations")
    {
        TestBuffer buf2(voicetest::sine(4096, 220.0, kRate, 0.30f));
        TestBuffer buf9(voicetest::sine(4096, 440.0, kRate, 0.25f));

        auto proj = model::newProject();
        proj->settings.tempo = 120.0;
        for (int r = 0; r < base::kRacks; ++r)
        {
            proj->scenes[static_cast<std::size_t>(r)].bus.launchMode = model::LaunchMode::Layered;
            proj->scenes[static_cast<std::size_t>(r)].bus.mute = (r != 2 && r != 9);
        }
        proj->scenes[2].patterns[0].cells[1][0].trig = model::Trig::Full;
        proj->scenes[2].patterns[0].cells[1][0].velocity = 127;
        proj->scenes[9].patterns[0].cells[4][0].trig = model::Trig::Full;
        proj->scenes[9].patterns[0].cells[4][0].velocity = 127;

        auto engine = std::make_unique<engine::Engine>();
        engine->prepare(engine::EngineConfig {});
        engine::bridge::EngineBridge bridge(*engine);
        REQUIRE(bridge.installSample(2, 1, buf2.get()));
        REQUIRE(bridge.installSample(9, 4, buf9.get()));
        for (int r = 0; r < base::kRacks; ++r)
        {
            const auto img = engine::scene::buildSceneImage(*proj, r, engine->fx());
            REQUIRE(bridge.install(engine::bridge::InstallKind::Scene, r, 0,
                                   std::make_unique<engine::scene::SceneImage>(*img)));
            const auto* pat = engine::seq::buildPattern(proj->scenes[static_cast<std::size_t>(r)].patterns[0]);
            REQUIRE(bridge.installRaw(engine::bridge::InstallKind::Pattern, r, 0, pat, &engine::seq::destroyPattern));
        }

        REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));
        const auto audio = renderEngineBlocks(*engine, 16);

#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        CHECK(engine->emitRacksMask() == ((1u << 2) | (1u << 9)));
        CHECK(engine->voicePool().voicesForRack(2) >= 1);
        CHECK(engine->voicePool().voicesForRack(9) >= 1);
        CHECK(engine->voicePool().voicesForRack(0) == 0);
        CHECK((engine->buffers().activeScenesMask & ((1u << 2) | (1u << 9))) == ((1u << 2) | (1u << 9)));
        CHECK(peakAbs(audio) > 0.20f);

        // LaunchMode::Exclusive semantics (.prj single-rack parity): only Rack 5 unmuted.
        for (int r = 0; r < base::kRacks; ++r)
        {
            engine::mix::RackBusParams p;
            p.mute = (r != 5);
            REQUIRE(bridge.setRackBus(0, r, p));
        }
        renderEngineBlocks(*engine, 4);
        CHECK(engine->emitRacksMask() == (1u << 5));
        CHECK(engine->voicePool().voicesForRack(2) == 0);
        CHECK(engine->voicePool().voicesForRack(9) == 0);
    }
}

TEST_CASE("multirack_sequencer.choke: per-Rack Choke Group isolates (Rack 0, group 1) from (Rack 1, group 1)",
          "[engine][multirack][choke][MR-02.2][M-MR-01]")
{
    TestBuffer dc(std::vector<float>(8192, 0.5f));
    CaptureSink sink;
    NoteRouter router;
    router.prepare();
    router.attach(&sink, nullptr);

    GlobalVoicePool pool;
    pool.prepare(kRate, kBlockFrames);

    // Track 1 and Track 4 in Rack 0 share choke group 1; Track 2 in Rack 1 also uses choke group 1.
    router.setChoke(0, 1, 1);
    router.setChoke(0, 4, 1);
    router.setChoke(1, 2, 1);

    const int slotR0T4 = pool.trigger(0, 4, 1, dc.get(), voicetest::playback(0, engine::voice::kWholeSample, true),
                                      0.0f, 0, 1.0f, 0.9f);
    const int slotR1T2 = pool.trigger(1, 2, 1, dc.get(), voicetest::playback(0, engine::voice::kWholeSample, true),
                                      0.0f, 0, 1.0f, 0.9f);
    REQUIRE(slotR0T4 >= 0);
    REQUIRE(slotR1T2 >= 0);
    REQUIRE(pool.voicesForRack(0) == 1);
    REQUIRE(pool.voicesForRack(1) == 1);

    // Fire On on (Rack 0, Track 1) with choke group 1 via NoteRouter.
    NoteEvent hitR0T1 {};
    hitR0T1.rack = 0;
    hitR0T1.track = 1;
    hitR0T1.velocity = 100;
    hitR0T1.kind = NoteKind::On;
    hitR0T1.source = NoteSource::Sequencer;
    hitR0T1.frame = 8;
    REQUIRE(router.push(hitR0T1));
    router.process();

    bool chokedR0T4 = false;
    bool chokedR1T2 = false;
    for (const auto& ev : sink.pushed)
    {
        if (ev.kind == NoteKind::Choke && ev.rack == 0 && ev.track == 4)
        {
            chokedR0T4 = true;
            pool.releaseTrack(ev.rack, ev.track, ev.frame);
        }
        if (ev.kind == NoteKind::Choke && ev.rack == 1 && ev.track == 2)
        {
            chokedR1T2 = true;
            pool.releaseTrack(ev.rack, ev.track, ev.frame);
        }
    }
    CHECK(chokedR0T4);
    CHECK_FALSE(chokedR1T2);
    CHECK(pool.slotMeta(slotR0T4).inReleaseTail);
    CHECK_FALSE(pool.slotMeta(slotR1T2).inReleaseTail);

    // After 2 ms fade-out (4 blocks), Rack 0 Track 4 is released while Rack 1 Track 2 renders unchoked at full 0.5f.
    std::array<float, kBlockFrames> l {}, r {};
    for (int b = 0; b < 4; ++b)
    {
        l.fill(0.0f);
        r.fill(0.0f);
        static_cast<void>(pool.renderTrack(0, 4, l.data(), r.data()));
    }
    CHECK_FALSE(pool.slotMeta(slotR0T4).occupied);
    CHECK(pool.slotMeta(slotR1T2).occupied);

    l.fill(0.0f);
    r.fill(0.0f);
    REQUIRE(pool.renderTrack(1, 2, l.data(), r.data()));
    CHECK(l[32] == Catch::Approx(0.5f).margin(1e-6f));

    // TRK-020: muted track in (Rack 0, Track 1) must NOT choke (Rack 0, Track 4).
    sink.pushed.clear();
    router.setAudibleTracks(0, static_cast<std::uint16_t>(~(1u << 1)));
    REQUIRE(router.push(hitR0T1));
    router.process();
    for (const auto& ev : sink.pushed)
        CHECK_FALSE(ev.kind == NoteKind::Choke);
}

TEST_CASE("multirack_sequencer.zero_cost_gate: muted Rack emits 0 events, steals 0 voices, flushes PendingOffs, and resumes phase-locked",
          "[engine][multirack][gate][MR-02.3][M-MR-01][M-MR-03]")
{
    SECTION("Muted Rack 0 consumes 0 voices and causes 0 steals while Rack 1 saturates all 48 voices")
    {
        TestBuffer buf(voicetest::sine(8192, 220.0, kRate, 0.3f));

        auto proj = model::newProject();
        proj->settings.tempo = 120.0;
        for (int r = 0; r < base::kRacks; ++r)
        {
            proj->scenes[static_cast<std::size_t>(r)].bus.launchMode = model::LaunchMode::Layered;
            // Rack 0 muted (dense 16-track triggers), Rack 1 active, Racks 2..15 muted.
            proj->scenes[static_cast<std::size_t>(r)].bus.mute = (r != 1);
        }
        // Dense triggers on every step for every track of muted Rack 0.
        for (int t = 0; t < base::kTracks; ++t)
            for (int s = 0; s < 16; ++s)
                proj->scenes[0].patterns[0].cells[static_cast<std::size_t>(t)][static_cast<std::size_t>(s)].trig =
                    model::Trig::Full;

        auto engine = std::make_unique<engine::Engine>();
        engine->prepare(engine::EngineConfig {});
        engine::bridge::EngineBridge bridge(*engine);
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(bridge.installSample(0, t, buf.get()));
        for (int r = 0; r < base::kRacks; ++r)
        {
            const auto img = engine::scene::buildSceneImage(*proj, r, engine->fx());
            REQUIRE(bridge.install(engine::bridge::InstallKind::Scene, r, 0,
                                   std::make_unique<engine::scene::SceneImage>(*img)));
            const auto* pat = engine::seq::buildPattern(proj->scenes[static_cast<std::size_t>(r)].patterns[0]);
            REQUIRE(bridge.installRaw(engine::bridge::InstallKind::Pattern, r, 0, pat, &engine::seq::destroyPattern));
        }

        // Fill all 48 voices of GlobalVoicePool on active Rack 1.
        {
            base::rt::ScopedRealtimeThread rt;
            for (int i = 0; i < base::kGlobalVoices; ++i)
            {
                const int slot = engine->voicePool().trigger(
                    1, i % base::kTracks, 0, buf.get(), voicetest::playback(0, engine::voice::kWholeSample, true),
                    0.0f, 0, 1.0f, 0.9f);
                REQUIRE(slot == i);
            }
        }
        REQUIRE(engine->voicePool().voicesForRack(1) == base::kGlobalVoices);
        REQUIRE(engine->voicePool().voicesForRack(0) == 0);

        // Run 4 beats (at 120 BPM ~ 88200 frames = 1378 blocks; 16 blocks covers steps 0..1 fast).
        REQUIRE(bridge.transport(engine::TransportCmd::Play, 0.0));
        renderEngineBlocks(*engine, 400);

#if APP_RT_CHECKS
        CHECK(base::rt::violationCount() == 0);
#endif
        // Kills M-MR-01: muted Rack 0 NEVER consumes a slot or steals from active Rack 1.
        CHECK(engine->sequencer().eventsThisBlock() == 0);
        CHECK(engine->voicePool().voicesForRack(0) == 0);
        CHECK(engine->voicePool().voicesForRack(1) == base::kGlobalVoices);
        // Even direct allocateSlot/trigger on a gated Rack is refused cleanly.
        CHECK(engine->voicePool().allocateSlot(0, 0, 0, 1.0f, false) == -1);
    }

    SECTION("1->0 mute edge immediately flushes PendingOffs for muted Rack only")
    {
        MultiRackSeqRig rig;
        rig.seq.setGateSteps(0, 0, 8.0f);
        rig.seq.setGateSteps(3, 0, 8.0f);
        rig.setPattern(0, 0, seqtest::pattern(16, 0, {0}));
        rig.setPattern(3, 0, seqtest::pattern(16, 0, {0}));
        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 3)));

        rig.clock.play();
        rig.step(); // step 0 fires on both Rack 0 and Rack 3, queuing 2 PendingOffs
        REQUIRE(rig.ofRack(0, NoteKind::On).size() == 1);
        REQUIRE(rig.ofRack(3, NoteKind::On).size() == 1);
        REQUIRE(rig.seq.pendingOffs() == 2);

        const auto noteIdR0 = rig.ofRack(0, NoteKind::On)[0].e.noteId;
        const auto noteIdR3 = rig.ofRack(3, NoteKind::On)[0].e.noteId;

        // Mute edge 1 -> 0 on Rack 0 (keep Rack 3 unmuted).
        rig.hits.clear();
        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>(1u << 3));
        rig.step();

        const auto offsR0 = rig.ofRack(0, NoteKind::Off);
        const auto offsR3 = rig.ofRack(3, NoteKind::Off);
        REQUIRE(offsR0.size() == 1);
        CHECK(offsR0[0].e.noteId == noteIdR0);
        CHECK(offsR3.empty());
        CHECK(rig.seq.pendingOffs() == 1);

        // Advance until Rack 3's 8-step gate expires cleanly.
        rig.runUntilPpq(2.5);
        const auto laterOffsR3 = rig.ofRack(3, NoteKind::Off);
        REQUIRE(laterOffsR3.size() == 1);
        CHECK(laterOffsR3[0].e.noteId == noteIdR3);
        CHECK(rig.seq.pendingOffs() == 0);
    }

    SECTION("Phase-locked resume at PPQ 8.0 (step 32) without delayed avalanche of steps 0..31")
    {
        MultiRackSeqRig rig;
        // 64-step pattern on Rack 0: triggers at steps 0, 4, 8, ..., 32, 36.
        model::Pattern pat;
        pat.length = 64;
        for (int s = 0; s < 64; s += 4)
            pat.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
        rig.setPattern(0, 0, pat);

        // Rack 0 muted for PPQ [0.0, 8.0), active on Rack 1 so transport runs cleanly.
        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>(1u << 1));
        rig.clock.play();
        rig.runUntilPpq(7.9);
        CHECK(rig.ofRack(0, NoteKind::On).empty());

        // Unmute Rack 0 right before PPQ 8.0 (step 32).
        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 0) | (1u << 1)));
        rig.runUntilPpq(8.5); // covers step 32 (PPQ 8.0) only, before step 36 (PPQ 9.0)

        const auto r0Ons = rig.ofRack(0, NoteKind::On);
        REQUIRE(r0Ons.size() == 1); // no catch-up avalanche of steps 0..28
        CHECK(r0Ons[0].frame == seqtest::frameOf(8.0));
    }
}

TEST_CASE("multirack_sequencer.scopes_ratchets_arranger: 3-Scope launch, PerfStage ratchets per Rack & Arranger rackMask",
          "[engine][multirack][scopes][MR-02.5]")
{
    SECTION("3-Scope Pattern Launching (Global / Rack / Track) with Sequencer::syncPatternsFrom")
    {
        MultiRackSeqRig rig;
        for (int r = 0; r < base::kRacks; ++r)
        {
            rig.setPattern(r, 0, seqtest::pattern(16, 0, {0}));
            rig.setPattern(r, 1, seqtest::pattern(16, 0, {2}));
            rig.setPattern(r, 2, seqtest::pattern(16, 7, {1}));
        }

        rig.sw.setUnit(engine::seq::SwitchUnit::Off);

        // Track scope targets only (Rack 5, Track 7) -> pattern 2.
        rig.sw.requestForScope(model::PatternScope::Track, 5, 7, 2);
        rig.clock.play();
        rig.step();
        CHECK(rig.seq.activePattern(5, 7) == 2);
        CHECK(rig.seq.activePattern(5, 6) == 0);
        CHECK(rig.seq.activePattern(4, 7) == 0);

        // Rack/Scene scope targets all 16 tracks of Rack 3 -> pattern 1.
        rig.sw.requestForScope(model::PatternScope::Scene, 3, 0, 1);
        rig.step();
        for (int t = 0; t < base::kTracks; ++t)
            CHECK(rig.seq.activePattern(3, t) == 1);
        CHECK(rig.seq.activePattern(2, 0) == 0);
        CHECK(rig.seq.activePattern(5, 7) == 2);

        // Global scope targets every (rack, track) in [0..15][0..15] -> pattern 2.
        rig.sw.requestForScope(model::PatternScope::Global, 0, 0, 2);
        rig.step();
        for (int r = 0; r < base::kRacks; ++r)
            for (int t = 0; t < base::kTracks; ++t)
                CHECK(rig.seq.activePattern(r, t) == 2);

        rig.hits.clear();
        rig.runUntilPpq(0.5);
        const auto r5 = rig.ofRack(5, NoteKind::On);
        REQUIRE(!r5.empty());
        CHECK(r5[0].e.rack == 5);
        CHECK(r5[0].e.track == 7);
    }

    SECTION("PerfStage independent multi-rack ratchets & isolated Rack choke")
    {
        MultiRackSeqRig rig;
        PerfStage perf;
        perf.prepare(kRate);
        perf.setSequencer(&rig.seq);
        rig.perf = &perf;

        perf.setRetrig(1, 0, 4, 0); // Rack 1 Track 0: 4 repeats
        perf.setRetrig(6, 0, 3, 2); // Rack 6 Track 0: 3 repeats
        rig.router.setChoke(1, 0, 2);
        rig.router.setChoke(1, 3, 2);
        rig.router.setChoke(6, 3, 2);

        rig.setPattern(1, 0, seqtest::pattern(16, 0, {0}));
        rig.setPattern(6, 0, seqtest::pattern(16, 0, {0}));
        rig.seq.setEmitRacksMask(static_cast<std::uint16_t>((1u << 1) | (1u << 6)));

        rig.clock.play();
        rig.step(); // fires step 0 On for both Rack 1 and Rack 6, arming ratchets in both Racks

        // Choke group 2 in Rack 1 via Track 3 live hit: must cancel ONLY Rack 1 ratchets, leaving Rack 6 active!
        NoteEvent chokeR1 {};
        chokeR1.rack = 1;
        chokeR1.track = 3;
        chokeR1.velocity = 100;
        chokeR1.kind = NoteKind::On;
        chokeR1.source = NoteSource::Pad;
        chokeR1.frame = 0;
        REQUIRE(rig.router.push(chokeR1));

        rig.runUntilPpq(1.0);

        int r1Retrigs = 0;
        int r6Retrigs = 0;
        for (const auto& h : rig.hits)
        {
            if (h.e.source == NoteSource::Retrigger && h.e.kind == NoteKind::On)
            {
                if (h.e.rack == 1 && h.e.track == 0)
                    ++r1Retrigs;
                else if (h.e.rack == 6 && h.e.track == 0)
                    ++r6Retrigs;
            }
        }
        CHECK(r1Retrigs < 3);  // cancelled by Rack 1's choke group 2
        CHECK(r6Retrigs == 2); // 1 initial On + 2 Retrigger repeats unaffected by Rack 1 choke
    }

    SECTION("Arranger multi-rack rackMask progression and single-rack fallback")
    {
        auto proj = model::newProject();
        proj->settings.playArrangement = true;
        proj->scenes[0].patterns[0].length = 4;
        proj->scenes[4].patterns[0].length = 4;

        model::Section row0 {};
        row0.scene = 0;
        row0.pattern = 0;
        row0.repeats = 1;
        row0.rackMask = static_cast<std::uint16_t>((1u << 0) | (1u << 1) | (1u << 3));

        model::Section row1 {};
        row1.scene = 4;
        row1.pattern = 0;
        row1.repeats = 1;
        row1.rackMask = 0; // fallback (1u << 4)

        proj->arrangement.sections.push_back(row0);
        proj->arrangement.sections.push_back(row1);

        auto plan = std::make_unique<ArrangementPlan>();
        engine::seq::buildArrangementPlan(*proj, *plan);
        REQUIRE(plan->count == 2);
        CHECK(plan->rows[0].rackMask == row0.rackMask);
        CHECK(plan->rows[1].rackMask == (1u << 4));

        Arranger arr;
        ScenePatternSwitcher sw;
        scenetest::FakeTransport tr;
        scenetest::FakeMixer mx;
        scenetest::FakeEvents ev;
        scenetest::Clock clk;
        engine::BlockBuffers::Timing timing {};
        sw.setPatternLength(0, 0, 4);
        sw.setPatternLength(4, 0, 4);
        arr.setSongMode(true);
        arr.install(plan.get());

        // Stopped cue: row 0 rackMask active.
        auto ctx = clk.next();
        arr.process(ctx, timing, sw, tr, plan.get());
        sw.process(ctx, timing, tr, mx, ev);
        CHECK(arr.currentRackMask() == row0.rackMask);

        // Play across row 0 (4 steps = 1.0 PPQ) -> enters row 1 and switches rackMask fallback to (1u << 4).
        clk.play();
        for (int i = 0; i < 400 && arr.playing().row < 1; ++i)
        {
            ctx = clk.next();
            arr.process(ctx, timing, sw, tr, plan.get());
            sw.process(ctx, timing, tr, mx, ev);
        }
        CHECK(arr.playing().row == 1);
        CHECK(arr.currentRackMask() == (1u << 4));
    }
}
