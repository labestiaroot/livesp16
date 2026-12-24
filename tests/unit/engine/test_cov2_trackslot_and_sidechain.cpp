// PR-COV-2 Pass 2 forensic coverage & regression suite for TrackSlot.cpp and SidechainGraph.cpp.
// Covers:
//   - TrackSlots flat split path: idle track with subscribed sidechain tap and idle track with busy ramp entering
//     splitNeedMasks, independent sendBuf/sendBBuf denormal sanitization (normal trackBuf peak >= kDenormalThreshold
//     and fader == 0), hostile NaN/Inf/overflow sanitization, totalSplitNeeded > kMaxSplitTracks un-splitting both
//     helperWhole and coreWhole, GlobalVoicePool solo/overlay paths, FX tail keepAlive, mixer == nullptr, and
//     managedParallel FxSlotBank commit.
//   - TrackSlots process() & processSingleRack(): multi-wave sidechain dispatch (focused vs unfocused rack,
//     mixed fork + inline waves, helperMask == 0 recordSkippedWorker), processMultiRack(rackHelperMask).
//   - SidechainGraph: hasActiveEdges true -> false -> true reactivation clearing prevValid_ (zero stale ring_ audio),
//     setFocusedRack() live sparse resync of trackWaves and sparseUsePrevBlock, setRoute() rejecting non-sparse
//     active graphs / mismatched slot partitions / cycles / OOB, compile(FxSlotState) cycles & tier-upstream
//     usePrevBlock, compileSparse Track(rack=-1) / Rack / Send / Master / >64 track keys / ghostKeyMask,
//     wouldCreateCycle / validateRoute (all overloads), publish*Tap guards, resolveKey / resolveKeySparse,
//     and isSourceMuted across PostFader / PreFader / PostInsert.
#include "unit/engine/FxBankTestUtil.h"
#include "unit/engine/NoteRig.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockBuffers.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/mix/Mixer.h"
#include "engine/mix/TrackSlot.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SourceBank.h"
#include "engine/voice/GlobalVoicePool.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/Knobs.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

using engine::fxbank::FxSlotBank;
using engine::fxbank::FxSlotState;
using engine::fxbank::insertSlot;
using engine::fxbank::kFxSlots;
using engine::fxbank::kMaxTrackChains;
using engine::fxbank::kSparseFxSlots;
using engine::fxbank::kSparseRackSlotBase;
using engine::fxbank::masterSlot;
using engine::fxbank::rackSlot;
using engine::fxbank::sendASlot;
using engine::fxbank::sendBSlot;
using engine::fxbank::SidechainGraph;
using engine::fxbank::sparseInsertSlot;
using engine::fxbank::sparseMasterSlot;
using engine::fxbank::sparseRackSlot;
using engine::fxbank::sparseSendASlot;
using engine::fxbank::sparseSendBSlot;
using engine::mix::TrackSlots;
using engine::parallel::ForkJoin;

namespace
{
using FxMap = std::array<std::array<std::int8_t, base::kTracks>, base::kRacks>;

FxMap emptyFxMap() noexcept
{
    FxMap m{};
    for (auto& row : m)
        row.fill(-1);
    return m;
}

struct ScopedForkJoin
{
    ForkJoin fj;
    std::thread worker;

    ScopedForkJoin()
    {
        worker = std::thread([this] { fj.workerLoop(); });
        while (! fj.hasWorker())
            std::this_thread::yield();
    }

    ~ScopedForkJoin()
    {
        fj.stop();
        if (worker.joinable())
            worker.join();
    }

    ScopedForkJoin(const ScopedForkJoin&) = delete;
    ScopedForkJoin& operator=(const ScopedForkJoin&) = delete;
};

// Immutable per-block pattern source safe to read concurrently from ForkJoin core and helper workers.
struct PatternInstrument final : engine::sources::InstrumentSource
{
    std::array<float, engine::kBlockFrames> l{};
    std::array<float, engine::kBlockFrames> r{};
    bool active = true;

    void fillConst(float vl, float vr) noexcept
    {
        l.fill(vl);
        r.fill(vr);
    }

    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}

    bool render(const engine::BlockContext&, float* outL, float* outR) noexcept override
    {
        if (! active)
            return false;
        std::memcpy(outL, l.data(), sizeof(float) * engine::kBlockFrames);
        std::memcpy(outR, r.data(), sizeof(float) * engine::kBlockFrames);
        return true;
    }

    bool sounding() const noexcept override { return active; }
};

void assertCleanBlock(const engine::StereoBlock& blk)
{
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        const float lv = blk.l[i];
        const float rv = blk.r[i];
        REQUIRE(std::isfinite(lv));
        REQUIRE(std::isfinite(rv));
        CHECK((lv == 0.0f || std::fabs(lv) >= base::kDenormalThreshold));
        CHECK((rv == 0.0f || std::fabs(rv) >= base::kDenormalThreshold));
    }
}

void assertAllZero(const engine::StereoBlock& blk)
{
    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        CHECK(blk.l[i] == 0.0f);
        CHECK(blk.r[i] == 0.0f);
    }
}

int waveOf(const SidechainGraph& g, bool isRack, int bus)
{
    const int n = isRack ? g.rackWaveCount() : g.trackWaveCount();
    for (int w = 0; w < n; ++w)
    {
        const std::uint16_t mask = isRack ? g.rackWave(w) : g.trackWave(w);
        if (((mask >> bus) & 1u) != 0u)
            return w;
    }
    return -1;
}

void configureFxBank(FxSlotBank& fx)
{
    const auto& reg = fx::EffectRegistry::builtin();
    fx.build(reg, fx::allFeatureFlags(reg));
    fx.prepare(voicetest::kRate, engine::kBlockFrames);
}

void setDelayTail(FxSlotBank& fx, int rack, int track)
{
    const auto types = fx.types(fx::SlotKind::Insert);
    const int delayIdx = fx::typeIndexOf(types, "delay");
    REQUIRE(delayIdx >= 0);
    const auto* set = fx::effectParams("delay", fx::kSlotInsert);
    bool typeOk = false;
    bool knobsOk = true;
    {
        base::rt::ScopedRealtimeThread rt;
        typeOk = fx.setTrackType(rack, track, 0, delayIdx);
        if (typeOk && set != nullptr)
        {
            for (const auto& d : set->params)
            {
                float v = d.defInsert;
                if (d.key == "mix" || d.key == "feedback")
                    v = 0.7f;
                else if (d.key == "time")
                    v = 0.15f;
                if (! fx.setTrackKnob(rack, track, 0, delayIdx, d.k, v))
                    knobsOk = false;
            }
        }
    }
    REQUIRE(typeOk);
    REQUIRE(knobsOk);
}

bool sameBytes(const void* a, const void* b, std::size_t n) noexcept
{
    return std::memcmp(a, b, n) == 0;
}
} // namespace

// ============================================================================
// TrackSlot.cpp — P1 Regressions & Deep Multi-Rack / Single-Rack Coverage
// ============================================================================

TEST_CASE("cov2.trackslot.flat_split: idle track with subscribed sidechain tap and busy ramp enter splitNeedMasks",
          "[cov2][engine][trackslot][sidechain]")
{
    auto rig = notetest::makeRig();
    auto b = std::make_unique<engine::BlockBuffers>();
    SidechainGraph graph;
    graph.clear();

    FxMap fxMap = emptyFxMap();
    fxMap[0][0] = 0;
    fxMap[0][1] = 1;
    fxMap[1][0] = 2;

    std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
    // Focused Rack 0 Track 1 consumes Rack 0 Track 2 (idle on block 1, no busy ramp).
    const int slotFocusedSub = sparseInsertSlot(1, 0);
    routes[static_cast<std::size_t>(slotFocusedSub)] = {model::BusKind::Track, 0, 2, model::SidechainTap::PostFader};
    // Rack 1 Track 0 consumes Rack 0 Track 2 cross-rack (N-1 key).
    const int slotCrossSub = sparseInsertSlot(2, 0);
    routes[static_cast<std::size_t>(slotCrossSub)] = {model::BusKind::Track, 0, 2, model::SidechainTap::PostFader};

    graph.compileSparse(routes, fxMap, 0);
    REQUIRE(graph.hasSubscribedTrackTap(0, 2));

    PatternInstrument inst0;
    PatternInstrument inst1;
    PatternInstrument inst2;
    inst0.fillConst(0.25f, 0.25f);
    inst1.fillConst(0.35f, 0.35f);
    inst2.fillConst(0.75f, 0.75f);

    for (int t = 0; t < 3; ++t)
    {
        rig->sources.setRackType(0, t, engine::notes::TrackType::Plugin);
        engine::mix::StripParams sp{};
        sp.volume = 100u;
        rig->mixer.setStrip(0, t, sp, 0);
    }
    rig->sources.setInstrument(0, 0, &inst0, false);
    rig->sources.setInstrument(0, 1, &inst1, false);
    rig->sources.setInstrument(0, 2, &inst2, false);
    rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);
    rig->mixer.setSidechainGraph(&graph);

    ScopedForkJoin sfj;
    TrackSlots slots;
    slots.attach(&rig->sources, nullptr, &rig->mixer);
    slots.setForkJoin(&sfj.fj);
    slots.setSidechainGraph(&graph);
    slots.setFocusedRack(0);

    std::array<std::uint16_t, engine::kScenes> awake{};
    std::array<std::uint16_t, engine::kScenes> keepAlive{};
    std::array<std::uint16_t, engine::kScenes> ghost{};
    std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs{};
    // Split Rack 0 across core and helper (t0 = 10, t1 = 10 -> core gets t0, helper gets t1).
    costs[0][0] = 10u;
    costs[0][1] = 10u;

    const float* keyL = nullptr;
    const float* keyR = nullptr;

    // Block 0: Track 2 is awake and publishes 0.75f.
    awake[0] = 0b0111u;
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        rig->mixer.beginTracks(*b);
        slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
        graph.endBlock();
    }
    CHECK(sfj.fj.forks() >= 1u);

    // Block 1: Track 2 goes idle (awake bit 2 cleared, ramps settled), Track 3 is idle with a live ramp (rampBusy).
    rig->mixer.setTrackPeak(0, 2, 0.9f);
    engine::mix::StripParams rampParams{};
    rampParams.volume = 50u;
    rig->mixer.setStrip(0, 3, rampParams, 0);
    REQUIRE(rig->mixer.trackRampsBusy(0, 3));
    REQUIRE_FALSE(rig->mixer.trackRampsBusy(0, 2));
    REQUIRE(graph.hasSubscribedTrackTap(0, 2));

    awake[0] = 0b0011u;
    {
        const float* focusedL = nullptr;
        const float* focusedR = nullptr;
        const float* crossL = nullptr;
        const float* crossR = nullptr;
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
            graph.resolveKeySparse(slotFocusedSub, focusedL, focusedR);
            graph.resolveKeySparse(slotCrossSub, crossL, crossR);
            graph.endBlock();
        }
        // Focused consumer sees silence published cleanly for idle Track 2.
        REQUIRE(focusedL != nullptr);
        REQUIRE(focusedR != nullptr);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            CHECK(focusedL[i] == 0.0f);
            CHECK(focusedR[i] == 0.0f);
        }
        // Cross-rack N-1 consumer still sees block 0's valid 0.75f tap during block 1.
        REQUIRE(crossL != nullptr);
        CHECK(crossL[0] == 0.75f);
    }
    CHECK(rig->mixer.trackPeak(0, 2) == 0.0f);
    CHECK(rig->mixer.trackPeak(0, 3) == 0.0f);

    // Block 2: After block 1's silent tap publication rotated into N-1, cross-rack consumer reads silence (not 0.75f).
    {
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
            graph.resolveKeySparse(slotCrossSub, keyL, keyR);
            graph.endBlock();
        }
        REQUIRE(keyL != nullptr);
        for (int i = 0; i < engine::kBlockFrames; ++i)
        {
            CHECK(keyL[i] == 0.0f);
            CHECK(keyR[i] == 0.0f);
        }
    }

    // Whole-rack path (no ForkJoin): idle track with scSub == true is also visited cleanly.
    slots.setForkJoin(nullptr);
    rig->mixer.setTrackPeak(0, 2, 0.8f);
    {
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, 0u);
            graph.resolveKeySparse(slotFocusedSub, keyL, keyR);
            graph.endBlock();
        }
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] == 0.0f);
    }
    CHECK(rig->mixer.trackPeak(0, 2) == 0.0f);
}

