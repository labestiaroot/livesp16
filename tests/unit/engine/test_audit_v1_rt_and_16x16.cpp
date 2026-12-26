// Wave 2B Audit v1 Regression Suite (Engine: RT Audio, Concurrency, DSP & 16x16 Multi-Rack):
//   - P1-01: SourceBank::reconcileFadeMasks() clears finished fade track/rack masks race-free across racks.
//   - P1-02: ForkJoin::run() never double-executes helper job when worker finishes & clears worker_ during teardown.
//   - P1-03: SoftLimiter, InputStage, and Threshold::firstAbove detect/scrub single NaN inside quiet blocks.
//   - P1-05: StripPlugModBus (busFxSlotFor) isolates Rack 0 Track 1 FX1 and Rack 1 Track 1 FX1 without collision.
//   - P1-06: LiveSampler::schedule preserves NoteEvent::rack == R when armed on Rack R > 0.
//   - P1-07: ScenePatternSwitcher::advance switchedRacksMask clears locks ONLY on switched Rack R, keeping Rack 0.
//   - P1-08: Sequencer::shouldFireStep combines LFO SeqStepProb AND ModMatrix/Motion SeqStepMute without dropping.
//   - P1-09: MotionPlayer evaluates per-track active patterns in both focused and background racks.
//   - P1-32: Sequencer::suppress_ / suppressNext_ per-rack isolation across live recorded hits.
//   - P2-11: SendA / SendB multi-rack additive modulation (LfoStage & MotionPlayer).
//   - P2-12: TrackModSink::liveValue01 per-rack envelope lookup after setFocusedRack.
//   - P2-13: Background-rack LFO step locks activate modulation even when base depth == 0.
//   - P2-15: FxStepLocks 3rd track insert unit (base::kTrackChainMax == 3).
//   - P2-16: publishFeed focusedTrackOriginPpq synced via both setFocusedTrack and router().setSelected.
#include "unit/engine/FxBankTestUtil.h"
#include "unit/engine/SeqRig.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/BlockBuffers.h"
#include "engine/BlockContext.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mix/Mixer.h"
#include "engine/mod/AmpEnvelopeParams.h"
#include "engine/mod/LfoStage.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"
#include "engine/mod/StripPluginMod.h"
#include "engine/notes/NoteEvent.h"
#include "engine/notes/NoteRouter.h"
#include "engine/parallel/ForkJoin.h"
#include "engine/seq/FxLocks.h"
#include "engine/seq/PatternData.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/seq/Sequencer.h"
#include "engine/sources/InstrumentSource.h"
#include "engine/sources/SourceBank.h"
#include "engine/taps/InputStage.h"
#include "engine/taps/LiveSampler.h"
#include "engine/taps/Threshold.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "model/Enums.h"
#include "model/Pattern.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <set>
#include <thread>
#include <vector>

namespace
{
constexpr int kFrames = base::kBlockFrames;
constexpr std::size_t kFramesU = static_cast<std::size_t>(base::kBlockFrames);

struct CountdownInstrument final : engine::sources::InstrumentSource
{
    explicit CountdownInstrument(int blocksToSound) noexcept : remaining_(blocksToSound) {}

    void push(const engine::notes::NoteEvent&) noexcept override {}
    void allNotesOff(int) noexcept override {}

    bool render(const engine::BlockContext&, float* l, float* r) noexcept override
    {
        const int cur = remaining_.load(std::memory_order_relaxed);
        if (cur <= 0)
            return false;
        for (int i = 0; i < kFrames; ++i)
        {
            l[static_cast<std::size_t>(i)] = 0.25f;
            r[static_cast<std::size_t>(i)] = 0.25f;
        }
        remaining_.store(cur - 1, std::memory_order_relaxed);
        return true;
    }

    bool sounding() const noexcept override { return remaining_.load(std::memory_order_relaxed) > 0; }

    void reset(int blocksToSound) noexcept { remaining_.store(blocksToSound, std::memory_order_relaxed); }

    std::atomic<int> remaining_{0};
};

struct RecordingModSink final : engine::mod::ParamStateSink
{
    struct Key
    {
        int rack = -1;
        int track = -1;
        params::ParamId dest = engine::mod::kNoDest;
    };

    std::vector<Key> keys;
    std::vector<engine::mod::ModValue> vals;

    bool modulate(int track, params::ParamId dest, const engine::mod::ModValue& v) noexcept override
    {
        return modulateRack(-1, track, dest, v);
    }

    void release(int track, params::ParamId dest) noexcept override { releaseRack(-1, track, dest); }

    bool modulateRack(int rack, int track, params::ParamId dest, const engine::mod::ModValue& v) noexcept override
    {
        for (std::size_t i = 0; i < keys.size(); ++i)
        {
            if (keys[i].rack == rack && keys[i].track == track && keys[i].dest == dest)
            {
                vals[i] = v;
                return true;
            }
        }
        keys.push_back({rack, track, dest});
        vals.push_back(v);
        return true;
    }

    void releaseRack(int rack, int track, params::ParamId dest) noexcept override
    {
        for (std::size_t i = 0; i < keys.size(); ++i)
        {
            if (keys[i].rack == rack && keys[i].track == track && keys[i].dest == dest)
            {
                keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(i));
                vals.erase(vals.begin() + static_cast<std::ptrdiff_t>(i));
                return;
            }
        }
    }

    bool isActive(int rack, int track, params::ParamId dest) const noexcept
    {
        for (const auto& k : keys)
            if (k.rack == rack && k.track == track && k.dest == dest)
                return true;
        return false;
    }

    engine::mod::ModValue valueOf(int rack, int track, params::ParamId dest) const noexcept
    {
        for (std::size_t i = 0; i < keys.size(); ++i)
            if (keys[i].rack == rack && keys[i].track == track && keys[i].dest == dest)
                return vals[i];
        return {};
    }
};

struct RawMotionBuilder
{
    engine::mod::MotionSet set{};
    std::vector<engine::mod::MotionLaneData> lanes;
    std::vector<std::vector<engine::mod::MotionPoint>> points;

    explicit RawMotionBuilder(int length = 16) { set.length = length; }

    void addLane(int track, params::ParamId dest, std::vector<engine::mod::MotionPoint> pts, bool stepped = false)
    {
        points.push_back(std::move(pts));
        engine::mod::MotionLaneData lane{};
        lane.track = static_cast<std::uint8_t>(track);
        lane.dest = dest;
        lane.stepped = stepped;
        lanes.push_back(lane);
    }

    const engine::mod::MotionSet* finish()
    {
        for (std::size_t i = 0; i < lanes.size(); ++i)
            lanes[i].points = points[i];
        set.lanes = lanes;
        return &set;
    }
};

engine::BlockContext makeBlockCtx(bool playing, double ppqStart, double ppqEnd = -1.0, bool started = false) noexcept
{
    engine::BlockContext ctx{};
    ctx.sampleRate = 44100.0;
    ctx.frames = kFrames;
    ctx.bpm = 120.0;
    ctx.playing = playing;
    ctx.startedThisBlock = started;
    ctx.ppqStart = ppqStart;
    ctx.ppqEnd = ppqEnd >= ppqStart ? ppqEnd : (ppqStart + (120.0 / (60.0 * 44100.0)) * kFrames);
    return ctx;
}

engine::BlockBuffers::Timing makeTiming(int scene, int pattern, double patternStartPpq, bool preCount = false) noexcept
{
    engine::BlockBuffers::Timing tm{};
    tm.scene = static_cast<std::uint8_t>(scene & (base::kScenes - 1));
    tm.pattern = static_cast<std::uint8_t>(pattern & (base::kPatterns - 1));
    tm.patternStartPpq = patternStartPpq;
    tm.preCount = preCount;
    return tm;
}

void stepEngineProcess(engine::Engine& eng) noexcept
{
    alignas(16) std::array<float, kFramesU> outL{};
    alignas(16) std::array<float, kFramesU> outR{};
    std::array<float*, 2> outPtrs{outL.data(), outR.data()};
    engine::AudioIO io{};
    io.out = outPtrs.data();
    io.numOut = 2;
    io.frames = kFrames;
    eng.process(io);
}
} // namespace

// ================================================================================================
// P1-01: SourceBank::reconcileFadeMasks() across concurrent multi-rack renders
// ================================================================================================

