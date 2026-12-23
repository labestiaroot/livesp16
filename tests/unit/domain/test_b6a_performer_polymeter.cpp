// PR-B6A Pass 2 Forensic Domain QA (app::domain — tests_domain):
//   - All 7 undoable Performer polymeter / conditional / probability mutators cross-rack (0, 3, 7, 15):
//     setTrackLoop, setTrackRate, setPhaseReset, setStepCondition, setTrackCondition, setStepProbability,
//     setTrackProbability — verifying model state, EngineSync propagation (Structure::Pattern sets motions |= sceneBit
//     so MotionPlayer grids rebuild; Structure::Cells rebuilds PatternData only), exact undo()/redo(), and cross-rack
//     isolation.
//   - No-op suppression (defaults, repeated values, clamped-to-same values, override pruning).
//   - Coalescing matching Commands.cpp SSOT (SetTrackLoops::absorbs & SetStepExtras::absorbs key on (scene_, pattern_)
//     within UndoStack::kCoalesceWindowMs; distinct racks/patterns, expired windows, and interleaved kinds do NOT
//     coalesce).
//   - Adversarial / out-of-range inputs (rejected steps/enums, clamped start/length/prob, wrapped Performer indices,
//     clamped/sanitized direct SetTrackLoops/SetStepExtras commands).
//   - OfflineRender deterministic seed (0x53503136u): bit-identical stereo PCM across two runs on a 50% probability
//     pattern with non-trivial gating, contrasted against 0% and 100%.
#include "domain/EngineSync.h"
#include "domain/Performer.h"
#include "domain/Render.h"

#include "base/rt/RealtimeContract.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/seq/PatternData.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

using domain::Performer;
using engine::Engine;

namespace
{
void runBlocks(Engine& e, int blocks)
{
    std::vector<float> l(engine::kBlockFrames), r(engine::kBlockFrames);
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, Engine::kOutputs> out{};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<const float*, 2> in{l.data(), r.data()};
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        e.process(io);
    }
}

struct Rig
{
    std::unique_ptr<Engine> engine = []
    {
        auto e = std::make_unique<Engine>();
        e->prepare(engine::EngineConfig{});
        return e;
    }();
    engine::bridge::EngineBridge bridge{*engine};
    domain::EngineSync sync{bridge, engine->fx()};
    edit::CommandBus bus;
    Performer perf{bus, &bridge};
    double nowMs = 1000.0;

    Rig()
    {
        bus.setClock([this] { return nowMs; });
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { sync.apply(c, p); });
    }

    void advancePastCoalesce() { nowMs += edit::UndoStack::kCoalesceWindowMs + 100.0; }

    void settle(int blocks = 4)
    {
        runBlocks(*engine, blocks);
        bridge.collect();
    }

    void installAndSettle(std::unique_ptr<model::Project> p)
    {
        bus.replaceProject(std::move(p));
        for (int k = 0; k < 20 && bridge.applied() < sync.stats().params + sync.stats().scenes; ++k)
            settle();
        settle(8);
    }
};

struct RackCase
{
    int rack = 0;
    int pattern = 0;
    int track = 0;
    int step = 0;
    int otherStep = 1;
    int patLen = 16;
    int start = 0;
    int length = 8;
    model::TrackRate rate = model::TrackRate::Div16;
    model::PhaseReset reset = model::PhaseReset::Free;
    std::uint8_t trackProb = 100;
    model::StepCondition trackCond = model::StepCondition::Always;
    std::uint8_t stepProb = 100;
    model::StepCondition stepCond = model::StepCondition::Always;
};

struct Burst
{
    explicit Burst(std::int64_t frames)
    {
        buffer = dsp::allocateSampleBuffer(frames, 1, 44100.0);
        float* c = dsp::writableChannel(buffer, 0);
        for (std::int64_t i = 0; i < frames; ++i)
            c[i] = 0.5f;
    }
    ~Burst() { dsp::freeSampleBuffer(buffer); }
    Burst(const Burst&) = delete;
    Burst& operator=(const Burst&) = delete;
    dsp::SampleBuffer* buffer = nullptr;
};

domain::render::Rendered runOffline(const model::Project& p, const domain::render::Job& job, const Burst& b)
{
    domain::render::OfflineRender r(p, job, [&](int s, int t) { return s == 0 && t == 0 ? b.buffer : nullptr; });
    int guard = 0;
    while (r.step(256) && ++guard < 100000)
    {
    }
    REQUIRE(r.done());
    return r.take();
}