TEST_CASE("cov2.trackslot.sanitization: sendBuf and sendBBuf sanitize independently of trackBuf peak and fader zero",
          "[cov2][engine][trackslot][sanitization]")
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float posInf = std::numeric_limits<float>::infinity();
    const float negInf = -std::numeric_limits<float>::infinity();

    // Alternating +/-5e-30f passes StripKernels' input gate (>= 1e-30f), keeping trackBuf peak at 5e-30f when
    // volume == 100 (so needSanitize on trackBuf is false), while multiplying by sendGain(1) (~0.001f) yields
    // +/-5e-33f inside sendBuf and sendBBuf (< kDenormalThreshold, yet > FLT_MIN), forcing
    // sanitizeStereoBlockIfNeeded's slow loop deterministically across CPUs.
    PatternInstrument subThresholdSend;
    PatternInstrument faderZeroSend;
    PatternInstrument hostile;
    PatternInstrument trackBufDenorm;
    PatternInstrument normal;

    for (int i = 0; i < engine::kBlockFrames; ++i)
    {
        const float sgn = (i % 2 == 0) ? 1.0f : -1.0f;
        const auto fi = static_cast<std::size_t>(i);
        subThresholdSend.l[fi] = sgn * 5.0e-30f;
        subThresholdSend.r[fi] = -sgn * 5.0e-30f;
        faderZeroSend.l[fi] = sgn * 5.0e-30f;
        faderZeroSend.r[fi] = -sgn * 5.0e-30f;
        trackBufDenorm.l[fi] = sgn * 2.0e-30f;
        trackBufDenorm.r[fi] = -sgn * 2.0e-30f;
        hostile.l[fi] = 0.2f;
        hostile.r[fi] = -0.2f;
    }
    normal.fillConst(0.125f, -0.125f);
    hostile.l[0] = qnan;
    hostile.r[1] = posInf;
    hostile.l[2] = negInf;
    hostile.l[3] = 1.0e-35f;
    hostile.r[4] = -1.0e-35f;
    hostile.l[5] = 1.0e20f; // finite, squares to +Inf in meter sumL -> triggers needSanitize == true
    hostile.r[6] = -1.0e20f;

    auto runAndVerify = [&](bool useFlatSplit)
    {
        auto rig = notetest::makeRig();
        auto b = std::make_unique<engine::BlockBuffers>();

        auto setupTrack = [&](int rack, int t, PatternInstrument& inst, std::uint8_t vol, std::int8_t pan,
                              std::uint8_t sendA, std::uint8_t sendB)
        {
            rig->sources.setRackType(rack, t, engine::notes::TrackType::Plugin);
            rig->sources.setInstrument(rack, t, &inst, false);
            engine::mix::StripParams sp{};
            sp.volume = vol;
            sp.pan = pan;
            sp.send = sendA;
            sp.sendB = sendB;
            rig->mixer.setStrip(rack, t, sp, 0);
        };

        // Rack 0: track 0 has normal trackBuf peak >= kDenormalThreshold (5e-30f) with sub-threshold sendA & sendB.
        setupTrack(0, 0, subThresholdSend, 100u, 0, 1u, 1u);
        // Track 1 has fader == 0 (trackBuf peak == 0.0f) with sub-threshold sendA & sendB.
        setupTrack(0, 1, faderZeroSend, 0u, 0, 1u, 1u);
        // Track 2 injects hostile NaN / +-Inf / denormals / 1e20f overflow.
        setupTrack(0, 2, hostile, 100u, 0, 100u, 100u);
        // Track 3 has pan=63 so panL=1/64 pushes trackBuf.l peak into (0, kDenormalThreshold).
        setupTrack(0, 3, trackBufDenorm, 100u, 63, 1u, 1u);
        // Track 4 is a normal second track (exercises dsp::add accumulation paths for rackBus, sendA, sendB).
        setupTrack(0, 4, normal, 100u, 0, 80u, 80u);

        // Rack 1 (unfocused): verify non-focused branch with sendA/sendB sanitization too.
        setupTrack(1, 0, subThresholdSend, 100u, 0, 1u, 1u);
        setupTrack(1, 1, faderZeroSend, 0u, 0, 1u, 1u);

        rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);
        rig->mixer.beginTracks(*b);

        TrackSlots slots;
        slots.attach(&rig->sources, nullptr, &rig->mixer);
        slots.setFocusedRack(0);

        std::array<std::uint16_t, engine::kScenes> awake{};
        std::array<std::uint16_t, engine::kScenes> keepAlive{};
        std::array<std::uint16_t, engine::kScenes> ghost{};
        awake[0] = 0b11111u;
        awake[1] = 0b00011u;

        std::unique_ptr<ScopedForkJoin> sfj;
        if (useFlatSplit)
        {
            sfj = std::make_unique<ScopedForkJoin>();
            slots.setForkJoin(&sfj->fj);
            std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs{};
            for (int t = 0; t < 5; ++t)
                costs[0][static_cast<std::size_t>(t)] = 10u;
            costs[1][0] = 10u;
            costs[1][1] = 10u;
            base::rt::ScopedRealtimeThread rt;
            slots.processMultiRack(0x3u, *b, awake, keepAlive, ghost, costs);
        }
        else
        {
            base::rt::ScopedRealtimeThread rt;
            slots.processMultiRack(0x3u, *b, awake, keepAlive, ghost, 0u);
        }

        // Verify track 0 peak remained >= kDenormalThreshold (independent of sendBuf/sendBBuf flushing).
        CHECK(rig->mixer.trackPeak(0, 0) >= base::kDenormalThreshold);
        CHECK(rig->mixer.trackPeak(0, 1) == 0.0f);
        CHECK(rig->mixer.sendBusUsed());
        CHECK(rig->mixer.sendBusBUsed());

        // Hostile samples on track 2 must not leak NaN/Inf/denormals into rackBus, focused track, sendBus, or sendBusB.
        assertCleanBlock(b->rackBus[0]);
        assertCleanBlock(b->rackBus[1]);
        assertCleanBlock(b->sendBus);
        assertCleanBlock(b->sendBusB);
        assertCleanBlock(b->track[0]);
        assertCleanBlock(b->track[2]);
        assertCleanBlock(b->track[3]);
        // Non-finite inputs at indices 0..2 and denormals at indices 3..4 must be scrubbed to exact 0 on track 2.
        CHECK(b->track[2].l[0] == 0.0f);
        CHECK(b->track[2].r[1] == 0.0f);
        CHECK(b->track[2].l[2] == 0.0f);
        CHECK(b->track[2].l[3] == 0.0f);
        CHECK(b->track[2].r[4] == 0.0f);
        // Normal track 4 still contributes finite audio to send buses.
        CHECK(b->sendBus.l[10] > 0.01f);
        CHECK(b->sendBusB.l[10] > 0.01f);
        // Track 3 left channel went below kDenormalThreshold via pan=63, so trackBuf sanitization zeroed it.
        for (int i = 0; i < engine::kBlockFrames; ++i)
            CHECK(b->track[3].l[i] == 0.0f);
    };

    SECTION("whole-rack path (renderRackAllTracks)")
    {
        runAndVerify(false);
    }
    SECTION("flat split path (processMultiRack with trackCosts)")
    {
        runAndVerify(true);
    }

    // Isolated sub-threshold-only send check (no normal track mixed in): sendBus & sendBusB must be exact 0.0f.
    auto runIsolatedZeroSend = [&](bool useFlatSplit)
    {
        auto rig = notetest::makeRig();
        auto b = std::make_unique<engine::BlockBuffers>();

        for (int t = 0; t < 2; ++t)
        {
            rig->sources.setRackType(0, t, engine::notes::TrackType::Plugin);
            rig->sources.setInstrument(0, t, t == 0 ? &subThresholdSend : &faderZeroSend, false);
            engine::mix::StripParams sp{};
            sp.volume = (t == 0) ? 100u : 0u;
            sp.send = 1u;
            sp.sendB = 1u;
            rig->mixer.setStrip(0, t, sp, 0);
        }
        rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);
        rig->mixer.beginTracks(*b);

        TrackSlots slots;
        slots.attach(&rig->sources, nullptr, &rig->mixer);
        slots.setFocusedRack(0);
        std::array<std::uint16_t, engine::kScenes> awake{};
        std::array<std::uint16_t, engine::kScenes> keepAlive{};
        std::array<std::uint16_t, engine::kScenes> ghost{};
        awake[0] = 0b0011u;

        std::unique_ptr<ScopedForkJoin> sfj;
        if (useFlatSplit)
        {
            sfj = std::make_unique<ScopedForkJoin>();
            slots.setForkJoin(&sfj->fj);
            std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs{};
            costs[0][0] = 10u;
            costs[0][1] = 10u;
            base::rt::ScopedRealtimeThread rt;
            slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
        }
        else
        {
            base::rt::ScopedRealtimeThread rt;
            slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, 0u);
        }

        REQUIRE(rig->mixer.sendBusUsed());
        REQUIRE(rig->mixer.sendBusBUsed());
        CHECK(rig->mixer.trackPeak(0, 0) == Catch::Approx(5.0e-30f).margin(1.0e-32f));
        CHECK(rig->mixer.trackPeak(0, 1) == 0.0f);
        assertAllZero(b->sendBus);
        assertAllZero(b->sendBusB);
    };

    SECTION("isolated sub-threshold sendA/sendB flush to exact 0.0f (whole-rack)")
    {
        runIsolatedZeroSend(false);
    }
    SECTION("isolated sub-threshold sendA/sendB flush to exact 0.0f (flat split)")
    {
        runIsolatedZeroSend(true);
    }
}