TEST_CASE("audit_v1.p1_01: SourceBank::reconcileFadeMasks clears finished fades across racks without data races",
          "[audit-v1][engine][sources][concurrency]")
{
    auto bank = std::make_unique<engine::sources::SourceBank>();
    bank->prepare(44100.0, kFrames);
    engine::BlockContext ctx = makeBlockCtx(true, 0.0);
    bank->setContext(&ctx);
    bank->setFocusedRack(0);

    CountdownInstrument keepAlive(10000);
    CountdownInstrument fadeR0T1(1);
    CountdownInstrument fadeR0T5(1);
    CountdownInstrument fadeR3T2(1);
    CountdownInstrument fadeR7T9(1);

    bank->setRackType(0, 0, engine::notes::TrackType::Plugin);
    bank->setRackType(0, 1, engine::notes::TrackType::Plugin);
    bank->setRackType(0, 5, engine::notes::TrackType::Plugin);
    bank->setRackType(3, 2, engine::notes::TrackType::Plugin);
    bank->setRackType(7, 9, engine::notes::TrackType::Plugin);
    bank->setInstrument(0, 0, &keepAlive, false);

    // Repeat concurrent fade-completion & reconciliation across 64 rounds (TSan-clean stress).
    for (int round = 0; round < 64; ++round)
    {
        fadeR0T1.reset(1);
        fadeR0T5.reset(1);
        fadeR3T2.reset(1);
        fadeR7T9.reset(1);

        bank->setInstrument(0, 1, &fadeR0T1, false);
        bank->setInstrument(0, 5, &fadeR0T5, false);
        bank->setInstrument(3, 2, &fadeR3T2, false);
        bank->setInstrument(7, 9, &fadeR7T9, false);

        // Detach with fade = true -> instruments move into fading_ slots; masks stay set.
        bank->setInstrument(0, 1, nullptr, true);
        bank->setInstrument(0, 5, nullptr, true);
        bank->setInstrument(3, 2, nullptr, true);
        bank->setInstrument(7, 9, nullptr, true);

        REQUIRE(bank->fadingInstruments(0, 1) == 1);
        REQUIRE(bank->fadingInstruments(0, 5) == 1);
        REQUIRE(bank->fadingInstruments(3, 2) == 1);
        REQUIRE(bank->fadingInstruments(7, 9) == 1);
        REQUIRE(bank->pluginTracksMask(0) == static_cast<std::uint16_t>((1u << 0) | (1u << 1) | (1u << 5)));
        REQUIRE(bank->pluginTracksMask(3) == static_cast<std::uint16_t>(1u << 2));
        REQUIRE(bank->pluginTracksMask(7) == static_cast<std::uint16_t>(1u << 9));
        REQUIRE(bank->pluginRacksMask() == static_cast<std::uint16_t>((1u << 0) | (1u << 3) | (1u << 7)));

        // Render disjoint tracks across the same rack (0) and distinct racks (3, 7) concurrently on two threads.
        std::thread helper(
            [&]()
            {
                alignas(16) std::array<float, kFramesU> l{};
                alignas(16) std::array<float, kFramesU> r{};
                (void)bank->render(0, 5, nullptr, 0, l.data(), r.data());
                (void)bank->render(7, 9, nullptr, 0, l.data(), r.data());
            });
        {
            alignas(16) std::array<float, kFramesU> l{};
            alignas(16) std::array<float, kFramesU> r{};
            (void)bank->render(0, 1, nullptr, 0, l.data(), r.data());
            (void)bank->render(3, 2, nullptr, 0, l.data(), r.data());
        }
        helper.join();

        // Post-join Core 1 reconciliation must clear finished fade bits and preserve active rack 0 track 0.
        bank->reconcileFadeMasks();

        CHECK(bank->fadingInstruments(0, 1) == 0);
        CHECK(bank->fadingInstruments(0, 5) == 0);
        CHECK(bank->fadingInstruments(3, 2) == 0);
        CHECK(bank->fadingInstruments(7, 9) == 0);
        CHECK(bank->pluginTracksMask(0) == static_cast<std::uint16_t>(1u << 0));
        CHECK(bank->pluginTracksMask(3) == 0u);
        CHECK(bank->pluginTracksMask(7) == 0u);
        CHECK(bank->pluginRacksMask() == static_cast<std::uint16_t>(1u << 0));
    }
}

// ================================================================================================
// P1-02: ForkJoin::run concurrent worker teardown (no double execution)
// ================================================================================================

TEST_CASE("audit_v1.p1_02: ForkJoin::run never double-executes helper job during concurrent stop teardown",
          "[audit-v1][engine][parallel][concurrency]")
{
    constexpr std::uint32_t kMaskA = 0x00FFu;
    constexpr std::uint32_t kMaskB = 0xFF00u;

    struct State
    {
        std::array<std::atomic<int>, 16> counts{};
        std::atomic<bool> helperEntered{false};
        int delayUs = 0;
    };

    auto job = [](void* raw, std::uint32_t mask) noexcept
    {
        auto* st = static_cast<State*>(raw);
        const bool isHelperOnly = (mask & kMaskB) != 0u && (mask & kMaskA) == 0u;
        if (isHelperOnly)
        {
            st->helperEntered.store(true, std::memory_order_release);
            if (st->delayUs > 0)
            {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(st->delayUs);
                while (std::chrono::steady_clock::now() < deadline)
                    std::this_thread::yield();
            }
        }
        for (int b = 0; b < 16; ++b)
        {
            if (((mask >> static_cast<unsigned>(b)) & 1u) != 0u)
                st->counts[static_cast<std::size_t>(b)].fetch_add(1, std::memory_order_relaxed);
        }
    };

    // Exercise tight races across immediate teardown, zero-work completion hand-off, short spin, and futex-sleep
    // windows so the narrow race between worker done_ store and hasWorker() clear is hit deterministically (M3).
    for (int iter = 0; iter < 1000; ++iter)
    {
        engine::parallel::ForkJoin fj;
        std::thread worker([&]() { fj.workerLoop(); });
        while (! fj.hasWorker())
            std::this_thread::yield();

        State st{};
        const int timingMode = iter % 5;
        st.delayUs = (timingMode == 1) ? 5 : ((timingMode == 2) ? 25 : 0);

        // Racing stopper thread triggers stop() right as the helper signals completion (with alternating
        // tight-spin, yield, and immediate hand-off schedules).
        std::thread stopper(
            [&]()
            {
                const int stopMode = iter % 3;
                if (stopMode == 0)
                {
                    while (! st.helperEntered.load(std::memory_order_acquire) && fj.hasWorker())
                    {
                    }
                }
                else if (stopMode == 1)
                {
                    while (! st.helperEntered.load(std::memory_order_acquire) && fj.hasWorker())
                        std::this_thread::yield();
                }
                fj.stop();
            });

        fj.run(job, &st, kMaskA, kMaskB);
        stopper.join();
        worker.join();

        for (int b = 0; b < 16; ++b)
        {
            INFO("iter=" << iter << " bit=" << b);
            CHECK(st.counts[static_cast<std::size_t>(b)].load(std::memory_order_relaxed) == 1);
        }
    }
}

// ================================================================================================
// P1-03: SoftLimiter, InputStage, and Threshold::firstAbove detect/scrub single NaN in quiet block
// ================================================================================================