float windowPeak(const std::vector<float>& v, std::size_t from, std::size_t to)
{
    float m = 0.0f;
    const std::size_t hi = std::min(to, v.size());
    for (std::size_t i = from; i < hi; ++i)
        m = std::max(m, std::fabs(v[i]));
    return m;
}
} // namespace

TEST_CASE("b6a domain: 7 Performer mutators cross-rack sync PatternData/MotionPlayer with undo/redo",
          "[domain][performer][b6a]")
{
    const std::array<RackCase, 4> cases{{
        {0, 0, 0, 0, 1, 16, 2, 6, model::TrackRate::Div32, model::PhaseReset::Pattern, 75, model::StepCondition::R1of2,
         33, model::StepCondition::First},
        {3, 2, 4, 7, 2, 16, 4, 5, model::TrackRate::Div16T, model::PhaseReset::Bar1, 50, model::StepCondition::R2of3,
         80, model::StepCondition::R3of4},
        {7, 5, 9, 15, 3, 16, 1, 7, model::TrackRate::Div8T, model::PhaseReset::Bars4, 25,
         model::StepCondition::NotFirst, 10, model::StepCondition::R5of7},
        {15, 15, 15, 63, 4, 64, 16, 32, model::TrackRate::Div4, model::PhaseReset::Bars16, 0,
         model::StepCondition::R4of4, 65, model::StepCondition::R8of8},
    }};

    Rig r;
    auto proj = model::newProject();
    // Install a playable motion lane on every tested (rack, pattern, track) so buildMotion() returns non-null.
    for (const auto& c : cases)
    {
        auto& sc = proj->scenes[static_cast<std::size_t>(c.rack)];
        sc.patterns[static_cast<std::size_t>(c.pattern)].length = c.patLen;
        sc.tracks[static_cast<std::size_t>(c.track)].motion.push_back(
            model::MotionLane{"track.volume", c.pattern, {{0.0, 100.0}, {4.0, 40.0}}, {}});
    }
    r.installAndSettle(std::move(proj));
    REQUIRE(r.sync.stats().failed == 0);

    for (const auto& c : cases)
    {
        const auto ti = static_cast<std::size_t>(c.track);
        const auto si = static_cast<std::size_t>(c.step);
        const auto osi = static_cast<std::size_t>(c.otherStep);
        const auto trackBit = static_cast<std::uint16_t>(1u << c.track);
        const auto baseDepth = r.bus.history().undoDepth();

        // Sanity: MotionSet is installed before editing trackLoops.
        const auto* motionBefore = r.engine->motion().installed(c.rack, c.pattern);
        REQUIRE(motionBefore != nullptr);
        CHECK((motionBefore->ownGridMask & trackBit) == 0u);

        // 1. setTrackLoop -> Structure::Pattern (rebuilds SceneImage, PatternData, and MotionSet grids).
        r.advancePastCoalesce();
        auto st = r.sync.stats();
        REQUIRE(r.perf.setTrackLoop(c.rack, c.pattern, c.track, c.start, c.length));
        CHECK(r.sync.stats().scenes == st.scenes + 1);
        CHECK(r.sync.stats().patterns == st.patterns + 1);
        CHECK(r.sync.stats().motions == st.motions + static_cast<std::uint64_t>(base::kPatterns));
        r.settle();
        const auto loops1 = r.perf.trackLoops(c.rack, c.pattern);
        CHECK(loops1.start[ti] == c.start);
        CHECK(loops1.length[ti] == c.length);
        const auto* pd1 = r.engine->sequencer().installed(c.rack, c.pattern);
        const auto* mp1 = r.engine->motion().installed(c.rack, c.pattern);
        REQUIRE(pd1 != nullptr);
        REQUIRE(mp1 != nullptr);
        CHECK((pd1->ownGridMask & trackBit) != 0u);
        CHECK((mp1->ownGridMask & trackBit) != 0u);
        CHECK(pd1->grids[ti].start == c.start);
        CHECK(pd1->grids[ti].len == c.length);
        CHECK(mp1->grids[ti].start == c.start);
        CHECK(mp1->grids[ti].len == c.length);

        // 2. setTrackRate -> Structure::Pattern (updates stepPpq/isTriplet in PatternData & MotionPlayer).
        r.advancePastCoalesce();
        st = r.sync.stats();
        REQUIRE(r.perf.setTrackRate(c.rack, c.pattern, c.track, c.rate));
        CHECK(r.sync.stats().motions == st.motions + static_cast<std::uint64_t>(base::kPatterns));
        r.settle();
        CHECK(r.perf.trackLoops(c.rack, c.pattern).rate[ti] == c.rate);
        const auto* pd2 = r.engine->sequencer().installed(c.rack, c.pattern);
        const auto* mp2 = r.engine->motion().installed(c.rack, c.pattern);
        REQUIRE(pd2 != nullptr);
        REQUIRE(mp2 != nullptr);
        CHECK(pd2->grids[ti].stepPpq == Catch::Approx(model::trackloop::stepPpq(c.rate)));
        CHECK(pd2->grids[ti].isTriplet == model::trackloop::isTriplet(c.rate));
        CHECK(mp2->grids[ti].stepPpq == Catch::Approx(model::trackloop::stepPpq(c.rate)));
        CHECK(mp2->grids[ti].isTriplet == model::trackloop::isTriplet(c.rate));

        // 3. setPhaseReset -> Structure::Pattern (updates periodPpq in PatternData & MotionPlayer).
        r.advancePastCoalesce();
        st = r.sync.stats();
        REQUIRE(r.perf.setPhaseReset(c.rack, c.pattern, c.reset));
        CHECK(r.sync.stats().motions == st.motions + static_cast<std::uint64_t>(base::kPatterns));
        r.settle();
        CHECK(r.perf.trackLoops(c.rack, c.pattern).reset == c.reset);
        const double expectedPeriod = model::trackloop::resetPeriodPpq(c.reset, c.patLen);
        const auto* pd3 = r.engine->sequencer().installed(c.rack, c.pattern);
        const auto* mp3 = r.engine->motion().installed(c.rack, c.pattern);
        REQUIRE(pd3 != nullptr);
        REQUIRE(mp3 != nullptr);
        CHECK(pd3->grids[ti].periodPpq == Catch::Approx(expectedPeriod));
        CHECK(mp3->grids[ti].periodPpq == Catch::Approx(expectedPeriod));

        // 4. setTrackProbability -> Structure::Cells (PatternData only; no scene/motion rebuild).
        r.advancePastCoalesce();
        st = r.sync.stats();
        REQUIRE(r.perf.setTrackProbability(c.rack, c.pattern, c.track, c.trackProb));
        CHECK(r.sync.stats().patterns == st.patterns + 1);
        CHECK(r.sync.stats().scenes == st.scenes);
        CHECK(r.sync.stats().motions == st.motions);
        r.settle();
        CHECK(r.perf.trackProbability(c.rack, c.pattern, c.track) == c.trackProb);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepProb[osi][ti] == c.trackProb);

        // 5. setTrackCondition -> Structure::Cells.
        r.advancePastCoalesce();
        st = r.sync.stats();
        REQUIRE(r.perf.setTrackCondition(c.rack, c.pattern, c.track, c.trackCond));
        CHECK(r.sync.stats().patterns == st.patterns + 1);
        CHECK(r.sync.stats().scenes == st.scenes);
        CHECK(r.sync.stats().motions == st.motions);
        r.settle();
        CHECK(r.perf.trackCondition(c.rack, c.pattern, c.track) == c.trackCond);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepCond[osi][ti] == c.trackCond);

        // 6. setStepProbability -> Structure::Cells (overrides only target step).
        r.advancePastCoalesce();
        REQUIRE(r.perf.setStepProbability(c.rack, c.pattern, c.track, c.step, c.stepProb));
        r.settle();
        CHECK(r.perf.stepProbability(c.rack, c.pattern, c.track, c.step) == c.stepProb);
        CHECK(r.perf.stepProbability(c.rack, c.pattern, c.track, c.otherStep) == c.trackProb);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepProb[si][ti] == c.stepProb);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepProb[osi][ti] == c.trackProb);

        // 7. setStepCondition -> Structure::Cells (overrides only target step).
        r.advancePastCoalesce();
        REQUIRE(r.perf.setStepCondition(c.rack, c.pattern, c.track, c.step, c.stepCond));
        r.settle();
        CHECK(r.perf.stepCondition(c.rack, c.pattern, c.track, c.step) == c.stepCond);
        CHECK(r.perf.stepCondition(c.rack, c.pattern, c.track, c.otherStep) == c.trackCond);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepCond[si][ti] == c.stepCond);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepCond[osi][ti] == c.trackCond);

        CHECK(r.bus.history().undoDepth() == baseDepth + 7);

        // Undo all 7 edits in exact reverse order and verify both model and engine revert step by step.
        REQUIRE(r.perf.undo()); // undo stepCond
        r.settle();
        CHECK(r.perf.stepCondition(c.rack, c.pattern, c.track, c.step) == c.trackCond);
        CHECK(r.perf.stepProbability(c.rack, c.pattern, c.track, c.step) == c.stepProb);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepCond[si][ti] == c.trackCond);

        REQUIRE(r.perf.undo()); // undo stepProb
        r.settle();
        CHECK(r.perf.stepProbability(c.rack, c.pattern, c.track, c.step) == c.trackProb);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepProb[si][ti] == c.trackProb);

        REQUIRE(r.perf.undo()); // undo trackCond
        r.settle();
        CHECK(r.perf.trackCondition(c.rack, c.pattern, c.track) == model::StepCondition::Always);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepCond[osi][ti] == model::StepCondition::Always);

        REQUIRE(r.perf.undo()); // undo trackProb
        r.settle();
        CHECK(r.perf.trackProbability(c.rack, c.pattern, c.track) == 100);
        CHECK(r.engine->sequencer().installed(c.rack, c.pattern)->stepProb[osi][ti] == 100);

        REQUIRE(r.perf.undo()); // undo phaseReset
        r.settle();
        CHECK(r.perf.trackLoops(c.rack, c.pattern).reset == model::PhaseReset::Free);
        CHECK(r.engine->motion().installed(c.rack, c.pattern)->grids[ti].periodPpq ==
              Catch::Approx(static_cast<double>(c.length) * model::trackloop::stepPpq(c.rate)));

        REQUIRE(r.perf.undo()); // undo trackRate
        r.settle();
        CHECK(r.perf.trackLoops(c.rack, c.pattern).rate[ti] == model::TrackRate::Div16);
        CHECK(r.engine->motion().installed(c.rack, c.pattern)->grids[ti].stepPpq == Catch::Approx(0.25));

        REQUIRE(r.perf.undo()); // undo trackLoop
        r.settle();
        CHECK(r.perf.trackLoops(c.rack, c.pattern).start[ti] == 0);
        CHECK(r.perf.trackLoops(c.rack, c.pattern).length[ti] == 0);
        CHECK((r.engine->sequencer().installed(c.rack, c.pattern)->ownGridMask & trackBit) == 0u);
        CHECK((r.engine->motion().installed(c.rack, c.pattern)->ownGridMask & trackBit) == 0u);

        // Redo all 7 edits in forward order and verify final state matches model and engine.
        for (int step = 0; step < 7; ++step)
            REQUIRE(r.perf.redo());
        r.settle();
        const auto finalLoops = r.perf.trackLoops(c.rack, c.pattern);
        CHECK(finalLoops.start[ti] == c.start);
        CHECK(finalLoops.length[ti] == c.length);
        CHECK(finalLoops.rate[ti] == c.rate);
        CHECK(finalLoops.reset == c.reset);
        CHECK(r.perf.trackProbability(c.rack, c.pattern, c.track) == c.trackProb);
        CHECK(r.perf.trackCondition(c.rack, c.pattern, c.track) == c.trackCond);
        CHECK(r.perf.stepProbability(c.rack, c.pattern, c.track, c.step) == c.stepProb);
        CHECK(r.perf.stepCondition(c.rack, c.pattern, c.track, c.step) == c.stepCond);
        const auto* pdFinal = r.engine->sequencer().installed(c.rack, c.pattern);
        const auto* mpFinal = r.engine->motion().installed(c.rack, c.pattern);
        REQUIRE(pdFinal != nullptr);
        REQUIRE(mpFinal != nullptr);
        CHECK(pdFinal->grids[ti].periodPpq == Catch::Approx(expectedPeriod));
        CHECK(mpFinal->grids[ti].periodPpq == Catch::Approx(expectedPeriod));
        CHECK(pdFinal->stepProb[si][ti] == c.stepProb);
        CHECK(pdFinal->stepCond[si][ti] == c.stepCond);
    }

    // Cross-rack isolation: untouched rack 1 pattern 0 stays strictly default.
    CHECK(r.perf.trackLoops(1, 0) == model::TrackLoops{});
    CHECK(r.perf.trackProbability(1, 0, 0) == 100);
    CHECK(r.perf.trackCondition(1, 0, 0) == model::StepCondition::Always);
    CHECK(r.sync.stats().failed == 0);
}