TEST_CASE("cov2.trackslot.flat_split: totalSplitNeeded > kMaxSplitTracks un-splits both helperWhole and coreWhole",
          "[cov2][engine][trackslot][forkjoin]")
{
    auto rig = notetest::makeRig();
    auto refRig = notetest::makeRig();
    auto bSplit = std::make_unique<engine::BlockBuffers>();
    auto bRef = std::make_unique<engine::BlockBuffers>();

    std::array<std::array<PatternInstrument, engine::kTracks>, 6> insts{};
    for (int r = 0; r < 6; ++r)
    {
        for (int t = 0; t < engine::kTracks; ++t)
        {
            const float val = 0.002f * static_cast<float>(r * engine::kTracks + t + 1);
            insts[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)].fillConst(val, -val);
            rig->sources.setRackType(r, t, engine::notes::TrackType::Plugin);
            rig->sources.setInstrument(r, t, &insts[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)], false);
            refRig->sources.setRackType(r, t, engine::notes::TrackType::Plugin);
            refRig->sources.setInstrument(r, t, &insts[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)],
                                          false);
            engine::mix::StripParams sp{};
            sp.volume = 100u;
            rig->mixer.setStrip(r, t, sp, 0);
            refRig->mixer.setStrip(r, t, sp, 0);
        }
    }
    rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);
    refRig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);

    // 6 racks x 16 active tracks = 96 > kMaxSplitTracks (64).
    // Costs engineered so ALL 6 racks split initially, Rack 0 (smallest, total 32) has helperLoad (18) > coreLoad (14)
    // -> helperWhole, and Rack 1 (2nd smallest, total 64) has helperLoad (28) <= coreLoad (36) -> coreWhole.
    std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs{};
    costs[5][0] = 200u;
    for (int t = 1; t < engine::kTracks; ++t)
        costs[5][static_cast<std::size_t>(t)] = 11u;
    for (int t = 0; t < engine::kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        costs[4][ti] = 10u;
        costs[3][ti] = 9u;
        costs[2][ti] = 8u;
        costs[1][ti] = 4u;
        costs[0][ti] = 2u;
    }

    const auto part = engine::mix::computeFlatTrackPartition(0x3Fu, costs);
    REQUIRE(part.splitRacksMask == 0x3Fu);
    std::array<std::uint32_t, engine::kScenes> cLoad{};
    std::array<std::uint32_t, engine::kScenes> hLoad{};
    for (std::uint16_t i = 0; i < part.coreCount; ++i)
        cLoad[part.coreItems[i].rack] += part.coreItems[i].cost;
    for (std::uint16_t i = 0; i < part.helperCount; ++i)
        hLoad[part.helperItems[i].rack] += part.helperItems[i].cost;
    REQUIRE(hLoad[0] > cLoad[0]);
    REQUIRE(hLoad[1] <= cLoad[1]);

    std::array<std::uint16_t, engine::kScenes> awake{};
    std::array<std::uint16_t, engine::kScenes> keepAlive{};
    std::array<std::uint16_t, engine::kScenes> ghost{};
    for (int r = 0; r < 6; ++r)
        awake[static_cast<std::size_t>(r)] = 0xFFFFu;

    ScopedForkJoin sfj;
    TrackSlots splitSlots;
    splitSlots.attach(&rig->sources, nullptr, &rig->mixer);
    splitSlots.setForkJoin(&sfj.fj);
    splitSlots.setFocusedRack(0);

    TrackSlots refSlots;
    refSlots.attach(&refRig->sources, nullptr, &refRig->mixer);
    refSlots.setFocusedRack(0);

    {
        base::rt::ScopedRealtimeThread rt;
        rig->mixer.beginTracks(*bSplit);
        refRig->mixer.beginTracks(*bRef);
        splitSlots.processMultiRack(0x3Fu, *bSplit, awake, keepAlive, ghost, costs);
        refSlots.processMultiRack(0x3Fu, *bRef, awake, keepAlive, ghost, 0u);
    }

    CHECK(sfj.fj.forks() >= 1u);
    CHECK(bSplit->activeRacksMask == 0x3Fu);
    CHECK(bSplit->activeTracks == 0xFFFFu);
    for (int r = 0; r < 6; ++r)
        REQUIRE(sameBytes(&bSplit->rackBus[static_cast<std::size_t>(r)], &bRef->rackBus[static_cast<std::size_t>(r)],
                          sizeof(engine::StereoBlock)));

    // 5 racks x 16 = 80 > 64 (single un-split iteration, bit-exact parity).
    std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs5{};
    for (int r = 0; r < 5; ++r)
        for (int t = 0; t < engine::kTracks; ++t)
            costs5[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] = static_cast<std::uint16_t>(4u + r);
    {
        base::rt::ScopedRealtimeThread rt;
        rig->mixer.beginTracks(*bSplit);
        refRig->mixer.beginTracks(*bRef);
        splitSlots.processMultiRack(0x1Fu, *bSplit, awake, keepAlive, ghost, costs5);
        refSlots.processMultiRack(0x1Fu, *bRef, awake, keepAlive, ghost, 0u);
    }
    CHECK(bSplit->activeRacksMask == 0x1Fu);
    for (int r = 0; r < 5; ++r)
        REQUIRE(sameBytes(&bSplit->rackBus[static_cast<std::size_t>(r)], &bRef->rackBus[static_cast<std::size_t>(r)],
                          sizeof(engine::StereoBlock)));

    // Trivial flat costs (part.helperCount == 0) stay inline and record a skipped worker.
    std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> tinyCosts{};
    tinyCosts[0][0] = 2u;
    tinyCosts[1][0] = 2u;
    const std::uint64_t skipsBefore = sfj.fj.skippedWorkers();
    {
        base::rt::ScopedRealtimeThread rt;
        rig->mixer.beginTracks(*bSplit);
        splitSlots.processMultiRack(0x3u, *bSplit, awake, keepAlive, ghost, tinyCosts);
    }
    CHECK(sfj.fj.skippedWorkers() == skipsBefore + 1u);

    // Worker present but stopped (hasWorker() == false): hits early !hasWorker() fallback and records skipped worker.
    ForkJoin idleFj;
    splitSlots.setForkJoin(&idleFj);
    {
        base::rt::ScopedRealtimeThread rt;
        rig->mixer.beginTracks(*bSplit);
        splitSlots.processMultiRack(0x3u, *bSplit, awake, keepAlive, ghost, costs5);
    }
    CHECK(idleFj.skippedWorkers() == 1u);
}