TEST_CASE("audit_v1.p1_03: SoftLimiter, InputStage, and Threshold::firstAbove catch single NaN in quiet blocks",
          "[audit-v1][engine][dsp][nan]")
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();

    SECTION("SoftLimiter scrubs single NaN and +Inf inside a quiet (<= threshold) block")
    {
        engine::mix::SoftLimiter limiter;
        REQUIRE(limiter.threshold() > 0.5f);

        alignas(16) std::array<float, kFramesU> l{};
        alignas(16) std::array<float, kFramesU> r{};
        l.fill(0.1f);
        r.fill(-0.1f);
        l[17] = qnan;
        r[63] = qnan;
        r[0] = pinf;

        limiter.process(l.data(), r.data(), kFrames);

        for (std::size_t i = 0; i < kFramesU; ++i)
        {
            CHECK(std::isfinite(l[i]));
            CHECK(std::isfinite(r[i]));
        }
        CHECK(l[17] == 0.0f);
        CHECK(l[0] == Catch::Approx(0.1f));
        CHECK(r[0] == 0.0f);
        CHECK(r[63] == 0.0f);
        CHECK(r[10] == Catch::Approx(-0.1f));
    }

    SECTION("InputStage detects clip and scrubs single NaN when soft limiter is enabled")
    {
        engine::taps::InputStage stage;
        stage.setLimiter(true);

        alignas(16) std::array<float, kFramesU> rawIn{};
        rawIn.fill(0.12f);
        rawIn[23] = qnan;

        auto buffers = std::make_unique<engine::BlockBuffers>();
        buffers->inputs.fill(nullptr);
        buffers->inputs[0] = rawIn.data();

        stage.process(*buffers);

        CHECK(stage.clipped(0));
        CHECK(stage.clipped());
        REQUIRE(buffers->inputs[0] != nullptr);
        REQUIRE(buffers->inputs[0] != rawIn.data());
        for (std::size_t i = 0; i < kFramesU; ++i)
            CHECK(std::isfinite(buffers->inputs[0][i]));
        CHECK(buffers->inputs[0][23] == 0.0f);
        CHECK(buffers->inputs[0][0] == Catch::Approx(0.12f));
        CHECK(std::isfinite(stage.peak(0)));
        CHECK(stage.peak(0) == Catch::Approx(0.12f));

        // Even with limiter disabled, clip detection must still catch a single NaN in a quiet block.
        stage.setLimiter(false);
        buffers->inputs[0] = rawIn.data();
        stage.process(*buffers);
        CHECK(stage.clipped(0));
    }

    SECTION("Threshold::firstAbove reports exact index of single NaN or +Inf in quiet stereo block")
    {
        alignas(16) std::array<float, kFramesU> l{};
        alignas(16) std::array<float, kFramesU> r{};
        l.fill(0.05f);
        r.fill(0.05f);

        constexpr float kThr = 0.25f;
        CHECK(engine::taps::firstAbove(l.data(), r.data(), kFrames, kThr) == -1);

        l[37] = qnan;
        CHECK(engine::taps::firstAbove(l.data(), r.data(), kFrames, kThr) == 37);

        l[37] = 0.05f;
        r[51] = qnan;
        CHECK(engine::taps::firstAbove(l.data(), r.data(), kFrames, kThr) == 51);

        r[51] = 0.05f;
        l[12] = pinf;
        CHECK(engine::taps::firstAbove(l.data(), r.data(), kFrames, kThr) == 12);
    }
}

// ================================================================================================
// P1-05: StripPlugModBus (busFxSlotFor) per-rack isolation with zero collision/starvation
// ================================================================================================

TEST_CASE("audit_v1.p1_05: StripPlugModBus isolates Rack 0 Track 1 FX1 and Rack 1 Track 1 FX1",
          "[audit-v1][engine][mod][16x16]")
{
    const int track1Fx1 = engine::fxbank::insertSlot(1, 0);
    const int slotR0 = engine::mod::busFxSlotFor(0, track1Fx1);
    const int slotR1 = engine::mod::busFxSlotFor(1, track1Fx1);

    REQUIRE(slotR0 >= 0);
    REQUIRE(slotR1 >= 0);
    REQUIRE(slotR0 < engine::mod::kBusFxSlots);
    REQUIRE(slotR1 < engine::mod::kBusFxSlots);
    CHECK(slotR0 != slotR1);
    CHECK(engine::mod::busFxSlotFor(0, -1) == -1);
    CHECK(engine::mod::busFxSlotFor(0, base::kTotalFxChainSlots) == -1);
    CHECK(engine::mod::busFxSlotFor(-1, 0) == -1);
    CHECK(engine::mod::busFxSlotFor(base::kScenes, 0) == -1);
    CHECK(engine::mod::busFxSlotFor(99, 0) == -1);

    // Exhaustive bijection check: all 16 scenes x 48 track insert slots are pairwise disjoint
    // and never collide with global Rack/Send/Master slots (48..102).
    std::set<int> usedSlots;
    for (int s = 0; s < base::kScenes; ++s)
    {
        for (int ls = 0; ls < engine::mod::kBusTrackInsertSlots; ++ls)
        {
            const int mapped = engine::mod::busFxSlotFor(s, ls);
            REQUIRE(mapped >= 0);
            REQUIRE(mapped < engine::mod::kBusFxSlots);
            CHECK(usedSlots.insert(mapped).second);
        }
    }
    for (int ls = engine::mod::kBusTrackInsertSlots; ls < base::kTotalFxChainSlots; ++ls)
    {
        const int g0 = engine::mod::busFxSlotFor(0, ls);
        const int g7 = engine::mod::busFxSlotFor(7, ls);
        CHECK(g0 == ls);
        CHECK(g7 == ls);
        CHECK(usedSlots.insert(g0).second);
    }

    auto bus = std::make_unique<engine::mod::StripPlugModBus>();

    // Flood Rack 0 Track 1 FX1 to SPSC queue saturation -> must never starve or collide with Rack 1 Track 1 FX1.
    engine::mod::StripPlugMod evR0{};
    evR0.clapId = 1001u;
    evR0.value01 = 0.25f;
    evR0.kind = engine::mod::StripPlugKind::Mod;
    evR0.scope = engine::mod::StripPlugScope::FxSlot;
    evR0.scene = 0u;
    evR0.track = 1u;
    evR0.fxSlot = static_cast<std::uint16_t>(slotR0);

    int pushedR0 = 0;
    for (int i = 0; i < 32; ++i)
    {
        evR0.clapId = static_cast<std::uint32_t>(1000 + i);
        if (bus->pushFx(slotR0, evR0))
            ++pushedR0;
    }
    REQUIRE(pushedR0 == 16); // queue capacity is 16

    engine::mod::StripPlugMod evR1{};
    evR1.clapId = 2002u;
    evR1.value01 = 0.75f;
    evR1.kind = engine::mod::StripPlugKind::Mod;
    evR1.scope = engine::mod::StripPlugScope::FxSlot;
    evR1.scene = 1u;
    evR1.track = 1u;
    evR1.fxSlot = static_cast<std::uint16_t>(slotR1);
    REQUIRE(bus->pushFx(slotR1, evR1));

    CHECK(bus->hasFx(slotR0));
    CHECK(bus->hasFx(slotR1));
    CHECK(bus->targetSceneFx(slotR0) == 0u);
    CHECK(bus->targetSceneFx(slotR1) == 1u);

    // Popping Rack 1 returns only Rack 1's event and leaves Rack 0 intact.
    engine::mod::StripPlugMod out{};
    REQUIRE(bus->popFx(slotR1, out));
    CHECK(out.scene == 1u);
    CHECK(out.clapId == 2002u);
    CHECK(out.value01 == Catch::Approx(0.75f));
    CHECK_FALSE(bus->hasFx(slotR1));
    CHECK(bus->hasFx(slotR0));

    int poppedR0 = 0;
    while (bus->popFx(slotR0, out))
    {
        CHECK(out.scene == 0u);
        CHECK(out.value01 == Catch::Approx(0.25f));
        ++poppedR0;
    }
    CHECK(poppedR0 == 16);
}

// ================================================================================================
// P1-06: LiveSampler::schedule preserves NoteEvent::rack == R when armed on Rack R > 0
// ================================================================================================

TEST_CASE("audit_v1.p1_06: LiveSampler::schedule preserves NoteEvent::rack when armed on non-zero rack",
          "[audit-v1][engine][taps][16x16]")
{
    constexpr int kTargetRack = 5;
    constexpr int kTargetTrack = 3;

    engine::taps::LiveSampler sampler;
    sampler.prepare(44100.0);
    sampler.setMode(true);
    sampler.setLoopAfterRec(true);
    sampler.setLengthIndex(0); // 0.25 beats
    sampler.arm(kTargetRack, kTargetTrack);

    REQUIRE(sampler.state() == engine::taps::LiveState::Armed);
    CHECK(sampler.scene() == kTargetRack);
    CHECK(sampler.take().rack == static_cast<std::uint8_t>(kTargetRack));
    CHECK(sampler.take().track == static_cast<std::uint8_t>(kTargetTrack));

    engine::notes::NoteRouter router;
    router.prepare();

    const engine::BlockContext ctx = makeBlockCtx(true, 0.0);
    sampler.schedule(ctx, 0, 0, 0, &router, nullptr);
    REQUIRE(sampler.state() == engine::taps::LiveState::Recording);
    const std::int64_t endHead = sampler.take().start + sampler.take().length;
    REQUIRE(sampler.take().length > 0);

    sampler.afterWrite(endHead, nullptr);
    REQUIRE(sampler.state() == engine::taps::LiveState::Done);

    sampler.takeReady(kTargetTrack, sampler.seq());
    REQUIRE(sampler.state() == engine::taps::LiveState::LoopPending);

    sampler.schedule(ctx, 7, endHead, 0, &router, nullptr);
    REQUIRE(sampler.state() == engine::taps::LiveState::Looping);

    const auto pending = router.pendingEvents();
    REQUIRE(pending.size() == 1u);
    CHECK(pending[0].rack == static_cast<std::uint8_t>(kTargetRack));
    CHECK(pending[0].track == static_cast<std::uint8_t>(kTargetTrack));
    CHECK(pending[0].kind == engine::notes::NoteKind::On);
    CHECK(pending[0].source == engine::notes::NoteSource::Sequencer);
    CHECK(pending[0].frame == 7u);
}