TEST_CASE("b6a domain: no-op edits do not push undo entries or trigger EngineSync rebuilds", "[domain][performer][b6a]")
{
    Rig r;
    r.installAndSettle(model::newProject());
    const auto st0 = r.sync.stats();

    // Default-value no-ops on a fresh project.
    CHECK_FALSE(r.perf.setTrackLoop(0, 0, 0, 0, 0));
    CHECK_FALSE(r.perf.setTrackRate(0, 0, 0, model::TrackRate::Div16));
    CHECK_FALSE(r.perf.setPhaseReset(0, 0, model::PhaseReset::Free));
    CHECK_FALSE(r.perf.setStepCondition(0, 0, 0, 0, model::StepCondition::Always));
    CHECK_FALSE(r.perf.setTrackCondition(0, 0, 0, model::StepCondition::Always));
    CHECK_FALSE(r.perf.setStepProbability(0, 0, 0, 0, 100));
    CHECK_FALSE(r.perf.setTrackProbability(0, 0, 0, 100));
    // Clamped-to-default no-ops.
    CHECK_FALSE(r.perf.setTrackLoop(0, 0, 0, -5, -3));
    CHECK_FALSE(r.perf.setStepProbability(0, 0, 0, 0, 200));
    CHECK_FALSE(r.perf.setTrackProbability(0, 0, 0, 255));
    CHECK(r.bus.history().undoDepth() == 0);
    CHECK(r.sync.stats().scenes == st0.scenes);
    CHECK(r.sync.stats().patterns == st0.patterns);
    CHECK(r.sync.stats().motions == st0.motions);

    // Repeat-same-value no-ops after setting non-default values.
    REQUIRE(r.perf.setTrackLoop(3, 2, 1, 4, 12));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setTrackRate(3, 2, 1, model::TrackRate::Div8));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setPhaseReset(3, 2, model::PhaseReset::Bars2));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setTrackCondition(3, 2, 1, model::StepCondition::R1of3));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setTrackProbability(3, 2, 1, 40));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setStepCondition(3, 2, 1, 5, model::StepCondition::R2of4));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setStepProbability(3, 2, 1, 5, 85));

    const auto depth = r.bus.history().undoDepth();
    const auto st1 = r.sync.stats();
    CHECK(depth == 7);

    CHECK_FALSE(r.perf.setTrackLoop(3, 2, 1, 4, 12));
    CHECK_FALSE(r.perf.setTrackRate(3, 2, 1, model::TrackRate::Div8));
    CHECK_FALSE(r.perf.setPhaseReset(3, 2, model::PhaseReset::Bars2));
    CHECK_FALSE(r.perf.setTrackCondition(3, 2, 1, model::StepCondition::R1of3));
    CHECK_FALSE(r.perf.setTrackProbability(3, 2, 1, 40));
    CHECK_FALSE(r.perf.setStepCondition(3, 2, 1, 5, model::StepCondition::R2of4));
    CHECK_FALSE(r.perf.setStepProbability(3, 2, 1, 5, 85));
    CHECK(r.bus.history().undoDepth() == depth);
    CHECK(r.sync.stats().scenes == st1.scenes);
    CHECK(r.sync.stats().patterns == st1.patterns);
    CHECK(r.sync.stats().motions == st1.motions);

    // Reverting step override back to track defaults prunes the sparse override entry.
    r.advancePastCoalesce();
    REQUIRE(r.perf.setStepCondition(3, 2, 1, 5, model::StepCondition::R1of3));
    REQUIRE(r.perf.setStepProbability(3, 2, 1, 5, 40));
    CHECK(r.bus.project().scenes[3].patterns[2].stepExtras.overrides.empty());
}