TEST_CASE("cov2.trackslot.single_rack_and_process: multi-wave sidechain, focused vs unfocused, inline and parallel FX",
          "[cov2][engine][trackslot][sidechain][forkjoin]")
{
    auto rig = notetest::makeRig();
    FxSlotBank fx;
    configureFxBank(fx);
    SidechainGraph graph;
    graph.clear();
    fx.setSidechainGraph(&graph);

    // Multi-wave Track DAG on focused Rack 0: Track 1 <- Track 0, Track 3 <- Track 2 -> wave 0 has {0,2,4..15},
    // wave 1 has {1,3}. Configure the chains and sidechains directly on fx so fx.beginBlock() preserves the 2 waves.
    setDelayTail(fx, 0, 5);
    setDelayTail(fx, 1, 5);
    REQUIRE(fx.allocateTrackChain(0, 1) >= 0);
    REQUIRE(fx.allocateTrackChain(0, 3) >= 0);
    {
        bool scOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            scOk = fx.setTrackSidechain(0, 1, 0, {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0}) &&
                   fx.setTrackSidechain(0, 3, 0, {model::BusKind::Track, 2, model::SidechainTap::PostFader, 0});
            fx.flushSidechainGraph();
        }
        REQUIRE(scOk);
    }
    REQUIRE(graph.trackWaveCount() == 2);

    PatternInstrument inst0;
    PatternInstrument inst1;
    PatternInstrument inst2;
    PatternInstrument inst3;
    inst0.fillConst(0.3f, 0.3f);
    inst1.fillConst(0.2f, 0.2f);
    inst2.fillConst(0.4f, 0.4f);
    inst3.fillConst(0.15f, 0.15f);

    for (int r = 0; r < 2; ++r)
    {
        rig->sources.setRackType(r, 0, engine::notes::TrackType::Plugin);
        rig->sources.setInstrument(r, 0, &inst0, false);
        rig->sources.setRackType(r, 1, engine::notes::TrackType::Plugin);
        rig->sources.setInstrument(r, 1, &inst1, false);
        rig->sources.setRackType(r, 2, engine::notes::TrackType::Plugin);
        rig->sources.setInstrument(r, 2, &inst2, false);
        rig->sources.setRackType(r, 3, engine::notes::TrackType::Plugin);
        rig->sources.setInstrument(r, 3, &inst3, false);
        for (int t = 0; t < 6; ++t)
        {
            engine::mix::StripParams sp{};
            sp.volume = 100u;
            rig->mixer.setStrip(r, t, sp, 0);
        }
    }
    rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);
    rig->mixer.setSidechainGraph(&graph);

    ScopedForkJoin sfj;
    TrackSlots slots;
    slots.attach(&rig->sources, &fx, &rig->mixer);
    slots.setForkJoin(&sfj.fj);
    slots.setSidechainGraph(&graph);
    slots.setFocusedRack(0);

    auto b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks{};
    const auto ctx = banktest::context();

    // 1. processSingleRack on focused rack (scene_ == focusedRack_): wave 0 forks, wave 1 runs inline.
    {
        const std::uint64_t forksBefore = sfj.fj.forks();
        const std::uint64_t skipsBefore = sfj.fj.skippedWorkers();
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            rig->mixer.beginTracks(*b);
            slots.processSingleRack(0, *b, 0b111111u, 1u << 4, 1u << 0, 1u << 2);
            graph.endBlock();
        }
        CHECK(sfj.fj.forks() == forksBefore + 1u);
        CHECK(sfj.fj.skippedWorkers() == skipsBefore + 1u);
        CHECK((b->activeTracks & 0b011111u) == 0b011111u);
    }

    // 2. processSingleRack on focused rack with helperMask == 0u (all waves inline, recordSkippedWorker).
    {
        const std::uint64_t forksBefore = sfj.fj.forks();
        const std::uint64_t skipsBefore = sfj.fj.skippedWorkers();
        const std::uint64_t waveCount = static_cast<std::uint64_t>(graph.trackWaveCount());
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            rig->mixer.beginTracks(*b);
            slots.processSingleRack(0, *b, 0b001111u, 0u, 0u, 0u);
            graph.endBlock();
        }
        CHECK(sfj.fj.forks() == forksBefore);
        CHECK(sfj.fj.skippedWorkers() == skipsBefore + waveCount);
    }

    // 3. processSingleRack on unfocused rack (scene_ != focusedRack_): takes flat else path; fork + inline variants.
    {
        const std::uint64_t forksBefore = sfj.fj.forks();
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            rig->mixer.beginTracks(*b);
            slots.processSingleRack(1, *b, 0b101111u, 0u, 0u, 0b1100u);
            graph.endBlock();
        }
        CHECK(sfj.fj.forks() == forksBefore + 1u);
        CHECK(b->activeTracks == 0u);
    }
    {
        const std::uint64_t skipsBefore = sfj.fj.skippedWorkers();
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            rig->mixer.beginTracks(*b);
            slots.processSingleRack(1, *b, 0b0001u, 0u, 0u, 0b1100u);
            graph.endBlock();
        }
        CHECK(sfj.fj.skippedWorkers() == skipsBefore + 1u);
        CHECK(b->activeTracks == 0u);
    }

    // 4. process() multi-wave sidechain path: both mixed-fork and helper == 0 inline paths.
    {
        const std::uint64_t forksBefore = sfj.fj.forks();
        const std::uint64_t skipsBefore = sfj.fj.skippedWorkers();
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            fx.fillHooks(hooks);
            slots.setScene(0);
            slots.setAwakeMask(0b111111u);
            slots.setKeepAlive(1u << 4);
            slots.setHelperTracks(1u << 2);
            slots.process(*b, hooks);
            graph.endBlock();
        }
        CHECK(sfj.fj.forks() == forksBefore + 1u);
        CHECK(sfj.fj.skippedWorkers() == skipsBefore + 1u);
        CHECK((b->activeTracks & 0b011111u) == 0b011111u);
    }
    {
        const std::uint64_t forksBefore = sfj.fj.forks();
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            fx.fillHooks(hooks);
            slots.setHelperTracks(0u);
            slots.process(*b, hooks);
            graph.endBlock();
        }
        CHECK(sfj.fj.forks() == forksBefore);
    }

    // 5. processMultiRack(rackHelperMask) with managedParallel FxSlotBank fork & focused multi-wave track traversal.
    {
        std::array<std::uint16_t, engine::kScenes> awake{};
        std::array<std::uint16_t, engine::kScenes> keepAlive{};
        std::array<std::uint16_t, engine::kScenes> ghost{};
        awake[0] = 0b101111u;
        awake[1] = 0b101111u;
        keepAlive[0] = 1u << 4;
        keepAlive[1] = 1u << 4;
        const std::uint64_t forksBefore = sfj.fj.forks();
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            fx.beginBlock(ctx, false);
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x3u, *b, awake, keepAlive, ghost, 0x2u);
            graph.endBlock();
        }
        CHECK(sfj.fj.forks() == forksBefore + 1u);
        CHECK((b->activeRacksMask & 0x3u) == 0x3u);
    }
    // processMultiRack(rackHelperMask) with delay tail (!fx.insertIdle) keeping silent track 5 active.
    {
        std::array<std::uint16_t, engine::kScenes> awake{};
        std::array<std::uint16_t, engine::kScenes> keepAlive{};
        std::array<std::uint16_t, engine::kScenes> ghost{};
        awake[0] = 1u << 5;
        awake[1] = 1u << 5;
        PatternInstrument impulse;
        impulse.fillConst(0.5f, 0.5f);
        rig->sources.setRackType(0, 5, engine::notes::TrackType::Plugin);
        rig->sources.setInstrument(0, 5, &impulse, false);
        rig->sources.setRackType(1, 5, engine::notes::TrackType::Plugin);
        rig->sources.setInstrument(1, 5, &impulse, false);
        {
            base::rt::ScopedRealtimeThread rt;
            fx.beginBlock(ctx, false);
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x3u, *b, awake, keepAlive, ghost, 0x2u);
        }
        impulse.active = false;
        REQUIRE_FALSE(fx.insertIdle(0, 5));
        {
            base::rt::ScopedRealtimeThread rt;
            fx.beginBlock(ctx, false);
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x3u, *b, awake, keepAlive, ghost, 0u);
        }
        CHECK((b->activeTracks & (1u << 5)) != 0u);
    }
}

TEST_CASE("cov2.trackslot.voice_pool_and_null_mixer: GlobalVoicePool solo/mix and mixer == nullptr paths",
          "[cov2][engine][trackslot][voicepool]")
{
    voicetest::TestBuffer sample(std::vector<float>(2048, 0.25f), std::vector<float>(2048, 0.25f));
    auto rig = notetest::makeRig();
    engine::voice::GlobalVoicePool pool;
    pool.prepare(voicetest::kRate, engine::kBlockFrames);
    rig->sources.setVoicePool(&pool);

    // Track 0: pool-only voice (on == false -> true).
    // Track 1: non-pool PatternInstrument + pool voice on the SAME track (on == true -> adds poolL/poolR).
    PatternInstrument overlay;
    overlay.fillConst(0.1f, 0.1f);
    rig->sources.setRackType(0, 1, engine::notes::TrackType::Plugin);
    rig->sources.setInstrument(0, 1, &overlay, false);
    rig->sources.setRackType(1, 0, engine::notes::TrackType::Sample);
    rig->sources.setRackType(1, 1, engine::notes::TrackType::Plugin);
    rig->sources.setInstrument(1, 1, &overlay, false);

    for (int r = 0; r < 2; ++r)
    {
        for (int t = 0; t < 2; ++t)
        {
            engine::mix::StripParams sp{};
            sp.volume = 100u;
            rig->mixer.setStrip(r, t, sp, 0);
        }
    }
    rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);

    auto retriggerAll = [&]() noexcept
    {
        pool.hardStop();
        const engine::voice::PlaybackParams pp{};
        const int s0 = pool.trigger(0, 0, 0, sample.get(), pp, 0.0f, 0, 1.0f);
        const int s1 = pool.trigger(0, 1, 0, sample.get(), pp, 0.0f, 0, 1.0f);
        const int s2 = pool.trigger(1, 0, 0, sample.get(), pp, 0.0f, 0, 1.0f);
        const int s3 = pool.trigger(1, 1, 0, sample.get(), pp, 0.0f, 0, 1.0f);
        return s0 >= 0 && s1 >= 0 && s2 >= 0 && s3 >= 0;
    };

    TrackSlots slots;
    slots.attach(&rig->sources, nullptr, &rig->mixer);
    slots.setVoicePool(&pool);
    slots.setFocusedRack(0);

    auto b = std::make_unique<engine::BlockBuffers>();
    engine::mix::Hooks hooks{};

    // 1. renderTrack via process() (track 2 must be awake so keepAlive keeps it active)
    {
        bool trigOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            trigOk = retriggerAll();
            slots.setScene(0);
            slots.setAwakeMask(0b0111u);
            slots.setKeepAlive(1u << 2);
            slots.process(*b, hooks);
        }
        REQUIRE(trigOk);
    }
    CHECK((b->activeTracks & 0b0111u) == 0b0111u);
    CHECK(b->track[0].l[10] > 0.1f);
    CHECK(b->track[1].l[10] > b->track[0].l[10]);

    // 2. renderSingleRackTrack via processSingleRack() (track 2 awake + keepAlive)
    {
        bool trigOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            trigOk = retriggerAll();
            rig->mixer.beginTracks(*b);
            slots.processSingleRack(0, *b, 0b0111u, 1u << 2, 0u, 0u);
        }
        REQUIRE(trigOk);
    }
    CHECK((b->activeTracks & 0b0111u) == 0b0111u);

    // 3. renderRackAllTracks via processMultiRack(rackHelperMask) (track 2 awake + keepAlive)
    std::array<std::uint16_t, engine::kScenes> awake{};
    std::array<std::uint16_t, engine::kScenes> keepAlive{};
    std::array<std::uint16_t, engine::kScenes> ghost{};
    awake[0] = 0b0111u;
    awake[1] = 0b0011u;
    keepAlive[0] = 1u << 2;
    {
        bool trigOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            trigOk = retriggerAll();
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x3u, *b, awake, keepAlive, ghost, 0u);
        }
        REQUIRE(trigOk);
    }
    CHECK((b->activeRacksMask & 0x3u) == 0x3u);

    // 4. renderSplitTrack via processMultiRack(trackCosts) + mixer == nullptr early returns
    ScopedForkJoin sfj;
    slots.setForkJoin(&sfj.fj);
    std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs{};
    costs[0][0] = 10u;
    costs[0][1] = 10u;
    costs[0][2] = 10u;
    {
        bool trigOk = false;
        {
            base::rt::ScopedRealtimeThread rt;
            trigOk = retriggerAll();
            rig->mixer.beginTracks(*b);
            slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
        }
        REQUIRE(trigOk);
    }
    CHECK((b->activeTracks & 0b0111u) == 0b0111u);

    // mixer == nullptr coverage across renderRackAllTracks and renderSplitTrack reduction.
    slots.attach(&rig->sources, nullptr, nullptr);
    {
        bool trigOk1 = false;
        bool trigOk2 = false;
        {
            base::rt::ScopedRealtimeThread rt;
            trigOk1 = retriggerAll();
            slots.processMultiRack(0x3u, *b, awake, keepAlive, ghost, 0u);
            trigOk2 = retriggerAll();
            slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
        }
        REQUIRE(trigOk1);
        REQUIRE(trigOk2);
    }
    CHECK(sfj.fj.forks() >= 2u);
}