// ================================================================================================
// P1-07: ScenePatternSwitcher::advance switchedRacksMask clears locks ONLY on switched Rack R
// ================================================================================================

TEST_CASE("audit_v1.p1_07: ScenePatternSwitcher switchedRacksMask clears locks only on switched rack",
          "[audit-v1][engine][seq][16x16]")
{
    SECTION("ScenePatternSwitcher::advance populates exact switchedRacksMask for Scene, Track, and Global scopes")
    {
        engine::seq::ScenePatternSwitcher sw;
        sw.reset();
        sw.setUnit(engine::seq::SwitchUnit::Off);

        engine::BlockBuffers::Timing tm{};
        const engine::BlockContext ctx = makeBlockCtx(true, 0.0);

        sw.requestForScope(model::PatternScope::Scene, 3, 0, 2);
        const auto rScene = sw.advance(ctx, tm);
        CHECK(rScene.switched);
        CHECK(rScene.switchedRacksMask == static_cast<std::uint16_t>(1u << 3));
        CHECK((rScene.switchedRacksMask & 1u) == 0u);
        CHECK(sw.activePatternFor(3, 0) == 2u);
        CHECK(sw.activePatternFor(0, 0) == 0u);

        sw.requestForScope(model::PatternScope::Track, 6, 4, 1);
        const auto rTrack = sw.advance(makeBlockCtx(true, 0.1), tm);
        CHECK(rTrack.switched);
        CHECK(rTrack.switchedRacksMask == static_cast<std::uint16_t>(1u << 6));
        CHECK((rTrack.switchedRacksMask & 1u) == 0u);
        CHECK(sw.activePatternFor(6, 4) == 1u);

        sw.requestForScope(model::PatternScope::Global, 0, 0, 3);
        const auto rGlobal = sw.advance(makeBlockCtx(true, 0.2), tm);
        CHECK(rGlobal.switched);
        CHECK(rGlobal.switchedRacksMask == 0xFFFFu);
    }

    SECTION("Engine scoped switch on Rack 3 clears Rack 3 FX locks while preserving Rack 0 FX locks")
    {
        auto eng = std::make_unique<engine::Engine>();
        eng->prepare(engine::EngineConfig{});
        REQUIRE_FALSE(eng->fx().types(fx::SlotKind::Insert).empty());

        constexpr int kType = 0;
        REQUIRE(eng->fx().setTrackType(0, 0, 0, kType));
        REQUIRE(eng->fx().setTrackKnob(0, 0, 0, kType, 0, 0.20f));
        REQUIRE(eng->fx().setTrackType(3, 0, 0, kType));
        REQUIRE(eng->fx().setTrackKnob(3, 0, 0, kType, 0, 0.20f));

        engine::fxbank::FxStepLocks holdLock{};
        holdLock.type[0] = static_cast<std::int8_t>(kType);
        holdLock.mask[0] = 1u;
        holdLock.value[0][0] = 0.85f;
        holdLock.change[0][0] = static_cast<std::uint8_t>(model::LockChange::Hold);

        eng->fx().applyTrackStepLocks(0, 0, holdLock);
        eng->fx().applyTrackStepLocks(3, 0, holdLock);
        REQUIRE(eng->fx().lockMaskTrack(0, 0, 0) == 1u);
        REQUIRE(eng->fx().lockMaskTrack(3, 0, 0) == 1u);
        REQUIRE(eng->fx().effectiveTrack(0, 0, 0, 0) == Catch::Approx(0.85f));
        REQUIRE(eng->fx().effectiveTrack(3, 0, 0, 0) == Catch::Approx(0.85f));

        eng->transport().command(engine::TransportCmd{engine::TransportCmd::Play, 0.0});
        eng->switcher().setUnit(engine::seq::SwitchUnit::Off);
        eng->switcher().requestForScope(model::PatternScope::Scene, 3, 0, 1);
        eng->processBlock();

        // Rack 3 switched -> locks cleared back to stored base 0.20f.
        CHECK(eng->fx().lockMaskTrack(3, 0, 0) == 0u);
        CHECK(eng->fx().effectiveTrack(3, 0, 0, 0) == Catch::Approx(0.20f));
        // Rack 0 did NOT switch -> held lock preserved at 0.85f.
        CHECK(eng->fx().lockMaskTrack(0, 0, 0) == 1u);
        CHECK(eng->fx().effectiveTrack(0, 0, 0, 0) == Catch::Approx(0.85f));
    }
}

// ================================================================================================
// P1-08: Sequencer::shouldFireStep combines LFO SeqStepProb AND ModMatrix/Motion SeqStepMute
// ================================================================================================

TEST_CASE("audit_v1.p1_08: Sequencer::shouldFireStep combines LFO SeqStepProb and ModMatrix SeqStepMute",
          "[audit-v1][engine][seq][mod]")
{
    auto runScenario = [](bool enableLfoProbBoost, bool enableMatrixMute, bool enableMatrixProbBoost,
                          std::uint8_t baseProb) -> int
    {
        seqtest::Rig rig;
        auto lfos = std::make_unique<engine::mod::LfoStage>();
        lfos->prepare(44100.0);
        engine::mod::ModMatrix matrix;
        matrix.prepare();
        rig.seq.attachModulation(lfos.get(), &matrix);

        model::Pattern p = seqtest::pattern(16, 0, {0});
        p.stepExtras.trackProb[0] = baseProb;
        rig.setPattern(0, 0, p);

        if (enableLfoProbBoost)
        {
            engine::mod::LfoParams lp{};
            lp.shape = engine::mod::LfoShape::Square; // unsmoothed: +1.0f on block 0
            lp.speed = 0.0f;
            lp.phase = 0;
            lp.mode = model::LfoTriggerMode::Free;
            lp.targets[0].dest = params::ParamId::SeqStepProb;
            lp.targets[0].depth = 100; // +100% probability delta
            lp.targets[0].kind = engine::mod::LfoTargetKind::Catalogue;
            lfos->setParams(0, 0, lp);
        }
        if (enableMatrixProbBoost)
        {
            matrix.set(0, params::ParamId::SeqStepProb, engine::mod::ModSource::Motion, engine::mod::ModKind::Offset,
                       0.60f); // +60% probability delta
        }
        if (enableMatrixMute)
        {
            matrix.set(0, params::ParamId::SeqStepMute, engine::mod::ModSource::Motion, engine::mod::ModKind::Override,
                       1.0f);
        }

        rig.clock.play(0.0);
        const auto ctx = rig.clock.next();
        rig.timing.preCount = false;
        rig.sw.process(ctx, rig.timing, rig.transport, rig.mixer, rig.switchEvents);
        lfos->prepareSeqModBlock(ctx, 0xFFFFu);
        rig.seq.collect(ctx, rig.timing, rig.router);
        int onCount = 0;
        for (const auto& e : rig.router.pendingEvents())
        {
            if (e.kind == engine::notes::NoteKind::On && e.track == 0)
                ++onCount;
        }
        rig.router.process();
        return onCount;
    };

    // Base prob 0% without modulation never fires.
    CHECK(runScenario(false, false, false, 0) == 0);
    // LFO SeqStepProb (+100%) lifts base prob 0% -> 100%, so step 0 fires.
    CHECK(runScenario(true, false, false, 0) == 1);
    // LFO SeqStepProb (+100%) combined with ModMatrix/Motion SeqStepMute override -> mute is NOT dropped!
    CHECK(runScenario(true, true, false, 0) == 0);
    // ModMatrix SeqStepProb (+60%) + LFO SeqStepProb (+100%) on base 0% fires without dropping either.
    CHECK(runScenario(true, false, true, 0) == 1);
}