TEST_CASE("b6a domain: coalescing follows Commands.cpp SSOT ((scene, pattern) key + 1000 ms window)",
          "[domain][performer][coalesce][b6a]")
{
    Rig r;
    r.installAndSettle(model::newProject());

    // SetTrackLoops::absorbs keys on (scene_, pattern_) within kCoalesceWindowMs (1000 ms).
    r.nowMs = 1000.0;
    REQUIRE(r.perf.setTrackLoop(3, 2, 0, 1, 8));
    r.nowMs = 1500.0; // same (3, 2), same track, inside window -> coalesces
    REQUIRE(r.perf.setTrackLoop(3, 2, 0, 2, 10));
    r.nowMs = 1800.0; // same (3, 2), different track, inside window -> coalesces per pattern-snapshot SSOT
    REQUIRE(r.perf.setTrackRate(3, 2, 4, model::TrackRate::Div8T));
    r.nowMs = 1900.0; // same (3, 2), phaseReset, inside window -> coalesces
    REQUIRE(r.perf.setPhaseReset(3, 2, model::PhaseReset::Bar1));
    CHECK(r.bus.history().undoDepth() == 1);

    // Past window (> 1000 ms) does NOT coalesce.
    r.nowMs = 3100.0;
    REQUIRE(r.perf.setTrackLoop(3, 2, 0, 3, 12));
    CHECK(r.bus.history().undoDepth() == 2);

    // Distinct pattern on same rack does NOT coalesce.
    r.nowMs = 3110.0;
    REQUIRE(r.perf.setTrackLoop(3, 5, 0, 1, 6));
    CHECK(r.bus.history().undoDepth() == 3);

    // Distinct rack on same pattern does NOT coalesce.
    r.nowMs = 3120.0;
    REQUIRE(r.perf.setTrackLoop(7, 5, 0, 2, 4));
    CHECK(r.bus.history().undoDepth() == 4);

    // Interleaved SetStepExtras on same (rack, pattern) has distinct CommandKind -> does NOT coalesce.
    r.nowMs = 3130.0;
    REQUIRE(r.perf.setStepProbability(7, 5, 0, 0, 50));
    CHECK(r.bus.history().undoDepth() == 5);

    // SetStepExtras::absorbs keys on (scene_, pattern_) within kCoalesceWindowMs.
    r.nowMs = 3400.0; // same (7, 5), same (track, step) -> coalesces
    REQUIRE(r.perf.setStepProbability(7, 5, 0, 0, 30));
    r.nowMs = 3600.0; // same (7, 5), different step/track -> coalesces per pattern-snapshot SSOT
    REQUIRE(r.perf.setStepCondition(7, 5, 2, 8, model::StepCondition::R3of4));
    r.nowMs = 3800.0; // same (7, 5), trackProbability -> coalesces
    REQUIRE(r.perf.setTrackProbability(7, 5, 2, 60));
    CHECK(r.bus.history().undoDepth() == 5);

    // Past window (> 1000 ms) does NOT coalesce.
    r.nowMs = 5000.0;
    REQUIRE(r.perf.setStepProbability(7, 5, 0, 0, 15));
    CHECK(r.bus.history().undoDepth() == 6);

    // Distinct pattern on same rack does NOT coalesce.
    r.nowMs = 5010.0;
    REQUIRE(r.perf.setStepProbability(7, 9, 0, 0, 20));
    CHECK(r.bus.history().undoDepth() == 7);

    // Distinct rack on same pattern does NOT coalesce.
    r.nowMs = 5020.0;
    REQUIRE(r.perf.setStepProbability(15, 9, 0, 0, 25));
    CHECK(r.bus.history().undoDepth() == 8);

    // Undo back to step 0 verifies the coalesced (3, 2) and (7, 5) snapshots restore ALL edits atomically.
    while (r.bus.history().undoDepth() > 0)
        REQUIRE(r.perf.undo());
    CHECK(r.perf.trackLoops(3, 2) == model::TrackLoops{});
    CHECK(r.perf.trackLoops(7, 5) == model::TrackLoops{});
    CHECK(r.bus.project().scenes[7].patterns[5].stepExtras == model::PatternStepExtras{});
}