TEST_CASE("cov2.trackslot.fx_and_split_tails: renderSplitTrack exercises non-idle FX tail and keepAlive",
          "[cov2][engine][trackslot][fx]")
{
    auto rig = notetest::makeRig();
    FxSlotBank fx;
    configureFxBank(fx);
    setDelayTail(fx, 0, 0);
    setDelayTail(fx, 0, 1);

    PatternInstrument impulse;
    impulse.fillConst(0.4f, 0.4f);
    rig->sources.setRackType(0, 0, engine::notes::TrackType::Plugin);
    rig->sources.setInstrument(0, 0, &impulse, false);
    rig->sources.setRackType(0, 1, engine::notes::TrackType::Plugin);
    rig->sources.setInstrument(0, 1, &impulse, false);
    for (int t = 0; t < 3; ++t)
    {
        engine::mix::StripParams sp{};
        sp.volume = 100u;
        rig->mixer.setStrip(0, t, sp, 0);
    }
    rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);

    ScopedForkJoin sfj;
    TrackSlots slots;
    slots.attach(&rig->sources, &fx, &rig->mixer);
    slots.setForkJoin(&sfj.fj);
    slots.setFocusedRack(0);

    auto b = std::make_unique<engine::BlockBuffers>();
    const auto ctx = banktest::context();
    std::array<std::uint16_t, engine::kScenes> awake{};
    std::array<std::uint16_t, engine::kScenes> keepAlive{};
    std::array<std::uint16_t, engine::kScenes> ghost{};
    std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs{};
    awake[0] = 0b0111u;
    keepAlive[0] = 1u << 2;
    costs[0][0] = 10u;
    costs[0][1] = 10u;
    costs[0][2] = 10u;

    // Prime delay tails with audio, then silence source so !on && !fx_->insertIdle triggers clear + on=true.
    {
        base::rt::ScopedRealtimeThread rt;
        fx.beginBlock(ctx, false);
        rig->mixer.beginTracks(*b);
        slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
    }
    impulse.active = false;
    REQUIRE_FALSE(fx.insertIdle(0, 0));
    {
        base::rt::ScopedRealtimeThread rt;
        fx.beginBlock(ctx, false);
        rig->mixer.beginTracks(*b);
        slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
    }
    CHECK((b->activeTracks & 0b0111u) == 0b0111u);

    // Exercise live ramp settlement in flat split reduction (tr.rampsIdle, tr.sendBRampIdle, !tr.muteSettled).
    engine::mix::StripParams changed{};
    changed.volume = 60u;
    changed.sendB = 90u;
    changed.mute = true;
    rig->mixer.setStrip(0, 0, changed, 0);
    {
        base::rt::ScopedRealtimeThread rt;
        fx.beginBlock(ctx, false);
        rig->mixer.beginTracks(*b);
        slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
    }
    CHECK(sfj.fj.forks() >= 3u);
}

// ============================================================================
// SidechainGraph.cpp — P1 Regressions & Deep Coverage
// ============================================================================

TEST_CASE("cov2.sidechain.reactivation: hasActiveEdges true -> false -> true clears prevValid_ with zero stale audio",
          "[cov2][engine][fx][sidechain][regression]")
{
    SidechainGraph graph;
    graph.clear();

    std::array<model::SidechainSource, kFxSlots> activeSources{};
    activeSources[static_cast<std::size_t>(insertSlot(2, 0))] = {model::BusKind::Track, 2,
                                                                 model::SidechainTap::PostFader, 0};
    std::array<model::SidechainSource, kFxSlots> emptySources{};

    graph.compile(activeSources);
    REQUIRE(graph.hasActiveEdges());
    REQUIRE(graph.usesPrevBlock(insertSlot(2, 0)));

    alignas(16) std::array<float, base::kBlockFrames> loud{};
    loud.fill(0.77f);
    alignas(16) std::array<float, base::kBlockFrames> fresh{};
    fresh.fill(0.33f);
    const float* keyL = nullptr;
    const float* keyR = nullptr;

    // Block 0 (active): publish 0.77f into bank 0, rotate to prevValid_ on endBlock().
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        graph.publishTrackTap(2, model::SidechainTap::PostFader, loud.data(), loud.data());
        graph.endBlock();
    }

    // Block 1 (active): verify N-1 really held 0.77f before deactivation.
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        graph.resolveKey(insertSlot(2, 0), keyL, keyR);
        graph.publishTrackTap(2, model::SidechainTap::PostFader, loud.data(), loud.data());
        graph.endBlock();
    }
    REQUIRE(keyL != nullptr);
    CHECK(keyL[0] == 0.77f);

    // Deactivate all edges -> hasActiveEdges transitions true -> false.
    graph.compile(emptySources);
    REQUIRE_FALSE(graph.hasActiveEdges());
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        graph.endBlock();
    }

    // Reactivate -> hasActiveEdges transitions false -> true.
    graph.compile(activeSources);
    REQUIRE(graph.hasActiveEdges());

    // First reactivated block MUST return silence (0.0f), never stale 0.77f from ring_.
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        graph.resolveKey(insertSlot(2, 0), keyL, keyR);
        graph.publishTrackTap(2, model::SidechainTap::PostFader, fresh.data(), fresh.data());
        graph.endBlock();
    }
    REQUIRE(keyL != nullptr);
    REQUIRE(keyR != nullptr);
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        CHECK(keyL[i] == 0.0f);
        CHECK(keyR[i] == 0.0f);
    }

    // Second reactivated block reads the freshly published 0.33f from N-1.
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        graph.resolveKey(insertSlot(2, 0), keyL, keyR);
        graph.endBlock();
    }
    REQUIRE(keyL != nullptr);
    CHECK(keyL[0] == 0.33f);
}

TEST_CASE("cov2.sidechain.focused_rack: setFocusedRack resyncs trackWaves and sparseUsePrevBlock while sparse active",
          "[cov2][engine][fx][sidechain][regression]")
{
    SidechainGraph graph;
    graph.clear();

    FxMap fxMap = emptyFxMap();
    fxMap[0][0] = 0;
    fxMap[0][1] = 1;
    fxMap[2][0] = 2;
    fxMap[2][1] = 3;
    fxMap[2][2] = 4;

    std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
    const int sR0T1 = sparseInsertSlot(1, 0);
    const int sR2T1 = sparseInsertSlot(3, 0);
    const int sR2T2 = sparseInsertSlot(4, 0);
    routes[static_cast<std::size_t>(sR0T1)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(sR2T1)] = {model::BusKind::Track, 2, 0, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(sR2T2)] = {model::BusKind::Track, 2, 1, model::SidechainTap::PostFader};

    graph.compileSparse(routes, fxMap, 0);
    REQUIRE(graph.isSparseCompiled());
    const std::uint64_t c0 = graph.compileCount();

    // PR-B7A P0-3 contract: ALL 16 racks sort their own trackWaves[r] intra-tier DAG in block N,
    // so same-rack forward edges keep usesPrevBlockSparse == false on EVERY rack regardless of focusedRack.
    CHECK_FALSE(graph.usesPrevBlockSparse(sR0T1));
    CHECK_FALSE(graph.usesPrevBlockSparse(sR2T1));
    CHECK_FALSE(graph.usesPrevBlockSparse(sR2T2));
    CHECK(waveOf(graph, false, 0) < waveOf(graph, false, 1));
    CHECK(graph.trackWaveCount(2) >= 3);

    // Same rack (including wrapped 16 -> 0) is a no-op.
    graph.setFocusedRack(0);
    graph.setFocusedRack(16);
    CHECK(graph.compileCount() == c0);

    // Switch focusedRack to 2 while sparse is active: BOTH Rack 0 and Rack 2 remain intra-tier N DAGs.
    graph.setFocusedRack(2);
    CHECK(graph.compileCount() == c0 + 1u);
    CHECK_FALSE(graph.usesPrevBlockSparse(sR0T1));
    CHECK_FALSE(graph.usesPrevBlockSparse(sR2T1));
    CHECK_FALSE(graph.usesPrevBlockSparse(sR2T2));
    CHECK(waveOf(graph, false, 0) < waveOf(graph, false, 1));
    CHECK(waveOf(graph, false, 1) < waveOf(graph, false, 2));

    // Logical resolveKey follows the newly focused rack (insertSlot(1,0) -> Rack 2 chain 3).
    alignas(16) std::array<float, base::kBlockFrames> tapR2T0{};
    tapR2T0.fill(0.42f);
    const float* keyL = nullptr;
    const float* keyR = nullptr;
    {
        {
            base::rt::ScopedRealtimeThread rt;
            graph.beginBlock();
            graph.publishTrackTap(2, 0, model::SidechainTap::PostFader, tapR2T0.data(), tapR2T0.data());
            graph.resolveKey(insertSlot(1, 0), keyL, keyR);
            graph.endBlock();
        }
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] == 0.42f);
    }

    // Wrapped 18 -> 2 is a no-op.
    graph.setFocusedRack(18);
    CHECK(graph.compileCount() == c0 + 1u);
}