// ================================================================================================
// P1-09: MotionPlayer per-track active patterns in both focused and background racks
// ================================================================================================

TEST_CASE("audit_v1.p1_09: MotionPlayer evaluates per-track active patterns in focused and background racks",
          "[audit-v1][engine][mod][motion][16x16]")
{
    engine::mod::MotionPlayer player;
    engine::mod::ModMatrix matrix;
    matrix.prepare();
    engine::fxbank::FxSlotBank fx;
    RecordingModSink sink;

    RawMotionBuilder patA(16);
    patA.addLane(0, params::ParamId::TrackVolume, {{0.0f, 0.20f}});
    patA.addLane(5, params::ParamId::TrackVolume, {{0.0f, 0.30f}});
    const engine::mod::MotionSet* setA = patA.finish();

    RawMotionBuilder patB(16);
    patB.addLane(0, params::ParamId::TrackVolume, {{0.0f, 0.80f}});
    patB.addLane(5, params::ParamId::TrackVolume, {{0.0f, 0.90f}});
    const engine::mod::MotionSet* setB = patB.finish();

    // Install Pattern A (0) and Pattern B (1) on both Rack 0 (focused) and Rack 2 (background).
    player.install(0, 0, setA);
    player.install(0, 1, setB);
    player.install(2, 0, setA);
    player.install(2, 1, setB);

    const engine::BlockContext ctx = makeBlockCtx(true, 0.0);
    const engine::BlockBuffers::Timing tm = makeTiming(0, 0, 0.0);

    // Focused Rack 0: track 0 on pattern 0 (A), track 5 on pattern 1 (B).
    std::array<std::uint8_t, base::kTracks> focusedTrackPats{};
    focusedTrackPats.fill(0u);
    focusedTrackPats[5] = 1u;
    player.process(ctx, tm, matrix, nullptr, &focusedTrackPats);

    CHECK(matrix.contribution(0, params::ParamId::TrackVolume, engine::mod::ModSource::Motion) == Catch::Approx(0.20f));
    CHECK(matrix.contribution(5, params::ParamId::TrackVolume, engine::mod::ModSource::Motion) == Catch::Approx(0.90f));

    // Background Rack 2: track 0 on pattern 0 (A), track 5 on pattern 1 (B).
    std::array<std::array<std::uint8_t, base::kTracks>, base::kScenes> bgTrackPats{};
    for (auto& row : bgTrackPats)
        row.fill(0u);
    bgTrackPats[2][5] = 1u;
    std::array<const double*, base::kScenes> origins{};
    origins.fill(nullptr);

    player.processBackgroundRacks(ctx, tm, 0, 0xFFFFu, bgTrackPats, origins, fx, sink);

    CHECK(sink.isActive(2, 0, params::ParamId::TrackVolume));
    CHECK(sink.isActive(2, 5, params::ParamId::TrackVolume));
    CHECK(sink.valueOf(2, 0, params::ParamId::TrackVolume).override01 == Catch::Approx(0.20f));
    CHECK(sink.valueOf(2, 5, params::ParamId::TrackVolume).override01 == Catch::Approx(0.90f));
}

// ================================================================================================
// P1-32: Sequencer::suppress_ / suppressNext_ per-rack isolation
// ================================================================================================

TEST_CASE("audit_v1.p1_32: Sequencer suppress_ and suppressNext_ are isolated per rack",
          "[audit-v1][engine][seq][16x16]")
{
    seqtest::Rig rig;
    rig.seq.setConcurrentRacks(true);
    rig.seq.setRecordArmed(true);
    rig.seq.setRecordQuantize(model::QuantizeUnit::Step);

    model::Pattern emptyPat;
    emptyPat.length = 16;
    rig.setPattern(0, 0, emptyPat);

    // Rack 1 and Rack 2 both trigger Track 3 on Step 0 (PPQ 0.0 / 4.0) and Step 1 (PPQ 0.25).
    const model::Pattern pat = seqtest::pattern(16, 3, {0, 1});
    rig.setPattern(1, 0, pat);
    rig.setPattern(2, 0, pat);

    rig.clock.play(0.0);

    // Advance into pass 0 just past midpoint 0.125 (before Step 1 at PPQ 0.25).
    while (rig.clock.ppqAt(rig.clock.block) < 0.16)
        rig.step();
    rig.hits.clear();

    // Live recorded hit on Rack 2 Track 3 quantizes forward onto Step 1 -> sets suppress_[2][3] bit 1 ONLY.
    engine::notes::NoteEvent liveHit{};
    liveHit.rack = 2u;
    liveHit.track = 3u;
    liveHit.velocity = 100u;
    liveHit.kind = engine::notes::NoteKind::On;
    liveHit.source = engine::notes::NoteSource::Pad;
    liveHit.frame = 0u;
    rig.seq.onLiveHit(liveHit, false);

    CHECK((rig.seq.recordedThisPass(2, 3) & (std::uint64_t{1} << 1)) != 0u);
    CHECK(rig.seq.recordedThisPass(1, 3) == 0u);

    // Advance past Step 1 (PPQ 0.25): Rack 2 Track 3 is suppressed, Rack 1 Track 3 still fires!
    rig.runUntilPpq(0.35);
    int r1Step1Hits = 0;
    int r2Step1Hits = 0;
    for (const auto& h : rig.hits)
    {
        if (h.e.kind == engine::notes::NoteKind::On && h.e.source == engine::notes::NoteSource::Sequencer &&
            h.e.track == 3u)
        {
            if (h.e.rack == 1u)
                ++r1Step1Hits;
            else if (h.e.rack == 2u)
                ++r2Step1Hits;
        }
    }
    CHECK(r1Step1Hits == 1);
    CHECK(r2Step1Hits == 0);

    // Test suppressNext_ across wrap: advance to PPQ >= 3.90 (closer to wrapped Step 0 at 4.0 than Step 15 at 3.75).
    rig.runUntilPpq(3.90);
    rig.hits.clear();

    rig.seq.onLiveHit(liveHit, false);
    CHECK((rig.seq.recordedThisPass(2, 3) & std::uint64_t{1}) != 0u);
    CHECK(rig.seq.recordedThisPass(1, 3) == 0u);

    // Advance into pass 1 past Step 0 (PPQ 4.0): Rack 2 Track 3 Step 0 suppressed, Rack 1 Track 3 Step 0 fires!
    rig.runUntilPpq(4.10);
    int r1WrapHits = 0;
    int r2WrapHits = 0;
    for (const auto& h : rig.hits)
    {
        if (h.e.kind == engine::notes::NoteKind::On && h.e.source == engine::notes::NoteSource::Sequencer &&
            h.e.track == 3u)
        {
            if (h.e.rack == 1u)
                ++r1WrapHits;
            else if (h.e.rack == 2u)
                ++r2WrapHits;
        }
    }
    CHECK(r1WrapHits == 1);
    CHECK(r2WrapHits == 0);
}