TEST_CASE("b6a domain: adversarial and out-of-range inputs are rejected or clamped safely",
          "[domain][performer][fuzz][b6a]")
{
    Rig r;
    r.installAndSettle(model::newProject());

    // Invalid step indices rejected by setters and return safe defaults in queries.
    for (int badStep : {-100, -1, base::kStepsPerPattern, 255})
    {
        CHECK_FALSE(r.perf.setStepCondition(0, 0, 0, badStep, model::StepCondition::First));
        CHECK_FALSE(r.perf.setStepProbability(0, 0, 0, badStep, 42));
        CHECK(r.perf.stepCondition(0, 0, 0, badStep) == model::StepCondition::Always);
        CHECK(r.perf.stepProbability(0, 0, 0, badStep) == 100);
    }

    // Invalid enum discriminants rejected cleanly.
    CHECK_FALSE(r.perf.setTrackRate(0, 0, 0, static_cast<model::TrackRate>(6)));
    CHECK_FALSE(r.perf.setTrackRate(0, 0, 0, static_cast<model::TrackRate>(255)));
    CHECK_FALSE(r.perf.setPhaseReset(0, 0, static_cast<model::PhaseReset>(7)));
    CHECK_FALSE(r.perf.setPhaseReset(0, 0, static_cast<model::PhaseReset>(255)));
    CHECK_FALSE(r.perf.setStepCondition(0, 0, 0, 0, static_cast<model::StepCondition>(model::kStepConditionCount)));
    CHECK_FALSE(r.perf.setStepCondition(0, 0, 0, 0, static_cast<model::StepCondition>(255)));
    CHECK_FALSE(r.perf.setTrackCondition(0, 0, 0, static_cast<model::StepCondition>(model::kStepConditionCount)));
    CHECK_FALSE(r.perf.setTrackCondition(0, 0, 0, static_cast<model::StepCondition>(255)));
    CHECK(r.bus.history().undoDepth() == 0);

    // Clamping of start (0..63), length (0..64), and probability (0..100).
    REQUIRE(r.perf.setTrackLoop(0, 0, 0, 999, 999));
    CHECK(r.perf.trackLoops(0, 0).start[0] == base::kStepsPerPattern - 1);
    CHECK(r.perf.trackLoops(0, 0).length[0] == base::kStepsPerPattern);
    r.advancePastCoalesce();
    REQUIRE(r.perf.setTrackLoop(0, 0, 0, -50, -50));
    CHECK(r.perf.trackLoops(0, 0).start[0] == 0);
    CHECK(r.perf.trackLoops(0, 0).length[0] == 0);

    REQUIRE(r.perf.setStepProbability(0, 0, 1, 0, 0));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setStepProbability(0, 0, 1, 0, 150));
    CHECK(r.perf.stepProbability(0, 0, 1, 0) == 100);
    CHECK_FALSE(r.perf.setStepProbability(0, 0, 1, 0, 255)); // already clamped to 100

    REQUIRE(r.perf.setTrackProbability(0, 0, 2, 10));
    r.advancePastCoalesce();
    REQUIRE(r.perf.setTrackProbability(0, 0, 2, 200));
    CHECK(r.perf.trackProbability(0, 0, 2) == 100);

    // Out-of-range rack/pattern/track wrap safely inside Performer without corrupting unrelated slots.
    REQUIRE(r.perf.setTrackLoop(-1, 16, -1, 2, 4));
    CHECK(r.perf.trackLoops(15, 0).start[15] == 2);
    CHECK(r.perf.trackLoops(15, 0).length[15] == 4);
    CHECK(r.perf.trackLoops(0, 0).start[0] == 0);
    REQUIRE(r.perf.setTrackProbability(16, -1, 16, 40));
    CHECK(r.perf.trackProbability(0, 15, 0) == 40);
    CHECK(r.perf.trackProbability(0, 0, 0) == 100);

    // Direct Commands.cpp constructors clamp scene/pattern and sanitize invalid payloads.
    model::TrackLoops dirtyLoops;
    dirtyLoops.start[0] = 200;
    dirtyLoops.length[0] = 200;
    dirtyLoops.rate[0] = static_cast<model::TrackRate>(255);
    dirtyLoops.reset = static_cast<model::PhaseReset>(255);
    edit::SetTrackLoops loopCmd(-5, 99, dirtyLoops, edit::Coalesce::No);
    CHECK(loopCmd.scene() == 0);
    CHECK(loopCmd.pattern() == base::kPatterns - 1);
    CHECK(loopCmd.value().start[0] == base::kStepsPerPattern - 1);
    CHECK(loopCmd.value().length[0] == base::kStepsPerPattern);
    CHECK(loopCmd.value().rate[0] == model::TrackRate::Div16);
    CHECK(loopCmd.value().reset == model::PhaseReset::Free);

    model::PatternStepExtras dirtyExtras;
    dirtyExtras.trackProb[0] = 250;
    dirtyExtras.trackCond[0] = static_cast<model::StepCondition>(255);
    dirtyExtras.trackProb[2] = 50; // non-default track prob so sanitized (100, Always) override is retained
    dirtyExtras.overrides.push_back({64, 0, 50, model::StepCondition::First}); // OOB step -> dropped
    dirtyExtras.overrides.push_back({0, 16, 50, model::StepCondition::First}); // OOB track -> dropped
    dirtyExtras.overrides.push_back({5, 1, 200, static_cast<model::StepCondition>(255)});
    dirtyExtras.overrides.push_back(
        {5, 1, 10, model::StepCondition::R2of2}); // duplicate -> dropped; sanitized (100, Always) matches track 1
                                                  // default -> pruned
    dirtyExtras.overrides.push_back({5, 2, 200, static_cast<model::StepCondition>(255)});
    dirtyExtras.overrides.push_back(
        {5, 2, 10, model::StepCondition::R2of2}); // duplicate -> dropped; first kept & clamped to (100, Always)
    dirtyExtras.overrides.push_back({2, 1, 60, model::StepCondition::R1of2}); // unsorted -> moved before (5, 2)
    edit::SetStepExtras extrasCmd(99, -3, std::move(dirtyExtras), edit::Coalesce::No);
    CHECK(extrasCmd.scene() == base::kScenes - 1);
    CHECK(extrasCmd.pattern() == 0);
    CHECK(extrasCmd.value().trackProb[0] == 100);
    CHECK(extrasCmd.value().trackCond[0] == model::StepCondition::Always);
    CHECK(extrasCmd.value().trackProb[2] == 50);
    REQUIRE(extrasCmd.value().overrides.size() == 2);
    CHECK(extrasCmd.value().overrides[0].step == 2);
    CHECK(extrasCmd.value().overrides[0].track == 1);
    CHECK(extrasCmd.value().overrides[0].prob == 60);
    CHECK(extrasCmd.value().overrides[0].cond == model::StepCondition::R1of2);
    CHECK(extrasCmd.value().overrides[1].step == 5);
    CHECK(extrasCmd.value().overrides[1].track == 2);
    CHECK(extrasCmd.value().overrides[1].prob == 100);
    CHECK(extrasCmd.value().overrides[1].cond == model::StepCondition::Always);
}