TEST_CASE("cov2.sidechain.set_route_guards: rejects non-sparse active graph, partition mismatches, cycles and OOB",
          "[cov2][engine][fx][sidechain]")
{
    const SidechainGraph::RouteEndpoint t00{model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint t01{model::BusKind::Track, 0, 1, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint r0{model::BusKind::Rack, 0, 0, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint r1{model::BusKind::Rack, 1, 0, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint sA{model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint sB{model::BusKind::Send, 0, 1, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint m0{model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};
    const SidechainGraph::RouteEndpoint none{model::BusKind::None, 0, 0, model::SidechainTap::PostFader};

    // 1. Non-sparse graph with active edges MUST reject setRoute() and stay non-sparse.
    {
        SidechainGraph legacy;
        std::array<model::SidechainSource, kFxSlots> src{};
        src[static_cast<std::size_t>(insertSlot(1, 0))] = {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0};
        legacy.compile(src);
        REQUIRE_FALSE(legacy.isSparseCompiled());
        REQUIRE(legacy.hasActiveEdges());
        const std::uint64_t before = legacy.compileCount();

        CHECK_FALSE(legacy.setRoute(sparseInsertSlot(2, 0), t01, t00));
        CHECK_FALSE(legacy.isSparseCompiled());
        CHECK(legacy.compileCount() == before);

        // setFocusedRack on non-sparse mode does not recompile.
        legacy.setFocusedRack(3);
        CHECK(legacy.compileCount() == before);
    }

    // 2. Partition mismatches across all 5 physical slot ranges + OOB + invalid endpoints.
    {
        SidechainGraph g;
        g.clear();
        CHECK_FALSE(g.setRoute(-1, t00, t01));
        CHECK_FALSE(g.setRoute(kSparseFxSlots, t00, t01));
        CHECK_FALSE(g.setRoute(sparseInsertSlot(0, 0), r0, t01));   // Rack in Track range
        CHECK_FALSE(g.setRoute(sparseInsertSlot(0, 0), sA, t01));   // Send in Track range
        CHECK_FALSE(g.setRoute(sparseInsertSlot(0, 0), none, t01)); // None consumer
        CHECK_FALSE(g.setRoute(kSparseRackSlotBase, t00, t01));     // Track at slot >= 384
        CHECK_FALSE(g.setRoute(sparseRackSlot(0, 0), r1, t01));     // Wrong rack index for slot
        CHECK_FALSE(g.setRoute(sparseSendASlot(0), sB, t01));       // Send B in Send A range
        CHECK_FALSE(g.setRoute(sparseSendBSlot(0), sA, t01));       // Send A in Send B range
        CHECK_FALSE(g.setRoute(sparseMasterSlot(0), sA, t01));      // Send in Master range
        CHECK_FALSE(g.setRoute(sparseMasterSlot(0), m0, {model::BusKind::Send, 0, 2, model::SidechainTap::PostFader}));

        REQUIRE(g.setRoute(sparseInsertSlot(0, 0), t00, t01));
        CHECK(g.isSparseCompiled());
        REQUIRE(g.setRoute(sparseRackSlot(0, 0), r0, t00));
        REQUIRE(g.setRoute(sparseSendASlot(0), sA, r0));
        REQUIRE(g.setRoute(sparseSendBSlot(0), sB, sA));
        REQUIRE(g.setRoute(sparseMasterSlot(0), m0, sB));

        // Multi-hop cycle spanning all 4 BusKinds: m0 <- sB <- sA <- r0 <- t00 <- t01.
        CHECK(g.wouldCreateCycle(t01, m0));
        CHECK_FALSE(g.validateRoute(t01, m0));
        CHECK_FALSE(g.setRoute(sparseInsertSlot(1, 0), t01, m0));
        // Clearing an edge (source == None) is valid and does not create a cycle.
        CHECK_FALSE(g.wouldCreateCycle(t00, none));
        CHECK(g.validateRoute(t00, none));
        CHECK(g.setRoute(sparseInsertSlot(0, 0), t00, none));
    }
}

TEST_CASE("cov2.sidechain.compile_and_sparse: FxSlotState cycles, rack=-1, >64 track keys and ghostKeyMask",
          "[cov2][engine][fx][sidechain]")
{
    // 1. compile(FxSlotState): Track cycle, cross-rack Track, Rack cycle, Send upstream/self, Master self,
    // PreFader/PostInsert ghostKeyMask & ghostKeyRacksMask, Send B / Master subscriptions.
    {
        SidechainGraph g;
        FxSlotState st{};
        st.slot[static_cast<std::size_t>(insertSlot(0, 0))].sidechain = {model::BusKind::Track, 1,
                                                                         model::SidechainTap::PreFader, 0};
        st.slot[static_cast<std::size_t>(insertSlot(1, 0))].sidechain = {model::BusKind::Track, 0,
                                                                         model::SidechainTap::PostInsert, 0};
        st.slot[static_cast<std::size_t>(insertSlot(2, 0))].sidechain = {model::BusKind::Track, 0,
                                                                         model::SidechainTap::PostFader, 3};
        st.slot[static_cast<std::size_t>(rackSlot(2, 0))].sidechain = {model::BusKind::Rack, 3,
                                                                       model::SidechainTap::PreFader, -1};
        st.slot[static_cast<std::size_t>(rackSlot(3, 0))].sidechain = {model::BusKind::Rack, 2,
                                                                       model::SidechainTap::PostInsert, -1};
        st.slot[static_cast<std::size_t>(rackSlot(4, 0))].sidechain = {model::BusKind::Rack, 4,
                                                                       model::SidechainTap::PostFader, -1};
        st.slot[static_cast<std::size_t>(rackSlot(5, 0))].sidechain = {model::BusKind::Send, 1,
                                                                       model::SidechainTap::PostFader, -1};
        st.slot[static_cast<std::size_t>(sendASlot(0))].sidechain = {model::BusKind::Send, 1,
                                                                     model::SidechainTap::PostFader, -1};
        st.slot[static_cast<std::size_t>(sendBSlot(0))].sidechain = {model::BusKind::Send, 0,
                                                                     model::SidechainTap::PostFader, -1};
        st.slot[static_cast<std::size_t>(masterSlot(0))].sidechain = {model::BusKind::Master, 0,
                                                                      model::SidechainTap::PostFader, -1};
        st.slot[static_cast<std::size_t>(masterSlot(1))].sidechain = {model::BusKind::Send, 1,
                                                                      model::SidechainTap::PostFader, -1};

        g.compile(st);
        REQUIRE(g.hasActiveEdges());
        CHECK(g.usesPrevBlock(insertSlot(0, 0)));
        CHECK_FALSE(g.usesPrevBlock(insertSlot(1, 0)));
        CHECK(g.usesPrevBlock(insertSlot(2, 0)));
        CHECK(g.usesPrevBlock(rackSlot(2, 0)));
        CHECK_FALSE(g.usesPrevBlock(rackSlot(3, 0)));
        CHECK(g.usesPrevBlock(rackSlot(4, 0)));
        CHECK(g.usesPrevBlock(rackSlot(5, 0)));
        CHECK(g.usesPrevBlock(sendASlot(0)));
        CHECK_FALSE(g.usesPrevBlock(sendBSlot(0)));
        CHECK(g.usesPrevBlock(masterSlot(0)));
        CHECK_FALSE(g.usesPrevBlock(masterSlot(1)));
        CHECK(g.hasGhostKey(0, 0));
        CHECK(g.hasGhostKey(0, 1));
        CHECK((g.ghostKeyRacksMask() & (1u << 0)) != 0u);
        CHECK((g.ghostKeyRacksMask() & (1u << 2)) != 0u);
        CHECK((g.ghostKeyRacksMask() & (1u << 3)) != 0u);
        CHECK(g.hasSubscribedSendTap(0));
        CHECK(g.hasSubscribedSendTap(1));
        CHECK(g.hasSubscribedMasterTap());

        // Logical wouldCreateCycle / validateRoute across all 5 slot partitions + OOB.
        CHECK(g.wouldCreateCycle(insertSlot(0, 0), {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0}));
        CHECK(g.wouldCreateCycle(rackSlot(2, 0), {model::BusKind::Rack, 2, model::SidechainTap::PostFader, -1}));
        CHECK(g.wouldCreateCycle(sendASlot(0), {model::BusKind::Send, 0, model::SidechainTap::PostFader, -1}));
        CHECK(g.wouldCreateCycle(sendBSlot(0), {model::BusKind::Send, 1, model::SidechainTap::PostFader, -1}));
        CHECK(g.wouldCreateCycle(masterSlot(0), {model::BusKind::Master, 0, model::SidechainTap::PostFader, -1}));
        CHECK_FALSE(g.wouldCreateCycle(-1, {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0}));
        CHECK_FALSE(g.wouldCreateCycle(kFxSlots, {model::BusKind::Track, 0, model::SidechainTap::PostFader, 0}));
        CHECK(g.validateRoute(insertSlot(0, 0), {}));
    }

    // 2. compileSparse(SidechainSource[]) with rack == -1 across Insert / Rack / Send / Master default racks,
    // plus dynamic key allocation for an unmapped track (< 64 keys used).
    {
        SidechainGraph g;
        FxMap fxMap = emptyFxMap();
        fxMap[3][0] = 0; // chain 0 on Rack 3
        std::array<model::SidechainSource, kSparseFxSlots> src{};
        src[static_cast<std::size_t>(sparseInsertSlot(0, 0))] = {model::BusKind::Track, 5,
                                                                 model::SidechainTap::PreFader, -1};
        src[static_cast<std::size_t>(sparseRackSlot(6, 0))] = {model::BusKind::Track, 2,
                                                               model::SidechainTap::PostInsert, -1};
        src[static_cast<std::size_t>(sparseSendASlot(0))] = {model::BusKind::Track, 4, model::SidechainTap::PostFader,
                                                             -1};
        src[static_cast<std::size_t>(sparseMasterSlot(0))] = {model::BusKind::Master, 0, model::SidechainTap::PostFader,
                                                              -1};

        g.compileSparse(src, fxMap, 7);
        CHECK(g.hasSubscribedTrackTap(3, 5));
        CHECK(g.hasSubscribedTrackTap(6, 2));
        CHECK(g.hasSubscribedTrackTap(7, 4));
        CHECK(g.hasGhostKey(3, 5));
        CHECK(g.hasGhostKey(6, 2));
        CHECK_FALSE(g.hasGhostKey(7, 4));
        CHECK(g.trackKeyFor(3, 5) >= 0);
        CHECK(g.trackKeyFor(6, 2) >= 0);
        CHECK(g.trackKeyFor(7, 4) >= 0);
        CHECK(g.usesPrevBlockSparse(sparseMasterSlot(0)));

        const float* keyL = nullptr;
        const float* keyR = nullptr;
        g.resolveKey(insertSlot(0, 0), keyL, keyR);
        CHECK(keyL == nullptr);
        CHECK(keyR == nullptr);
        g.resolveKey(rackSlot(6, 0), keyL, keyR);
        REQUIRE(keyL != nullptr);
        g.resolveKey(sendASlot(0), keyL, keyR);
        REQUIRE(keyL != nullptr);
        g.resolveKey(masterSlot(0), keyL, keyR);
        REQUIRE(keyL != nullptr);
    }

    // 3. >128 track keys: saturate all 128 keys in fxMap, subscribe 129th track (Rack 8, Track 0) plus intra-rack
    // cycle, Rack cycle, Send/Master upstream edges, and invalid source endpoint.
    {
        SidechainGraph g;
        g.clear();
        FxMap fullMap = emptyFxMap();
        std::int8_t nextChain = 0;
        for (int r = 0; r < 8; ++r)
            for (int t = 0; t < base::kTracks; ++t)
                fullMap[static_cast<std::size_t>(r)][static_cast<std::size_t>(t)] = nextChain++;
        REQUIRE(static_cast<int>(static_cast<std::uint8_t>(nextChain)) == kMaxTrackChains);

        std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
        const int slot129 = sparseRackSlot(10, 0);
        routes[static_cast<std::size_t>(slot129)] = {model::BusKind::Track, 8, 0, model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseInsertSlot(0, 0))] = {model::BusKind::Track, 0, 0,
                                                                    model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseInsertSlot(1, 0))] = {model::BusKind::Track, 0, 2,
                                                                    model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseInsertSlot(2, 0))] = {model::BusKind::Track, 0, 1,
                                                                    model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseInsertSlot(3, 0))] = {model::BusKind::Rack, 5, 0,
                                                                    model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseRackSlot(5, 0))] = {model::BusKind::Rack, 6, 0,
                                                                  model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseRackSlot(6, 0))] = {model::BusKind::Rack, 5, 0,
                                                                  model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseRackSlot(7, 0))] = {model::BusKind::Rack, 7, 0,
                                                                  model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseRackSlot(8, 0))] = {model::BusKind::Master, 0, 0,
                                                                  model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseSendASlot(0))] = {model::BusKind::Send, 0, 1,
                                                                model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseSendBSlot(0))] = {model::BusKind::Master, 0, 0,
                                                                model::SidechainTap::PostFader};
        routes[static_cast<std::size_t>(sparseRackSlot(9, 0))] = {model::BusKind::Track, 16, 0,
                                                                  model::SidechainTap::PostFader};

        g.compileSparse(routes, fullMap, 0);
        CHECK(g.hasSubscribedTrackTap(8, 0));
        CHECK(g.trackKeyFor(8, 0) == -1);
        CHECK(g.usesPrevBlockSparse(sparseInsertSlot(0, 0)));
        CHECK(g.usesPrevBlockSparse(sparseInsertSlot(1, 0)));
        CHECK_FALSE(g.usesPrevBlockSparse(sparseInsertSlot(2, 0)));
        CHECK(g.usesPrevBlockSparse(sparseInsertSlot(3, 0)));
        CHECK(g.usesPrevBlockSparse(sparseRackSlot(5, 0)));
        CHECK_FALSE(g.usesPrevBlockSparse(sparseRackSlot(6, 0)));
        CHECK(g.usesPrevBlockSparse(sparseRackSlot(7, 0)));
        CHECK(g.usesPrevBlockSparse(sparseRackSlot(8, 0)));
        CHECK(g.usesPrevBlockSparse(sparseSendASlot(0)));
        CHECK(g.usesPrevBlockSparse(sparseSendBSlot(0)));

        alignas(16) std::array<float, base::kBlockFrames> buf{};
        buf.fill(0.55f);
        const float* keyL = nullptr;
        const float* keyR = nullptr;
        {
            base::rt::ScopedRealtimeThread rt;
            g.beginBlock();
            g.publishTrackTap(8, 0, model::SidechainTap::PostFader, buf.data(), buf.data());
            g.resolveKeySparse(slot129, keyL, keyR);
            g.endBlock();
        }
        REQUIRE(keyL != nullptr);
        CHECK(keyL[0] == 0.0f);
    }
}