TEST_CASE("audit_v1.m5: polymetric rack wraps never clear another rack's live-record suppression",
          "[audit-v1][engine][seq][16x16]")
{
    seqtest::Rig rig;
    rig.seq.setConcurrentRacks(true);
    rig.seq.setRecordArmed(true);
    rig.seq.setRecordQuantize(model::QuantizeUnit::Step);

    // Rack 0 and Rack 1 have length 4 (1.0 PPQ/pass -> wrap at PPQ 1.0, 2.0, 3.0 across passes 0..3).
    // Rack 2 has length 16 (4.0 PPQ/pass -> stays on pass 0 across PPQ 0.0..3.99) with Track 3 triggers at
    // steps 0, 4 (PPQ 1.0), 8 (PPQ 2.0), and 12 (PPQ 3.0).
    const model::Pattern shortPat = seqtest::pattern(4, 3, {0});
    const model::Pattern longPat = seqtest::pattern(16, 3, {0, 4, 8, 12});
    rig.setPattern(0, 0, shortPat);
    rig.setPattern(1, 0, shortPat);
    rig.setPattern(2, 0, longPat);

    rig.clock.play(0.0);

    engine::notes::NoteEvent liveHit{};
    liveHit.rack = 2u;
    liveHit.track = 3u;
    liveHit.velocity = 110u;
    liveHit.kind = engine::notes::NoteKind::On;
    liveHit.source = engine::notes::NoteSource::Pad;
    liveHit.frame = 0u;

    // Pass 0 -> 1 wrap of Rack 0/1 at PPQ 1.0: record a live hit on Rack 2 right before Step 4 (PPQ 1.0).
    rig.runUntilPpq(0.90);
    rig.hits.clear();
    rig.seq.onLiveHit(liveHit, false);
    REQUIRE((rig.seq.recordedThisPass(2, 3) & (std::uint64_t{1} << 4)) != 0u);

    // Advance past PPQ 1.0: Rack 1 wraps pass 0->1 and fires Step 0, while Rack 2 Step 4 MUST stay suppressed!
    rig.runUntilPpq(1.15);
    int r1Pass1 = 0;
    int r2Step4 = 0;
    for (const auto& h : rig.hits)
    {
        if (h.e.kind == engine::notes::NoteKind::On && h.e.source == engine::notes::NoteSource::Sequencer &&
            h.e.track == 3u)
        {
            if (h.e.rack == 1u)
                ++r1Pass1;
            else if (h.e.rack == 2u)
                ++r2Step4;
        }
    }
    CHECK(r1Pass1 == 1);
    CHECK(r2Step4 == 0);

    // Pass 1 -> 2 wrap of Rack 0/1 at PPQ 2.0: record a live hit on Rack 2 right before Step 8 (PPQ 2.0).
    rig.runUntilPpq(1.90);
    rig.hits.clear();
    rig.seq.onLiveHit(liveHit, false);
    REQUIRE((rig.seq.recordedThisPass(2, 3) & (std::uint64_t{1} << 8)) != 0u);

    // Advance past PPQ 2.0: Rack 1 wraps pass 1->2 and fires Step 0, while Rack 2 Step 8 MUST stay suppressed!
    rig.runUntilPpq(2.15);
    int r1Pass2 = 0;
    int r2Step8 = 0;
    for (const auto& h : rig.hits)
    {
        if (h.e.kind == engine::notes::NoteKind::On && h.e.source == engine::notes::NoteSource::Sequencer &&
            h.e.track == 3u)
        {
            if (h.e.rack == 1u)
                ++r1Pass2;
            else if (h.e.rack == 2u)
                ++r2Step8;
        }
    }
    CHECK(r1Pass2 == 1);
    CHECK(r2Step8 == 0);
}

// ================================================================================================
// P2-11: SendA / SendB multi-rack additive modulation (LfoStage & MotionPlayer)
// ================================================================================================

TEST_CASE("audit_v1.p2_11: SendA and SendB accumulate multi-rack modulation additively",
          "[audit-v1][engine][mod][fx][16x16]")
{
    engine::fxbank::FxSlotBank fx;
    banktest::build(fx);
    fx.setFocusedRack(0);

    const int gainSend = fx::typeIndexOf(fx.types(fx::SlotKind::Send), "gainTest");
    REQUIRE(gainSend >= 0);

    const int sendA0 = engine::fxbank::sendASlot(0);
    const int sendB0 = engine::fxbank::sendBSlot(0);
    fx.setType(sendA0, gainSend);
    fx.setKnob(sendA0, gainSend, 0, 0.20f);
    fx.setType(sendB0, gainSend);
    fx.setKnob(sendB0, gainSend, 0, 0.20f);

    SECTION("LfoStage sums focused + background SendA and multi-background SendB modulations")
    {
        auto lfos = std::make_unique<engine::mod::LfoStage>();
        lfos->prepare(44100.0);
        lfos->setConcurrentRacks(true);
        engine::mod::ModMatrix matrix;
        matrix.prepare();
        RecordingModSink sink;

        auto makeSendLfo = [](params::ParamId dest, std::int8_t depth) noexcept
        {
            engine::mod::LfoParams p{};
            p.shape = engine::mod::LfoShape::Square; // unsmoothed +1.0f at phase 0
            p.speed = 0.0f;
            p.phase = 0;
            p.mode = model::LfoTriggerMode::Free;
            p.targets[0].dest = dest;
            p.targets[0].depth = depth;
            p.targets[0].kind = engine::mod::LfoTargetKind::Catalogue;
            return p;
        };

        // Rack 0 (focused) +20% and Rack 1 (bg) +30% on SendA FX1 P1 -> base 0.20 + 0.20 + 0.30 = 0.70.
        lfos->setParams(0, 0, makeSendLfo(params::ParamId::SendAFx1P1, 20));
        lfos->setParams(1, 0, makeSendLfo(params::ParamId::SendAFx1P1, 30));
        // Rack 2 (bg) +25% and Rack 3 (bg) +15% on SendB FX1 P1 -> base 0.20 + 0.25 + 0.15 = 0.60.
        lfos->setParams(2, 0, makeSendLfo(params::ParamId::SendBFx1P1, 25));
        lfos->setParams(3, 0, makeSendLfo(params::ParamId::SendBFx1P1, 15));

        const engine::BlockContext ctx = makeBlockCtx(true, 0.0, -1.0, true);
        lfos->process(ctx, 0, {}, matrix, nullptr, nullptr, nullptr, &fx);
        lfos->processBackgroundRacks(ctx, 0, {}, fx, sink);

        CHECK(fx.slot(sendA0).shell(gainSend)->param(0) == Catch::Approx(0.70f).margin(1e-5f));
        CHECK(fx.slot(sendB0).shell(gainSend)->param(0) == Catch::Approx(0.60f).margin(1e-5f));

        // Bypassing Rack 1 must preserve Rack 0's +0.20 contribution on SendA (0.40f, not zeroed).
        engine::mod::LfoParams bypassed = makeSendLfo(params::ParamId::SendAFx1P1, 30);
        bypassed.bypass = true;
        lfos->setParams(1, 0, bypassed);
        const engine::BlockContext ctx2 = makeBlockCtx(true, 0.01);
        lfos->process(ctx2, 0, {}, matrix, nullptr, nullptr, nullptr, &fx);
        lfos->processBackgroundRacks(ctx2, 0, {}, fx, sink);

        CHECK(fx.slot(sendA0).shell(gainSend)->param(0) == Catch::Approx(0.40f).margin(1e-5f));
    }

    SECTION("MotionPlayer sums multi-rack SendA and SendB overrides additively and preserves survivors on release")
    {
        engine::mod::MotionPlayer player;
        engine::mod::ModMatrix matrix;
        matrix.prepare();
        RecordingModSink sink;

        RawMotionBuilder r0SendA(16);
        r0SendA.addLane(0, params::ParamId::SendAFx1P1, {{0.0f, 0.40f}}); // delta +0.20 over base 0.20
        RawMotionBuilder r1SendA(16);
        r1SendA.addLane(0, params::ParamId::SendAFx1P1, {{0.0f, 0.50f}}); // delta +0.30 over base 0.20
        RawMotionBuilder r2SendB(16);
        r2SendB.addLane(0, params::ParamId::SendBFx1P1, {{0.0f, 0.45f}}); // delta +0.25 over base 0.20
        RawMotionBuilder r3SendB(16);
        r3SendB.addLane(0, params::ParamId::SendBFx1P1, {{0.0f, 0.35f}}); // delta +0.15 over base 0.20

        player.install(0, 0, r0SendA.finish());
        player.install(1, 0, r1SendA.finish());
        player.install(2, 0, r2SendB.finish());
        player.install(3, 0, r3SendB.finish());

        const engine::BlockContext ctx = makeBlockCtx(true, 0.0);
        const engine::BlockBuffers::Timing tm = makeTiming(0, 0, 0.0);
        std::array<std::uint8_t, base::kScenes> pats{};
        std::array<const double*, base::kScenes> origins{};
        origins.fill(nullptr);

        player.process(ctx, tm, matrix);
        player.processBackgroundRacks(ctx, tm, 0, 0xFFFFu, pats, origins, fx, sink);

        CHECK(fx.slot(sendA0).shell(gainSend)->param(0) == Catch::Approx(0.70f).margin(1e-5f));
        CHECK(fx.slot(sendB0).shell(gainSend)->param(0) == Catch::Approx(0.60f).margin(1e-5f));

        // Releasing background Rack 2 preserves Rack 3's +0.15 contribution on SendB (0.35f).
        player.releaseBackgroundRack(2, fx, sink);
        CHECK(fx.slot(sendB0).shell(gainSend)->param(0) == Catch::Approx(0.35f).margin(1e-5f));
    }
}