TEST_CASE("b6a domain: OfflineRender deterministic seed produces bit-identical PCM on 50% probability pattern",
          "[domain][render][probability][b6a]")
{
    Burst b(1500);
    auto makeProj = [](std::uint8_t prob)
    {
        auto p = model::newProject();
        p->settings.tempo = 120.0;
        auto& pat = p->scenes[0].patterns[0];
        pat.length = 16;
        pat.stepExtras.trackProb[0] = prob;
        for (int s = 0; s < 16; ++s)
            pat.cells[0][static_cast<std::size_t>(s)].trig = model::Trig::Full;
        return p;
    };

    domain::render::Job job;
    job.source = domain::render::Source::Pattern;
    job.scene = 0;
    job.pattern = 0;
    job.repeats = 2; // 32 triggers at 120 BPM (2 bars, ~4 s rendered)

    const auto p50 = makeProj(50);
    const auto r1 = runOffline(*p50, job, b);
    const auto r2 = runOffline(*p50, job, b);

    REQUIRE(r1.nominalFrames == 2 * 88200);
    REQUIRE(r1.left.size() == static_cast<std::size_t>(r1.nominalFrames));
    REQUIRE(r1.left.size() == r2.left.size());
    REQUIRE(r1.right.size() == r2.right.size());
    CHECK(std::memcmp(r1.left.data(), r2.left.data(), r1.left.size() * sizeof(float)) == 0);
    CHECK(std::memcmp(r1.right.data(), r2.right.data(), r1.right.size() * sizeof(float)) == 0);
    for (float s : r1.left)
        REQUIRE(std::isfinite(s));
    for (float s : r1.right)
        REQUIRE(std::isfinite(s));

    // Verify 50% probability actually gates non-trivially (neither all 32 nor 0 hits fired).
    int fired50 = 0;
    for (int step = 0; step < 32; ++step)
    {
        const auto start = static_cast<std::size_t>(std::llround(static_cast<double>(step) * 5512.5));
        if (windowPeak(r1.left, start, start + 2500) > 0.05f)
            ++fired50;
    }
    CHECK(fired50 > 0);
    CHECK(fired50 < 32);

    // Contrast bounds: 0% produces exact silence, 100% fires all 32 steps.
    const auto r0 = runOffline(*makeProj(0), job, b);
    CHECK(windowPeak(r0.left, 0, r0.left.size()) == 0.0f);
    CHECK(windowPeak(r0.right, 0, r0.right.size()) == 0.0f);

    const auto r100 = runOffline(*makeProj(100), job, b);
    int fired100 = 0;
    for (int step = 0; step < 32; ++step)
    {
        const auto start = static_cast<std::size_t>(std::llround(static_cast<double>(step) * 5512.5));
        if (windowPeak(r100.left, start, start + 2500) > 0.05f)
            ++fired100;
    }
    CHECK(fired100 == 32);
}