TEST_CASE("cov2.sidechain.mute_publish_and_bounds: isSourceMuted across taps, publish*Tap guards and OOB helpers",
          "[cov2][engine][fx][sidechain]")
{
    SidechainGraph g;
    g.clear();

    FxMap fxMap = emptyFxMap();
    fxMap[0][0] = 0;
    fxMap[0][1] = 1;
    fxMap[0][2] = 2;
    fxMap[0][3] = 3;

    std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
    const int sPostTrack = sparseInsertSlot(1, 0);
    const int sPreTrack = sparseInsertSlot(2, 0);
    const int sPostInsTrack = sparseInsertSlot(3, 0);
    const int sPostRack = sparseRackSlot(1, 0);
    const int sPreRack = sparseRackSlot(2, 0);
    const int sPostSend = sparseMasterSlot(0);
    const int sPostMaster = sparseMasterSlot(1);

    routes[static_cast<std::size_t>(sPostTrack)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(sPreTrack)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PreFader};
    routes[static_cast<std::size_t>(sPostInsTrack)] = {model::BusKind::Track, 0, 0, model::SidechainTap::PostInsert};
    routes[static_cast<std::size_t>(sPostRack)] = {model::BusKind::Rack, 0, 0, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(sPreRack)] = {model::BusKind::Rack, 0, 0, model::SidechainTap::PreFader};
    routes[static_cast<std::size_t>(sPostSend)] = {model::BusKind::Send, 0, 0, model::SidechainTap::PostFader};
    routes[static_cast<std::size_t>(sPostMaster)] = {model::BusKind::Master, 0, 0, model::SidechainTap::PostFader};

    g.compileSparse(routes, fxMap, 0);

    std::array<std::uint16_t, base::kRacks> mutedTracks{};
    mutedTracks[0] = 1u << 0;
    g.setMutedMask(1u << 0, mutedTracks);

    alignas(16) std::array<float, base::kBlockFrames> vTrack{};
    alignas(16) std::array<float, base::kBlockFrames> vRack{};
    alignas(16) std::array<float, base::kBlockFrames> vSend{};
    alignas(16) std::array<float, base::kBlockFrames> vMaster{};
    vTrack.fill(0.5f);
    vRack.fill(0.6f);
    vSend.fill(0.7f);
    vMaster.fill(0.8f);

    const float* keyL = nullptr;
    const float* keyR = nullptr;
    {
        const float* postTrackL = nullptr;
        const float* preTrackL = nullptr;
        const float* postInsTrackL = nullptr;
        const float* postRackL = nullptr;
        const float* preRackL = nullptr;
        const float* postSendL = nullptr;
        const float* postMasterL = nullptr;
        const float* oobLogLoL = nullptr;
        const float* oobLogLoR = nullptr;
        const float* oobLogHiL = nullptr;
        const float* oobLogHiR = nullptr;
        const float* oobSpLoL = nullptr;
        const float* oobSpLoR = nullptr;
        const float* oobSpHiL = nullptr;
        const float* oobSpHiR = nullptr;
        const float* unusedR = nullptr;
        {
            base::rt::ScopedRealtimeThread rt;
            g.beginBlock();

            // Wrong-tap / OOB / unsubscribed publish calls are safe no-ops.
            g.publishTrackTap(-1, 0, model::SidechainTap::PostFader, vTrack.data(), vTrack.data());
            g.publishTrackTap(0, 15, model::SidechainTap::PostFader, vTrack.data(), vTrack.data());
            g.publishChainTap(-1, model::SidechainTap::PostFader, vTrack.data(), vTrack.data());
            g.publishChainTap(kMaxTrackChains, model::SidechainTap::PostFader, vTrack.data(), vTrack.data());
            g.publishChainTap(0, model::SidechainTap::PostFader, nullptr, nullptr);
            g.publishRackTap(-1, model::SidechainTap::PostFader, vRack.data(), vRack.data());
            g.publishRackTap(5, model::SidechainTap::PostFader, vRack.data(), vRack.data());
            g.publishRackTap(0, model::SidechainTap::PostInsert, vRack.data(), vRack.data());
            g.publishSendTap(2, model::SidechainTap::PostFader, vSend.data(), vSend.data());
            g.publishSendTap(1, model::SidechainTap::PostFader, vSend.data(), vSend.data());
            g.publishSendTap(0, model::SidechainTap::PreFader, vSend.data(), vSend.data());
            g.publishMasterTap(model::SidechainTap::PreFader, vMaster.data(), vMaster.data());

            // Valid publications across all 3 taps and all bus kinds.
            g.publishTrackTap(0, 0, model::SidechainTap::PostFader, vTrack.data(), vTrack.data());
            g.publishTrackTap(0, 0, model::SidechainTap::PreFader, vTrack.data(), vTrack.data());
            g.publishTrackTap(0, 0, model::SidechainTap::PostInsert, vTrack.data(), vTrack.data());
            g.publishRackTap(0, model::SidechainTap::PostFader, vRack.data(), vRack.data());
            g.publishRackTap(0, model::SidechainTap::PreFader, vRack.data(), vRack.data());
            g.publishSendTap(model::SidechainTap::PostFader, vSend.data(), vSend.data());
            g.publishMasterTap(model::SidechainTap::PostFader, vMaster.data(), vMaster.data());

            g.resolveKeySparse(sPostTrack, postTrackL, unusedR);
            g.resolveKeySparse(sPreTrack, preTrackL, unusedR);
            g.resolveKeySparse(sPostInsTrack, postInsTrackL, unusedR);
            g.resolveKeySparse(sPostRack, postRackL, unusedR);
            g.resolveKeySparse(sPreRack, preRackL, unusedR);
            g.resolveKeySparse(sPostSend, postSendL, unusedR);
            g.resolveKeySparse(sPostMaster, postMasterL, unusedR);

            g.resolveKey(-1, oobLogLoL, oobLogLoR);
            g.resolveKey(kFxSlots, oobLogHiL, oobLogHiR);
            g.resolveKeySparse(-1, oobSpLoL, oobSpLoR);
            g.resolveKeySparse(kSparseFxSlots, oobSpHiL, oobSpHiR);

            g.endBlock();
        }
        REQUIRE(postTrackL != nullptr);
        CHECK(postTrackL[0] == 0.0f);
        REQUIRE(preTrackL != nullptr);
        CHECK(preTrackL[0] == 0.5f);
        REQUIRE(postInsTrackL != nullptr);
        CHECK(postInsTrackL[0] == 0.5f);
        REQUIRE(postRackL != nullptr);
        CHECK(postRackL[0] == 0.0f);
        REQUIRE(preRackL != nullptr);
        CHECK(preRackL[0] == 0.6f);
        REQUIRE(postSendL != nullptr);
        CHECK(postSendL[0] == 0.7f);
        // Master <- Master is a self-edge (N-1), so block 0 resolves to silence and block 1 delivers 0.8f.
        REQUIRE(postMasterL != nullptr);
        CHECK(postMasterL[0] == 0.0f);
        CHECK(oobLogLoL == nullptr);
        CHECK(oobLogLoR == nullptr);
        CHECK(oobLogHiL == nullptr);
        CHECK(oobLogHiR == nullptr);
        CHECK(oobSpLoL == nullptr);
        CHECK(oobSpLoR == nullptr);
        CHECK(oobSpHiL == nullptr);
        CHECK(oobSpHiR == nullptr);
    }

    // Track muted without rack muted still mutes PostFader Track, leaves Rack live; Master self-edge reads block 0.
    g.setMutedMask(0u, mutedTracks);
    {
        const float* postTrackL = nullptr;
        const float* postRackL = nullptr;
        const float* postMasterL = nullptr;
        {
            base::rt::ScopedRealtimeThread rt;
            g.beginBlock();
            g.publishTrackTap(0, 0, model::SidechainTap::PostFader, vTrack.data(), vTrack.data());
            g.publishRackTap(0, model::SidechainTap::PostFader, vRack.data(), vRack.data());
            g.resolveKeySparse(sPostTrack, postTrackL, keyR);
            g.resolveKeySparse(sPostRack, postRackL, keyR);
            g.resolveKeySparse(sPostMaster, postMasterL, keyR);
            g.endBlock();
        }
        REQUIRE(postTrackL != nullptr);
        CHECK(postTrackL[0] == 0.0f);
        REQUIRE(postRackL != nullptr);
        CHECK(postRackL[0] == 0.6f);
        REQUIRE(postMasterL != nullptr);
        CHECK(postMasterL[0] == 0.8f);
        (void)keyL;
    }

    CHECK(SidechainGraph::trackKey(-1) == -1);
    CHECK(SidechainGraph::trackKey(SidechainGraph::kTrackKeys) == -1);
    CHECK(SidechainGraph::rackKey(-1) == -1);
    CHECK(SidechainGraph::rackKey(base::kRacks) == -1);
    CHECK(SidechainGraph::sendKey(-1) == -1);
    CHECK(SidechainGraph::sendKey(base::kSendBuses) == -1);
    CHECK(g.trackWave(-1) == 0u);
    CHECK(g.trackWave(g.trackWaveCount()) == 0u);
    CHECK(g.rackWave(-1) == 0u);
    CHECK(g.rackWave(g.rackWaveCount()) == 0u);
    CHECK(g.trackKeyFor(-1, 0) == -1);
    CHECK(g.trackKeyFor(0, base::kTracks) == -1);
    CHECK_FALSE(g.usesPrevBlock(-1));
    CHECK_FALSE(g.usesPrevBlock(kFxSlots));
    CHECK_FALSE(g.usesPrevBlockSparse(-1));
    CHECK_FALSE(g.usesPrevBlockSparse(kSparseFxSlots));
    CHECK_FALSE(g.slotSource(-1).isActive());
    CHECK_FALSE(g.slotSource(kFxSlots).isActive());
    CHECK(g.ghostKeyMask(-1) == 0u);
    CHECK_FALSE(g.hasGhostKey(-1, 0));
    CHECK_FALSE(g.hasSubscribedTrackTap(-1, 0));
    CHECK_FALSE(g.hasSubscribedRackTap(-1));
    CHECK_FALSE(g.hasSubscribedSendTap(base::kSendBuses));
}