// ================================================================================================
// P2-12: TrackModSink::liveValue01 per-rack envelope lookup after setFocusedRack
// ================================================================================================

TEST_CASE("audit_v1.p2_12: TrackModSink::liveValue01 reads per-rack env params across setFocusedRack",
          "[audit-v1][engine][mod][16x16]")
{
    auto sources = std::make_unique<engine::sources::SourceBank>();
    sources->prepare(44100.0, kFrames);

    engine::mod::AmpEnvParams envR0{};
    envR0.attack = 20;
    envR0.hold = 32;
    envR0.decay = 40;
    envR0.sustain = 50;
    envR0.release = 64;
    envR0.velocity = 80;

    engine::mod::AmpEnvParams envR3{};
    envR3.attack = 100;
    envR3.hold = 96;
    envR3.decay = 90;
    envR3.sustain = 110;
    envR3.release = 16;
    envR3.velocity = 40;

    sources->envelopes().setParams(0, 2, envR0, 120.0);
    sources->envelopes().setParams(3, 2, envR3, 120.0);

    engine::mod::TrackModSink sink;
    sink.attach(sources.get(), nullptr);

    sources->setFocusedRack(3);

    const engine::mod::ModValue zeroMod{};
    float out01 = -1.0f;

    // Explicit Rack 0 query must still return Rack 0 params even when focusedRack == 3.
    REQUIRE(sink.liveValue01(0, 2, params::ParamId::EnvAttack, zeroMod, out01));
    CHECK(out01 == Catch::Approx(20.0f / 127.0f));
    REQUIRE(sink.liveValue01(0, 2, params::ParamId::EnvHold, zeroMod, out01));
    CHECK(out01 == Catch::Approx(32.0f / 128.0f));
    REQUIRE(sink.liveValue01(0, 2, params::ParamId::EnvDecay, zeroMod, out01));
    CHECK(out01 == Catch::Approx(40.0f / 127.0f));
    REQUIRE(sink.liveValue01(0, 2, params::ParamId::EnvSustain, zeroMod, out01));
    CHECK(out01 == Catch::Approx(50.0f / 127.0f));
    REQUIRE(sink.liveValue01(0, 2, params::ParamId::EnvRelease, zeroMod, out01));
    CHECK(out01 == Catch::Approx(64.0f / 128.0f));
    REQUIRE(sink.liveValue01(0, 2, params::ParamId::EnvVelocity, zeroMod, out01));
    CHECK(out01 == Catch::Approx(80.0f / 127.0f));

    // Explicit Rack 3 query returns Rack 3 params.
    REQUIRE(sink.liveValue01(3, 2, params::ParamId::EnvAttack, zeroMod, out01));
    CHECK(out01 == Catch::Approx(100.0f / 127.0f));
    REQUIRE(sink.liveValue01(3, 2, params::ParamId::EnvRelease, zeroMod, out01));
    CHECK(out01 == Catch::Approx(16.0f / 128.0f));

    // Legacy rack == -1 follows focusedRack (currently 3).
    REQUIRE(sink.liveValue01(-1, 2, params::ParamId::EnvAttack, zeroMod, out01));
    CHECK(out01 == Catch::Approx(100.0f / 127.0f));

    // Switching focusedRack back to 0 updates rack == -1 while keeping explicit Rack 3 intact.
    sources->setFocusedRack(0);
    REQUIRE(sink.liveValue01(-1, 2, params::ParamId::EnvAttack, zeroMod, out01));
    CHECK(out01 == Catch::Approx(20.0f / 127.0f));
    REQUIRE(sink.liveValue01(3, 2, params::ParamId::EnvAttack, zeroMod, out01));
    CHECK(out01 == Catch::Approx(100.0f / 127.0f));
}

// ================================================================================================
// P2-13: Background-rack LFO step locks when base depth == 0
// ================================================================================================

TEST_CASE("audit_v1.p2_13: background-rack LFO step locks activate modulation when base depth is zero",
          "[audit-v1][engine][mod][lfo][16x16]")
{
    auto lfos = std::make_unique<engine::mod::LfoStage>();
    lfos->prepare(44100.0);
    lfos->setConcurrentRacks(true);
    engine::fxbank::FxSlotBank fx;
    RecordingModSink sink;

    // Rack 2 (background while Rack 0 is focused), Track 1: base depth == 0!
    engine::mod::LfoParams p{};
    p.destination = params::ParamId::TrackVolume;
    p.depth = 0;
    p.speed = 0.0f;
    p.phase = 0;
    p.shape = engine::mod::LfoShape::Square; // unsmoothed +1.0f at phase 0
    p.mode = model::LfoTriggerMode::Retrigger;
    p.triggerOn = model::LfoTriggerOn::Step;
    lfos->setParams(2, 1, p);

    const engine::BlockContext ctx0 = makeBlockCtx(true, 0.0, -1.0, true);
    lfos->processBackgroundRacks(ctx0, 0, {}, fx, sink);
    CHECK_FALSE(sink.isActive(2, 1, params::ParamId::TrackVolume));

    // Step on Rack 2 Track 1 with LfoDepth p-lock = 127 (Revert) must wake rack 2 and apply +1.0 offset.
    std::array<float, model::kLockSlotCount> vals{};
    std::array<std::uint8_t, model::kLockSlotCount> changes{};
    constexpr int kDepthSlot = static_cast<int>(model::LockSlot::LfoDepth);
    vals[static_cast<std::size_t>(kDepthSlot)] = 127.0f;
    changes[static_cast<std::size_t>(kDepthSlot)] = static_cast<std::uint8_t>(model::LockChange::Revert);

    engine::notes::LockSet lockSet{};
    lockSet.mask = std::uint64_t{1} << kDepthSlot;
    lockSet.values = vals.data();
    lockSet.change = changes.data();

    engine::notes::NoteEvent lockedStep{};
    lockedStep.rack = 2u;
    lockedStep.track = 1u;
    lockedStep.kind = engine::notes::NoteKind::On;
    lockedStep.source = engine::notes::NoteSource::Sequencer;
    lockedStep.frame = 0u;
    lockedStep.locks = &lockSet;

    const engine::BlockContext ctx1 = makeBlockCtx(true, 0.25);
    lfos->processBackgroundRacks(ctx1, 0, {&lockedStep, 1}, fx, sink);
    REQUIRE(sink.isActive(2, 1, params::ParamId::TrackVolume));
    CHECK(sink.valueOf(2, 1, params::ParamId::TrackVolume).offset01 == Catch::Approx(1.0f));

    // Next unlocked step reverts depth back to base 0 and releases Rack 2 Track 1 cleanly.
    engine::notes::NoteEvent unlockedStep{};
    unlockedStep.rack = 2u;
    unlockedStep.track = 1u;
    unlockedStep.kind = engine::notes::NoteKind::On;
    unlockedStep.source = engine::notes::NoteSource::Sequencer;
    unlockedStep.frame = 0u;
    unlockedStep.locks = nullptr;

    const engine::BlockContext ctx2 = makeBlockCtx(true, 0.50);
    lfos->processBackgroundRacks(ctx2, 0, {&unlockedStep, 1}, fx, sink);
    CHECK_FALSE(sink.isActive(2, 1, params::ParamId::TrackVolume));
}

// ================================================================================================
// P2-15: FxStepLocks 3rd track insert (base::kTrackChainMax == 3)
// ================================================================================================

TEST_CASE("audit_v1.p2_15: FxStepLocks supports 3rd track insert unit (kTrackChainMax == 3)",
          "[audit-v1][engine][fx][seq]")
{
    static_assert(base::kTrackChainMax == 3);
    static_assert(sizeof(engine::fxbank::FxStepLocks::type) == 3);

    engine::fxbank::FxSlotBank fx;
    banktest::build(fx);
    const int gainInsert = fx::typeIndexOf(fx.types(fx::SlotKind::Insert), "gainTest");
    REQUIRE(gainInsert >= 0);

    // Populate all 3 insert units on Rack 1 Track 2.
    for (int u = 0; u < base::kTrackChainMax; ++u)
    {
        REQUIRE(fx.setTrackType(1, 2, u, gainInsert));
        REQUIRE(fx.setTrackKnob(1, 2, u, gainInsert, 0, 0.25f));
    }

    // Apply a Hold step lock directly on the 3rd track insert (unit 2).
    engine::fxbank::FxStepLocks stepLocks{};
    stepLocks.type[0] = static_cast<std::int8_t>(gainInsert);
    stepLocks.type[1] = static_cast<std::int8_t>(gainInsert);
    stepLocks.type[2] = static_cast<std::int8_t>(gainInsert);
    stepLocks.mask[2] = 1u;
    stepLocks.value[2][0] = 0.85f;
    stepLocks.change[2][0] = static_cast<std::uint8_t>(model::LockChange::Hold);

    fx.applyTrackStepLocks(1, 2, stepLocks);
    const int pUnit2 = fx.insertSlotForRack(1, 2, 2);
    REQUIRE(pUnit2 >= 0);
    CHECK(fx.lockMaskTrack(1, 2, 2) == 1u);
    CHECK(fx.effectiveTrack(1, 2, 2, 0) == Catch::Approx(0.85f));
    CHECK(fx.physicalSlot(pUnit2).shell(gainInsert)->param(0) == Catch::Approx(0.85f));

    // fxStepLocks helper preserves type[2] and applyFxLocks preserves unit 2's Hold lock across an unlocked step.
    const engine::fxbank::FxStepLocks built = engine::seq::fxStepLocks(nullptr, gainInsert, gainInsert, gainInsert);
    CHECK(built.type[2] == static_cast<std::int8_t>(gainInsert));

    engine::notes::NoteRouter router;
    router.prepare();
    engine::notes::NoteEvent stepEv{};
    stepEv.rack = 1u;
    stepEv.track = 2u;
    stepEv.kind = engine::notes::NoteKind::On;
    stepEv.source = engine::notes::NoteSource::Sequencer;
    stepEv.frame = 0u;
    REQUIRE(router.push(stepEv));
    router.process();

    CHECK(engine::seq::applyFxLocks(router, fx) == 1);
    CHECK(fx.lockMaskTrack(1, 2, 2) == 1u);
    CHECK(fx.effectiveTrack(1, 2, 2, 0) == Catch::Approx(0.85f));

    // A STEP (Revert) lock on unit 2 reverts cleanly back to stored base 0.25f on the next unlocked sequencer step.
    engine::fxbank::FxStepLocks revertLock{};
    revertLock.type[0] = static_cast<std::int8_t>(gainInsert);
    revertLock.type[1] = static_cast<std::int8_t>(gainInsert);
    revertLock.type[2] = static_cast<std::int8_t>(gainInsert);
    revertLock.mask[2] = 1u;
    revertLock.value[2][0] = 0.70f;
    revertLock.change[2][0] = static_cast<std::uint8_t>(model::LockChange::Revert);
    fx.applyTrackStepLocks(1, 2, revertLock);
    CHECK(fx.effectiveTrack(1, 2, 2, 0) == Catch::Approx(0.70f));

    REQUIRE(router.push(stepEv));
    router.process();
    CHECK(engine::seq::applyFxLocks(router, fx) == 1);
    CHECK(fx.lockMaskTrack(1, 2, 2) == 0u);
    CHECK(fx.effectiveTrack(1, 2, 2, 0) == Catch::Approx(0.25f));
}

// ================================================================================================
// P2-16: publishFeed focusedTrackOriginPpq synced via setFocusedTrack AND router().setSelected
// ================================================================================================

TEST_CASE("audit_v1.p2_16: publishFeed focusedTrackOriginPpq tracks both setFocusedTrack and router.setSelected",
          "[audit-v1][engine][feed]")
{
    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig{});

    const model::Pattern p0 = seqtest::pattern(16, 0, {0});
    const model::Pattern p1 = seqtest::pattern(16, 4, {0});
    const engine::seq::PatternData* pd0 = engine::seq::buildPattern(p0);
    const engine::seq::PatternData* pd1 = engine::seq::buildPattern(p1);
    struct PatGuard
    {
        const engine::seq::PatternData* a;
        const engine::seq::PatternData* b;
        ~PatGuard()
        {
            engine::seq::destroyPattern(a);
            engine::seq::destroyPattern(b);
        }
    } guard{pd0, pd1};

    eng->sequencer().install(0, 0, pd0);
    eng->sequencer().install(0, 1, pd1);
    eng->transport().command(engine::TransportCmd{engine::TransportCmd::Play, 0.0});

    // Advance several blocks so PPQ moves clearly past 0.0 while both tracks start at origin 0.0.
    for (int i = 0; i < 16; ++i)
        stepEngineProcess(*eng);

    // Switch ONLY Track 4 on Rack 0 to Pattern 1 so Track 4 gets a distinct non-zero origin PPQ.
    eng->switcher().setUnit(engine::seq::SwitchUnit::Off);
    eng->switcher().requestForScope(model::PatternScope::Track, 0, 4, 1);
    stepEngineProcess(*eng);

    const double originT0 = eng->sequencer().trackOriginPpq(0, 0);
    const double originT4 = eng->sequencer().trackOriginPpq(0, 4);
    REQUIRE(originT0 == Catch::Approx(0.0));
    REQUIRE(originT4 > 0.01);

    // Sync path 1: Engine::setFocusedTrack().
    eng->setFocusedTrack(4);
    stepEngineProcess(*eng);
    CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(originT4));

    eng->setFocusedTrack(0);
    stepEngineProcess(*eng);
    CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(originT0));

    // Sync path 2: NoteRouter::setSelected() mirrors into Engine::focusedTrack_ automatically.
    eng->router().setSelected(4);
    CHECK(eng->focusedTrack() == 4);
    stepEngineProcess(*eng);
    CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(originT4));

    eng->router().setSelected(0);
    CHECK(eng->focusedTrack() == 0);
    stepEngineProcess(*eng);
    CHECK(eng->uiFeed().focusedTrackOriginPpq == Catch::Approx(originT0));
}

// ================================================================================================
// M9: UiFeed::focusedMod isolates focused rack from active Scene 0 ModMatrix modulation
// ================================================================================================

TEST_CASE("audit_v1.m9: publishFeed focusedMod does not leak Scene 0 LFO modulation when focusedRack != currentScene",
          "[audit-v1][engine][mod][16x16]")
{
    auto eng = std::make_unique<engine::Engine>();
    eng->prepare(engine::EngineConfig{});
    eng->lfos().setConcurrentRacks(true);

    // Configure active LFO modulation on Scene 0 Track 0 (Level & Pitch, depth 100, fast Square wave).
    engine::mod::LfoParams lp{};
    lp.shape = engine::mod::LfoShape::Square;
    lp.speed = 120.0f;
    lp.phase = 0;
    lp.mode = model::LfoTriggerMode::Free;
    lp.targets[0].dest = params::ParamId::TrackVolume;
    lp.targets[0].depth = 100;
    lp.targets[0].kind = engine::mod::LfoTargetKind::Catalogue;
    lp.targets[1].dest = params::ParamId::PlaybackPitch;
    lp.targets[1].depth = 100;
    lp.targets[1].kind = engine::mod::LfoTargetKind::Catalogue;
    eng->lfos().setParams(0, 0, lp);

    eng->setFocusedRack(0);
    eng->setFocusedTrack(0);
    eng->transport().command(engine::TransportCmd{engine::TransportCmd::Play, 0.0});
    for (int i = 0; i < 4; ++i)
        stepEngineProcess(*eng);

    // Positive control: while focused on Scene 0 (== currentScene), Scene 0 LFO modulation populates focusedMod.
    const auto feedR0 = eng->uiFeed();
    REQUIRE(feedR0.focusedMod.valid == 1u);
    REQUIRE(feedR0.focusedMod.rack == 0u);
    REQUIRE(feedR0.focusedMod.trackMask != 0u);

    // Switch focus to Rack 1 while Scene 0 remains currentScene and continues playing with active LFO modulation.
    eng->setFocusedRack(1);
    for (int i = 0; i < 4; ++i)
        stepEngineProcess(*eng);

    const auto feedR1 = eng->uiFeed();
    CHECK(feedR1.focusedMod.valid == 1u);
    CHECK(feedR1.focusedMod.rack == 1u);
    CHECK(feedR1.focusedMod.trackMask == 0u);
    CHECK(feedR1.focusedMod.rackMask == 0u);
    CHECK(feedR1.focusedMod.fxMask == 0u);
    for (float v : feedR1.focusedMod.trackVal01)
        CHECK(v == 0.0f);
    for (float v : feedR1.focusedMod.rackVal01)
        CHECK(v == 0.0f);
    for (float v : feedR1.focusedMod.fxVal01)
        CHECK(v == 0.0f);
}