// ============================================================================
// PR #160 L4 Mutation Killers (M-05, M-06)
// ============================================================================

TEST_CASE("cov4.l4.m05.trackslot.idle_subscribed_track_publishes_tap_not_silence_fallback", "[engine][cov4][l4]")
{
    auto rig = notetest::makeRig();
    auto b = std::make_unique<engine::BlockBuffers>();
    SidechainGraph graph;
    graph.clear();

    FxMap fxMap = emptyFxMap();
    fxMap[0][0] = 0;
    fxMap[0][1] = 1;
    fxMap[0][2] = 2;

    std::array<SidechainGraph::RouteEndpoint, kSparseFxSlots> routes{};
    // Focused Rack 0 Track 1 consumes Rack 0 Track 2 (idle, !awake, !rampBusy, scSub == true).
    const int slotFocusedSub = sparseInsertSlot(1, 0);
    routes[static_cast<std::size_t>(slotFocusedSub)] = {model::BusKind::Track, 0, 2, model::SidechainTap::PostFader};
    // Never-published upstream Master tap on Send A guarantees SidechainGraph resolves to silence_.data().
    const int slotNeverPublished = sparseSendASlot(0);
    routes[static_cast<std::size_t>(slotNeverPublished)] = {model::BusKind::Master, 0, 0,
                                                            model::SidechainTap::PostFader};

    graph.compileSparse(routes, fxMap, 0);
    REQUIRE(graph.hasSubscribedTrackTap(0, 2));
    REQUIRE_FALSE(graph.usesPrevBlockSparse(slotFocusedSub));
    REQUIRE(graph.usesPrevBlockSparse(slotNeverPublished));

    PatternInstrument inst0;
    PatternInstrument inst1;
    inst0.fillConst(0.25f, 0.25f);
    inst1.fillConst(0.35f, 0.35f);
    for (int t = 0; t < 2; ++t)
    {
        rig->sources.setRackType(0, t, engine::notes::TrackType::Plugin);
        engine::mix::StripParams sp{};
        sp.volume = 100u;
        rig->mixer.setStrip(0, t, sp, 0);
    }
    rig->sources.setInstrument(0, 0, &inst0, false);
    rig->sources.setInstrument(0, 1, &inst1, false);
    rig->mixer.prepare(voicetest::kRate, engine::kBlockFrames);
    rig->mixer.setSidechainGraph(&graph);
    REQUIRE_FALSE(rig->mixer.trackRampsBusy(0, 2));

    ScopedForkJoin sfj;
    TrackSlots slots;
    slots.attach(&rig->sources, nullptr, &rig->mixer);
    slots.setForkJoin(&sfj.fj);
    slots.setSidechainGraph(&graph);
    slots.setFocusedRack(0);

    std::array<std::uint16_t, engine::kScenes> awake{};
    std::array<std::uint16_t, engine::kScenes> keepAlive{};
    std::array<std::uint16_t, engine::kScenes> ghost{};
    std::array<std::array<std::uint16_t, engine::kTracks>, engine::kScenes> costs{};
    awake[0] = 0b0011u; // Track 2 stays idle (bit 2 == 0).
    costs[0][0] = 10u;  // Split Rack 0 across core (t0) and helper (t1).
    costs[0][1] = 10u;

    const float* keyL = nullptr;
    const float* keyR = nullptr;
    const float* silL = nullptr;
    const float* silR = nullptr;
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        rig->mixer.beginTracks(*b);
        slots.processMultiRack(0x1u, *b, awake, keepAlive, ghost, costs);
        graph.resolveKeySparse(slotFocusedSub, keyL, keyR);
        graph.resolveKeySparse(slotNeverPublished, silL, silR);
        graph.endBlock();
    }

    CHECK(sfj.fj.forks() >= 1u);
    REQUIRE(keyL != nullptr);
    REQUIRE(keyR != nullptr);
    REQUIRE(silL != nullptr);
    REQUIRE(silR != nullptr);
    CHECK(silL == silR);
    // If scSub at TrackSlot.cpp:686 is forced to false, idle Track 2 is omitted from splitNeedMasks,
    // renderSplitTrack never publishes curValid_ == true, and resolveKeySparse falls back to silence_.data().
    CHECK(keyL != silL);
    CHECK(keyR != silR);
    CHECK(keyL != keyR);
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        CHECK(keyL[i] == 0.0f);
        CHECK(keyR[i] == 0.0f);
    }
}

TEST_CASE("cov4.l4.m06.sidechain.midblock_recompile_clears_stale_prevValid", "[engine][cov4][l4]")
{
    SidechainGraph graph;
    graph.clear();

    std::array<model::SidechainSource, kFxSlots> activeSources{};
    activeSources[static_cast<std::size_t>(insertSlot(2, 0))] = {model::BusKind::Track, 2,
                                                                 model::SidechainTap::PostFader, 0};
    std::array<model::SidechainSource, kFxSlots> emptySources{};

    alignas(16) std::array<float, base::kBlockFrames> loud{};
    loud.fill(0.77f);
    const float* keyL = nullptr;
    const float* keyR = nullptr;

    // 1. Compile active self-edge (uses N-1).
    graph.compile(activeSources);
    REQUIRE(graph.hasActiveEdges());
    REQUIRE(graph.usesPrevBlock(insertSlot(2, 0)));

    // 2. Publish 0.77f into the source tap and rotate it into prevValid_.
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        graph.publishTrackTap(2, model::SidechainTap::PostFader, loud.data(), loud.data());
        graph.endBlock();
    }
    // Confirm 0.77f is live in N-1 prior to clearing edges.
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
        graph.resolveKey(insertSlot(2, 0), keyL, keyR);
        graph.publishTrackTap(2, model::SidechainTap::PostFader, loud.data(), loud.data());
        graph.endBlock();
    }
    REQUIRE(keyL != nullptr);
    REQUIRE(keyR != nullptr);
    CHECK(keyL[0] == 0.77f);
    CHECK(keyR[0] == 0.77f);

    // 3. Compile empty graph (hasActiveEdges transitions true -> false).
    graph.compile(emptySources);
    REQUIRE_FALSE(graph.hasActiveEdges());

    // 4. beginBlock() runs SidechainGraph.h:100-104 (must clear prevValid_ / curValid_ immediately).
    {
        base::rt::ScopedRealtimeThread rt;
        graph.beginBlock();
    }

    // 5. Mid-block recompile back to active with NO intervening beginBlock().
    graph.compile(activeSources);
    REQUIRE(graph.hasActiveEdges());
    REQUIRE(graph.usesPrevBlock(insertSlot(2, 0)));

    // 6. Resolving the key must return silence (0.0f), never stale 0.77f from ring_.
    keyL = nullptr;
    keyR = nullptr;
    {
        base::rt::ScopedRealtimeThread rt;
        graph.resolveKey(insertSlot(2, 0), keyL, keyR);
    }
    REQUIRE(keyL != nullptr);
    REQUIRE(keyR != nullptr);
    CHECK(keyL == keyR);
    for (int i = 0; i < base::kBlockFrames; ++i)
    {
        CHECK(keyL[i] == 0.0f);
        CHECK(keyR[i] == 0.0f);
    }
}
