// PR-B7A-R3 forensic engine QA suite (tests_engine):
//   - MotionPlayer 16x16 background racks: install() mask lifecycle, bgPublished() bounds, wrapPatternSteps(),
//     evalLaneStep() polymeter grids, processBackgroundRacks() sink/FX (Track, Rack, SendA, SendB), type & physical
//     slot changes, focus handoff, release paths, NaN/Inf/invalid/dedup/kMaxPublished boundaries, and reset().
//   - End-to-end Engine::process() concurrent Rack 0/5 motion, focus handoff matrix_.touchAll(), and prepare() reset.
//   - EngineMsg <= 32 / variant_size == 9 / trivially copyable / excludes MuteLatchMsg compile-time contract.
//   - EngineBridge lock-free seqlock armed-mute staging: single-threaded drain + no-op repeat + multi-threaded TSan
//     stress test verifying zero torn reads and sentinel convergence.
#include "unit/engine/FxBankTestUtil.h"

#include "base/Limits.h"
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/bridge/EngineMsg.h"
#include "engine/fx/FxSlotBank.h"
#include "engine/fx/FxSlotState.h"
#include "engine/mod/ModMatrix.h"
#include "engine/mod/MotionPlayer.h"
#include "fx/EffectRegistry.h"
#include "fx/EffectRegistryOrder.h"
#include "fx/FxShell.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <thread>
#include <type_traits>
#include <variant>
#include <vector>

static_assert(sizeof(engine::bridge::EngineMsg) <= 32);
static_assert(std::variant_size_v<engine::bridge::EngineMsg> == 9);
static_assert(std::is_trivially_copyable_v<engine::bridge::EngineMsg>);
static_assert(! std::is_constructible_v<engine::bridge::EngineMsg, engine::bridge::MuteLatchMsg>);

using engine::BlockBuffers;
using engine::BlockContext;
using engine::fxbank::FxSlotBank;
using engine::fxbank::rackSlot;
using engine::fxbank::sendASlot;
using engine::fxbank::sendBSlot;
using engine::fxbank::sparseInsertSlot;
using engine::mod::buildMotion;
using engine::mod::destroyMotion;
using engine::mod::ModMatrix;
using engine::mod::ModSource;
using engine::mod::ModValue;
using engine::mod::MotionLaneData;
using engine::mod::MotionPlayer;
using engine::mod::MotionPoint;
using engine::mod::MotionSet;
using engine::mod::motionValueAt;
using engine::mod::ParamStateSink;
using params::ParamId;

namespace
{
struct SetDeleter
{
    void operator()(const MotionSet* s) const noexcept { destroyMotion(s); }
};
using SetPtr = std::unique_ptr<const MotionSet, SetDeleter>;

struct RecordingSink final : ParamStateSink
{
    struct Key
    {
        int rack = -1;
        int track = -1;
        ParamId dest = engine::mod::kNoDest;
    };

    bool refuseAll = false;
    int modulateCalls = 0;
    int releaseCalls = 0;
    int legacyModulateCalls = 0;
    int legacyReleaseCalls = 0;

    std::vector<Key> activeKeys;
    std::vector<ModValue> activeVals;
    std::vector<Key> releasedKeys;

    bool modulate(int track, ParamId dest, const ModValue& v) noexcept override
    {
        ++legacyModulateCalls;
        return modulateRack(-1, track, dest, v);
    }

    void release(int track, ParamId dest) noexcept override
    {
        ++legacyReleaseCalls;
        releaseRack(-1, track, dest);
    }

    bool modulateRack(int rack, int track, ParamId dest, const ModValue& v) noexcept override
    {
        ++modulateCalls;
        if (refuseAll)
            return false;
        for (std::size_t i = 0; i < activeKeys.size(); ++i)
        {
            if (activeKeys[i].rack == rack && activeKeys[i].track == track && activeKeys[i].dest == dest)
            {
                activeVals[i] = v;
                return true;
            }
        }
        activeKeys.push_back({rack, track, dest});
        activeVals.push_back(v);
        return true;
    }

    void releaseRack(int rack, int track, ParamId dest) noexcept override
    {
        ++releaseCalls;
        releasedKeys.push_back({rack, track, dest});
        for (std::size_t i = 0; i < activeKeys.size(); ++i)
        {
            if (activeKeys[i].rack == rack && activeKeys[i].track == track && activeKeys[i].dest == dest)
            {
                activeKeys.erase(activeKeys.begin() + static_cast<std::ptrdiff_t>(i));
                activeVals.erase(activeVals.begin() + static_cast<std::ptrdiff_t>(i));
                return;
            }
        }
    }

    bool isActive(int rack, int track, ParamId dest) const noexcept
    {
        for (const auto& k : activeKeys)
            if (k.rack == rack && k.track == track && k.dest == dest)
                return true;
        return false;
    }

    ModValue valueOf(int rack, int track, ParamId dest) const noexcept
    {
        for (std::size_t i = 0; i < activeKeys.size(); ++i)
            if (activeKeys[i].rack == rack && activeKeys[i].track == track && activeKeys[i].dest == dest)
                return activeVals[i];
        return {};
    }

    void clearLog() noexcept
    {
        modulateCalls = 0;
        releaseCalls = 0;
        legacyModulateCalls = 0;
        legacyReleaseCalls = 0;
        releasedKeys.clear();
    }
};

struct RawMotionBuilder
{
    MotionSet set{};
    std::vector<std::vector<MotionPoint>> pointStore;
    std::vector<MotionLaneData> laneStore;

    explicit RawMotionBuilder(int len = 16) noexcept { set.length = len; }

    void addLane(std::uint8_t track, ParamId dest, std::initializer_list<MotionPoint> pts, bool stepped = false)
    {
        pointStore.emplace_back(pts);
        MotionLaneData lane{};
        lane.track = track;
        lane.dest = dest;
        lane.stepped = stepped;
        lane.points = pointStore.back();
        laneStore.push_back(lane);
    }

    const MotionSet* finish() noexcept
    {
        for (std::size_t i = 0; i < laneStore.size(); ++i)
            laneStore[i].points = pointStore[i];
        set.lanes = laneStore;
        return &set;
    }
};

BlockContext makeCtx(bool playing, double ppqStart, double delta = 0.01) noexcept
{
    BlockContext ctx{};
    ctx.playing = playing;
    ctx.ppqStart = ppqStart;
    ctx.ppqEnd = ppqStart + delta;
    ctx.frames = base::kBlockFrames;
    return ctx;
}

BlockBuffers::Timing makeTiming(std::uint8_t scene, std::uint8_t pattern, double patStart,
                                bool preCount = false) noexcept
{
    BlockBuffers::Timing t{};
    t.scene = scene;
    t.pattern = pattern;
    t.patternStartPpq = patStart;
    t.preCount = preCount;
    return t;
}

int findAltType(const FxSlotBank& bank, fx::SlotKind kind, int avoidType)
{
    const auto list = bank.types(kind);
    for (std::size_t i = 0; i < list.size(); ++i)
    {
        if (static_cast<int>(i) == avoidType)
            continue;
        if (list[i] != nullptr && ! list[i]->params[0].empty())
            return static_cast<int>(i);
    }
    return -1;
}

void runEngineBlocks(engine::Engine& eng, int blocks)
{
    constexpr int kN = base::kBlockFrames;
    std::array<float, kN> inL{};
    std::array<float, kN> inR{};
    std::vector<std::array<float, kN>> outs(static_cast<std::size_t>(engine::Engine::kOutputs));
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    for (int ch = 0; ch < engine::Engine::kOutputs; ++ch)
        outPtrs[static_cast<std::size_t>(ch)] = outs[static_cast<std::size_t>(ch)].data();
    std::array<const float*, 2> inPtrs{inL.data(), inR.data()};

    for (int blk = 0; blk < blocks; ++blk)
    {
        engine::AudioIO io{};
        io.in = inPtrs.data();
        io.numIn = 2;
        io.out = outPtrs.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = kN;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

std::array<std::uint16_t, base::kRacks> deriveTrackMasks(std::uint16_t rackMask) noexcept
{
    std::array<std::uint16_t, base::kRacks> out{};
    for (std::size_t r = 0; r < base::kRacks; ++r)
        out[r] = static_cast<std::uint16_t>(rackMask ^ static_cast<std::uint16_t>(0xA500u + r * 0x0111u));
    return out;
}

bool coherentSnapshot(std::uint16_t rackMask, const std::array<std::uint16_t, base::kRacks>& trackMask) noexcept
{
    return trackMask == deriveTrackMasks(rackMask);
}
} // namespace

TEST_CASE("b7a.r3.motion: install mask lifecycle, bgPublished bounds, and idle fast-return", "[b7a-r3][engine][motion]")
{
    MotionPlayer player;
    FxSlotBank fx;
    RecordingSink sink;
    std::array<std::uint8_t, base::kScenes> patterns{};
    std::array<const double*, base::kScenes> origins{};

    CHECK(player.bgPublished(-1) == 0);
    CHECK(player.bgPublished(base::kScenes) == 0);
    CHECK(player.bgPublished(0) == 0);
    CHECK(player.bgPublished(base::kScenes - 1) == 0);

    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(sink.modulateCalls == 0);

    RawMotionBuilder p0(16);
    p0.addLane(2, ParamId::TrackVolume, {{0.0f, 0.4f}});
    const MotionSet* set0 = p0.finish();

    RawMotionBuilder p1(16);
    p1.addLane(4, ParamId::TrackPan, {{0.0f, 0.7f}});
    const MotionSet* set1 = p1.finish();

    // Only focused rack (3) has a set installed -> background check still fast-returns false.
    player.install(3, 0, set0);
    CHECK(player.installed(3, 0) == set0);
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(3, 0, 0.0), 3, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(player.bgPublished(3) == 0);

    // Rack 0 focused -> rack 3 is background and publishes pattern 0.
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(player.bgPublished(3) == 1);
    CHECK(sink.isActive(3, 2, ParamId::TrackVolume));

    // Install second pattern on rack 3, then clear pattern 0 -> rack 3 stays active via pattern 1.
    player.install(3, 1, set1);
    player.install(3, 0, nullptr);
    patterns[3] = 1;
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(player.bgPublished(3) == 1);
    CHECK_FALSE(sink.isActive(3, 2, ParamId::TrackVolume));
    CHECK(sink.isActive(3, 4, ParamId::TrackPan));

    // Clear last pattern on rack 3 -> releases rack 3, then next call fast-returns false.
    player.install(3, 1, nullptr);
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(player.bgPublished(3) == 0);
    CHECK_FALSE(sink.isActive(3, 4, ParamId::TrackPan));

    sink.clearLog();
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(sink.modulateCalls == 0);
    CHECK(sink.releaseCalls == 0);
}

TEST_CASE("b7a.r3.motion: wrapPatternSteps, evalLaneStep polymeter grids, and rackPatternStartPpq",
          "[b7a-r3][engine][motion]")
{
    FxSlotBank fx;
    RecordingSink sink;
    std::array<std::uint8_t, base::kScenes> patterns{};
    std::array<const double*, base::kScenes> origins{};
    std::array<double, base::kTracks> rack3Origins{};
    std::array<double, base::kScenes> rackStarts{};

    SECTION("setLength <= 0 fallback, negative rawSteps wrap, and upper boundary wrap")
    {
        MotionPlayer player;
        RawMotionBuilder zeroLen(0);
        zeroLen.addLane(0, ParamId::TrackVolume, {{0.0f, 0.0f}, {1.0f, 1.0f}});
        player.install(3, 0, zeroLen.finish());

        // setLength <= 0 falls back to len = 1.0; ppqStart < patternStartPpq wraps negative rawSteps.
        player.processBackgroundRacks(makeCtx(true, 8.0 - 0.125), makeTiming(0, 0, 8.0), 0, 0xFFFFu, patterns, origins,
                                      fx, sink);
        CHECK(sink.valueOf(3, 0, ParamId::TrackVolume).override01 == Catch::Approx(0.5f));

        // Upper boundary wrap: with len = 16.0 and ppqStart = nextafter(1.0, 0.0), rawSteps + 16.0 rounds to 16.0 ->
        // clamped to 0.0.
        RawMotionBuilder sixteenLen(16);
        sixteenLen.addLane(0, ParamId::TrackVolume, {{0.0f, 0.1f}, {16.0f, 0.9f}});
        player.install(3, 0, sixteenLen.finish());
        const double patStart = 1.0;
        const double justBefore = std::nextafter(patStart, 0.0);
        player.processBackgroundRacks(makeCtx(true, justBefore), makeTiming(0, 0, patStart), 0, 0xFFFFu, patterns,
                                      origins, fx, sink);
        CHECK(sink.valueOf(3, 0, ParamId::TrackVolume).override01 == Catch::Approx(0.1f));

        // rackPatternStartPpq != nullptr overrides timing.patternStartPpq per rack.
        rackStarts.fill(0.0);
        rackStarts[3] = 2.0; // ppqStart = 3.0 -> 4 steps into rack 3's pattern.
        player.processBackgroundRacks(makeCtx(true, 3.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink, &rackStarts);
        CHECK(sink.valueOf(3, 0, ParamId::TrackVolume).override01 == Catch::Approx(0.3f));

        // rackPatternStartPpq == nullptr uses timing.patternStartPpq (0.0 -> 12 steps into pattern).
        player.processBackgroundRacks(makeCtx(true, 3.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink, nullptr);
        CHECK(sink.valueOf(3, 0, ParamId::TrackVolume).override01 == Catch::Approx(0.7f));
    }

    SECTION("shared grid vs polymeter ownGridMask, zero grid defaults, null origins, negative relPpq, and pts clamp")
    {
        MotionPlayer player;
        RawMotionBuilder poly(16);
        poly.set.ownGridMask = static_cast<std::uint16_t>((1u << 1) | (1u << 2) | (1u << 3));

        poly.addLane(0, ParamId::TrackVolume, {{0.0f, 0.0f}, {16.0f, 1.0f}});

        poly.set.grids[1] = {2, 4, 0.5, 2.0, 4, false, true};
        poly.addLane(1, ParamId::TrackPan, {{2.0f, 0.0f}, {6.0f, 1.0f}});

        poly.set.grids[2] = {0, 0, 0.0, 0.0, 0, false, true};
        poly.addLane(2, ParamId::SendAmount, {{0.0f, 0.25f}, {1.0f, 0.75f}});

        poly.set.grids[3] = {0, 4, 0.25, 1.0, 2, false, true};
        poly.addLane(3, ParamId::SendAmountB, {{0.0f, 0.0f}, {4.0f, 1.0f}});

        const MotionSet* set = poly.finish();
        player.install(3, 0, set);

        rack3Origins.fill(0.0);
        rack3Origins[1] = 1.0;
        rack3Origins[2] = 0.0;
        rack3Origins[3] = 1.0;
        origins[3] = rack3Origins.data();

        player.processBackgroundRacks(makeCtx(true, 1.75), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(sink.valueOf(3, 0, ParamId::TrackVolume).override01 == Catch::Approx(7.0f / 16.0f));
        CHECK(sink.valueOf(3, 1, ParamId::TrackPan).override01 == Catch::Approx(0.375f));
        CHECK(sink.valueOf(3, 2, ParamId::SendAmount).override01 == Catch::Approx(0.25f));
        CHECK(sink.valueOf(3, 3, ParamId::SendAmountB).override01 == Catch::Approx(0.5f).margin(1e-5));

        // Slightly negative relPpq: floorDivNear returns 0 so inCycle < 0 -> stepFloat clamped to 0.0.
        rack3Origins[1] = 1.0;
        player.processBackgroundRacks(makeCtx(true, 1.0 - 1e-10), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                      fx, sink);
        CHECK(sink.valueOf(3, 1, ParamId::TrackPan).override01 == Catch::Approx(0.0f));

        // trackOriginsPpq == nullptr fallback uses patternStartPpq as origin for own-grid tracks.
        origins[3] = nullptr;
        player.processBackgroundRacks(makeCtx(true, 2.5), makeTiming(0, 0, 2.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(sink.valueOf(3, 1, ParamId::TrackPan).override01 == Catch::Approx(0.25f));
    }
}

TEST_CASE("b7a.r3.motion: sink isolation, refuse tracking, focus handoff, and all release paths",
          "[b7a-r3][engine][motion]")
{
    MotionPlayer player;
    ModMatrix focusedMatrix;
    focusedMatrix.prepare();
    FxSlotBank fx;
    RecordingSink sink;
    std::array<std::uint8_t, base::kScenes> patterns{};
    std::array<const double*, base::kScenes> origins{};

    // Empty releaseAllBackground() early-return.
    player.releaseAllBackground(fx, sink);
    CHECK(sink.releaseCalls == 0);

    // Focused rack 0 plays into ModMatrix.
    RawMotionBuilder focusSet(16);
    focusSet.addLane(2, ParamId::TrackVolume, {{0.0f, 0.9f}});
    player.install(0, 0, focusSet.finish());

    // Background racks 2, 3, 5.
    RawMotionBuilder bgSet(16);
    bgSet.addLane(2, ParamId::TrackVolume, {{0.0f, 0.25f}});
    bgSet.addLane(4, ParamId::TrackPan, {{0.0f, 0.8f}});
    const MotionSet* setBg = bgSet.finish();
    player.install(2, 0, setBg);
    player.install(3, 0, setBg);
    player.install(5, 0, setBg);

    player.process(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), focusedMatrix);
    REQUIRE(player.published() == 1);
    CHECK(focusedMatrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.9f));

    // modulateRack returning false increments refused() and publishes nothing.
    sink.refuseAll = true;
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(player.refused() == 6u);
    CHECK(player.bgPublished(3) == 0);

    // Allow modulation: racks 2, 3, 5 publish without disturbing focused rack 0's ModMatrix.
    sink.refuseAll = false;
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins,
                                              fx, sink));
    CHECK(player.bgPublished(2) == 2);
    CHECK(player.bgPublished(3) == 2);
    CHECK(player.bgPublished(5) == 2);
    CHECK(sink.legacyModulateCalls == 0);
    CHECK(sink.legacyReleaseCalls == 0);
    CHECK(focusedMatrix.contribution(2, ParamId::TrackVolume, ModSource::Motion) == Catch::Approx(0.9f));
    CHECK(sink.valueOf(3, 2, ParamId::TrackVolume).override01 == Catch::Approx(0.25f));
    CHECK(sink.valueOf(3, 4, ParamId::TrackPan).override01 == Catch::Approx(0.8f));

    // Focus handoff 0 -> 3 releases rack 3 and returns true; next call returns false.
    CHECK(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(3, 0, 0.0), 3, 0xFFFFu, patterns, origins, fx,
                                        sink));
    CHECK(player.bgPublished(3) == 0);
    CHECK_FALSE(sink.isActive(3, 2, ParamId::TrackVolume));
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(3, 0, 0.0), 3, 0xFFFFu, patterns, origins,
                                              fx, sink));

    // Wrapped focusedRack = kScenes + 5 releases rack 5 and returns true.
    CHECK(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(5, 0, 0.0), base::kScenes + 5, 0xFFFFu, patterns,
                                        origins, fx, sink));
    CHECK(player.bgPublished(5) == 0);
    CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(5, 0, 0.0), base::kScenes + 5, 0xFFFFu,
                                              patterns, origins, fx, sink));

    // Mute background rack 3 via emitMask.
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    REQUIRE(player.bgPublished(3) == 2);
    const auto muteRack3 = static_cast<std::uint16_t>(0xFFFFu & ~(1u << 3));
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, muteRack3, patterns, origins, fx, sink);
    CHECK(player.bgPublished(3) == 0);
    CHECK(player.bgPublished(2) == 2);

    // Stop transport releases all active background racks.
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    REQUIRE(player.bgPublished(3) == 2);
    player.processBackgroundRacks(makeCtx(false, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    CHECK(player.bgPublished(2) == 0);
    CHECK(player.bgPublished(3) == 0);
    CHECK(player.bgPublished(5) == 0);

    // Pre-count releases active background racks.
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    REQUIRE(player.bgPublished(3) == 2);
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0, true), 0, 0xFFFFu, patterns, origins, fx,
                                  sink);
    CHECK(player.bgPublished(3) == 0);

    // Switching rackPatterns[3] to empty pattern releases rack 3.
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    REQUIRE(player.bgPublished(3) == 2);
    patterns[3] = 2;
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    CHECK(player.bgPublished(3) == 0);
    patterns[3] = 0;

    // Removing one lane from a replacement set releases only the removed lane.
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    REQUIRE(player.bgPublished(3) == 2);
    RawMotionBuilder reduced(16);
    reduced.addLane(2, ParamId::TrackVolume, {{0.0f, 0.6f}});
    player.install(3, 0, reduced.finish());
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    CHECK(player.bgPublished(3) == 1);
    CHECK(sink.isActive(3, 2, ParamId::TrackVolume));
    CHECK(sink.valueOf(3, 2, ParamId::TrackVolume).override01 == Catch::Approx(0.6f));
    CHECK_FALSE(sink.isActive(3, 4, ParamId::TrackPan));

    // releaseAllBackground clears active background racks while leaving focused ModMatrix untouched.
    player.releaseAllBackground(fx, sink);
    CHECK(player.bgPublished(2) == 0);
    CHECK(player.bgPublished(3) == 0);
    CHECK(player.bgPublished(5) == 0);
    CHECK(player.published() == 1);
    CHECK(focusedMatrix.modulated(2, ParamId::TrackVolume));

    // releaseAll(matrix, fx, sink) clears both focused ModMatrix and background racks.
    player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    REQUIRE(player.bgPublished(2) == 2);
    player.releaseAll(focusedMatrix, fx, sink);
    CHECK(player.published() == 0);
    CHECK(player.bgPublished(2) == 0);
    CHECK_FALSE(focusedMatrix.modulated(2, ParamId::TrackVolume));

    // reset() clears published, bgPublished, playheadSteps, and refused.
    player.process(makeCtx(true, 1.0), makeTiming(0, 0, 0.0), focusedMatrix);
    player.processBackgroundRacks(makeCtx(true, 1.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx, sink);
    REQUIRE(player.published() == 1);
    REQUIRE(player.bgPublished(2) == 2);
    REQUIRE(player.playheadSteps() > 0.0);
    REQUIRE(player.refused() > 0u);
    player.reset();
    CHECK(player.published() == 0);
    CHECK(player.bgPublished(2) == 0);
    CHECK(player.bgPublished(3) == 0);
    CHECK(player.playheadSteps() == 0.0);
    CHECK(player.refused() == 0u);
}

TEST_CASE("b7a.r3.motion: FX Track/Rack/SendA/SendB modulation, deltas, type/slot swaps, and release",
          "[b7a-r3][engine][motion][fx]")
{
    FxSlotBank fx;
    banktest::build(fx);
    fx.setFocusedRack(0);

    const int gainInsert = fx::typeIndexOf(fx.types(fx::SlotKind::Insert), "gainTest");
    const int gainSend = fx::typeIndexOf(fx.types(fx::SlotKind::Send), "gainTest");
    const int altInsert = findAltType(fx, fx::SlotKind::Insert, gainInsert);
    const int altSend = findAltType(fx, fx::SlotKind::Send, gainSend);
    REQUIRE(gainInsert >= 0);
    REQUIRE(gainSend >= 0);
    REQUIRE(altInsert >= 0);
    REQUIRE(altSend >= 0);

    MotionPlayer player;
    RecordingSink sink;
    std::array<std::uint8_t, base::kScenes> patterns{};
    std::array<const double*, base::kScenes> origins{};

    SECTION("Track FX: unallocated/off skips, delta amount, duplicate dedup, type swap, physical slot swap, release")
    {
        RawMotionBuilder m(16);
        m.addLane(1, ParamId::Fx1P1, {{0.0f, 0.75f}});
        m.addLane(1, ParamId::Fx1P1, {{0.0f, 0.75f}}); // duplicate updates in place
        player.install(3, 0, m.finish());

        // Unallocated chain (p < 0) skips cleanly.
        REQUIRE(fx.insertSlotForRack(3, 1, 0) < 0);
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 0);

        // Allocated chain with slot Off (type < 0) skips cleanly.
        const int chainA = fx.allocateTrackChain(3, 1);
        REQUIRE(chainA >= 0);
        const int pA = sparseInsertSlot(chainA, 0);
        REQUIRE(fx.physicalSlot(pA).pending() == -1);
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 0);

        // Enable gainInsert at stored base 0.2f -> amount = 0.75f - 0.2f = +0.55f.
        REQUIRE(fx.setTrackType(3, 1, 0, gainInsert));
        REQUIRE(fx.setTrackKnob(3, 1, 0, gainInsert, 0, 0.2f));
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 1);
        CHECK(fx.effectiveTrack(3, 1, 0, 0) == Catch::Approx(0.2f));
        CHECK(fx.physicalSlot(pA).shell(gainInsert)->param(0) == Catch::Approx(0.75f));

        // Bump stored base to 0.4f before next tick: proves stored amount is 0.55f (0.4 + 0.55 = 0.95).
        REQUIRE(fx.setTrackKnob(3, 1, 0, gainInsert, 0, 0.4f));
        CHECK(fx.physicalSlot(pA).shell(gainInsert)->param(0) == Catch::Approx(0.95f));
        // Steady update recomputes delta = 0.75f - 0.4f = +0.35f.
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(fx.physicalSlot(pA).shell(gainInsert)->param(0) == Catch::Approx(0.75f));

        // Type change zeros previous type modulation before applying new type.
        REQUIRE(fx.setTrackType(3, 1, 0, altInsert));
        REQUIRE(fx.setTrackKnob(3, 1, 0, altInsert, 0, 0.3f));
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(fx.physicalSlot(pA).shell(altInsert)->param(0) == Catch::Approx(0.75f));
        REQUIRE(fx.setTrackType(3, 1, 0, gainInsert));
        CHECK(fx.physicalSlot(pA).shell(gainInsert)->param(0) == Catch::Approx(0.4f));

        // Restore active publication on pA, then swap physical chain for (3, 1) to chainB != chainA.
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(fx.physicalSlot(pA).shell(gainInsert)->param(0) == Catch::Approx(0.75f));

        REQUIRE(fx.releaseTrackChain(3, 1));
        const int stolenChain = fx.allocateTrackChain(7, 0);
        REQUIRE(stolenChain == chainA);
        REQUIRE(fx.setTrackType(7, 0, 0, gainInsert));
        REQUIRE(fx.setTrackKnob(7, 0, 0, gainInsert, 0, 0.15f));

        const int chainB = fx.allocateTrackChain(3, 1);
        REQUIRE(chainB >= 0);
        REQUIRE(chainB != chainA);
        const int pB = sparseInsertSlot(chainB, 0);
        REQUIRE(fx.setTrackType(3, 1, 0, gainInsert));
        REQUIRE(fx.setTrackKnob(3, 1, 0, gainInsert, 0, 0.3f));

        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(fx.physicalSlot(pB).shell(gainInsert)->param(0) == Catch::Approx(0.75f));
        CHECK(fx.effectiveTrack(3, 1, 0, 0) == Catch::Approx(0.3f));
        CHECK(fx.physicalSlot(pA).shell(gainInsert)->param(0) == Catch::Approx(0.15f));

        // Removing pattern releases Track FX modulation back to stored base.
        player.install(3, 0, nullptr);
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 0);
        CHECK(fx.physicalSlot(pB).shell(gainInsert)->param(0) == Catch::Approx(0.3f));
    }

    SECTION("Rack, SendA, and SendB FX: off skips, delta amounts, duplicate dedup, type swaps, and release")
    {
        const int sRack = rackSlot(3, 0);
        const int sSendA = sendASlot(0);
        const int sSendB = sendBSlot(0);

        RawMotionBuilder m(16);
        m.addLane(0, ParamId::RackFx1P1, {{0.0f, 0.65f}});
        m.addLane(0, ParamId::RackFx1P1, {{0.0f, 0.65f}}); // duplicate dedup
        m.addLane(0, ParamId::SendAFx1P1, {{0.0f, 0.55f}});
        m.addLane(0, ParamId::SendBFx1P1, {{0.0f, 0.30f}});
        player.install(3, 0, m.finish());

        // All three slots Off -> skip cleanly.
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 0);

        fx.setType(sRack, gainInsert);
        fx.setKnob(sRack, gainInsert, 0, 0.25f);
        fx.setType(sSendA, gainSend);
        fx.setKnob(sSendA, gainSend, 0, 0.20f);
        fx.setType(sSendB, gainSend);
        fx.setKnob(sSendB, gainSend, 0, 0.80f);

        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 3);
        CHECK(fx.effective(sRack, 0) == Catch::Approx(0.25f));
        CHECK(fx.effective(sSendA, 0) == Catch::Approx(0.20f));
        CHECK(fx.effective(sSendB, 0) == Catch::Approx(0.80f));
        CHECK(fx.slot(sRack).shell(gainInsert)->param(0) == Catch::Approx(0.65f));
        CHECK(fx.slot(sSendA).shell(gainSend)->param(0) == Catch::Approx(0.55f));
        CHECK(fx.slot(sSendB).shell(gainSend)->param(0) == Catch::Approx(0.30f));

        // Bump stored bases to prove amounts equal val01 - oldEffective (+0.40, +0.35, -0.50).
        fx.setKnob(sRack, gainInsert, 0, 0.35f);
        fx.setKnob(sSendA, gainSend, 0, 0.30f);
        fx.setKnob(sSendB, gainSend, 0, 0.70f);
        CHECK(fx.slot(sRack).shell(gainInsert)->param(0) == Catch::Approx(0.75f));
        CHECK(fx.slot(sSendA).shell(gainSend)->param(0) == Catch::Approx(0.65f));
        CHECK(fx.slot(sSendB).shell(gainSend)->param(0) == Catch::Approx(0.20f));

        // Steady update recomputes deltas against new stored bases.
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(fx.slot(sRack).shell(gainInsert)->param(0) == Catch::Approx(0.65f));
        CHECK(fx.slot(sSendA).shell(gainSend)->param(0) == Catch::Approx(0.55f));
        CHECK(fx.slot(sSendB).shell(gainSend)->param(0) == Catch::Approx(0.30f));

        // Type changes on Rack, SendA, SendB zero out previous type modulation before applying new types.
        fx.setType(sRack, altInsert);
        fx.setKnob(sRack, altInsert, 0, 0.10f);
        fx.setType(sSendA, altSend);
        fx.setKnob(sSendA, altSend, 0, 0.35f);
        fx.setType(sSendB, altSend);
        fx.setKnob(sSendB, altSend, 0, 0.60f);
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(fx.slot(sRack).shell(altInsert)->param(0) == Catch::Approx(0.65f));
        CHECK(fx.slot(sSendA).shell(altSend)->param(0) == Catch::Approx(0.55f));
        CHECK(fx.slot(sSendB).shell(altSend)->param(0) == Catch::Approx(0.30f));

        // Switch back to gain* types -> unmodulated stored bases; re-apply, then clear pattern to verify release.
        fx.setType(sRack, gainInsert);
        fx.setType(sSendA, gainSend);
        fx.setType(sSendB, gainSend);
        CHECK(fx.slot(sRack).shell(gainInsert)->param(0) == Catch::Approx(0.35f));
        CHECK(fx.slot(sSendA).shell(gainSend)->param(0) == Catch::Approx(0.30f));
        CHECK(fx.slot(sSendB).shell(gainSend)->param(0) == Catch::Approx(0.70f));

        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(fx.slot(sRack).shell(gainInsert)->param(0) == Catch::Approx(0.65f));
        CHECK(fx.slot(sSendA).shell(gainSend)->param(0) == Catch::Approx(0.55f));
        CHECK(fx.slot(sSendB).shell(gainSend)->param(0) == Catch::Approx(0.30f));

        player.install(3, 0, nullptr);
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 0);
        CHECK(fx.slot(sRack).shell(gainInsert)->param(0) == Catch::Approx(0.35f));
        CHECK(fx.slot(sSendA).shell(gainSend)->param(0) == Catch::Approx(0.30f));
        CHECK(fx.slot(sSendB).shell(gainSend)->param(0) == Catch::Approx(0.70f));
    }
}

TEST_CASE("b7a.r3.motion: NaN/Inf, empty points, stepped/equal-step, invalid lanes, dedup, and kMaxPublished cap",
          "[b7a-r3][engine][motion]")
{
    SECTION("motionValueAt edge cases")
    {
        MotionLaneData empty{};
        CHECK(motionValueAt(empty, 2.0) == 0.0f);

        const std::array<MotionPoint, 2> dupPts{{{2.0f, 0.25f}, {2.0f, 0.75f}}};
        MotionLaneData equalStep{};
        equalStep.points = dupPts;
        CHECK(motionValueAt(equalStep, 1.0) == Catch::Approx(0.25f));
        CHECK(motionValueAt(equalStep, 2.0) == Catch::Approx(0.25f));
        CHECK(motionValueAt(equalStep, 3.0) == Catch::Approx(0.75f));

        const std::array<MotionPoint, 2> steppedPts{{{0.0f, 0.2f}, {4.0f, 0.8f}}};
        MotionLaneData stepped{};
        stepped.stepped = true;
        stepped.points = steppedPts;
        CHECK(motionValueAt(stepped, 2.0) == Catch::Approx(0.2f));
        CHECK(motionValueAt(stepped, 4.0) == Catch::Approx(0.8f));

        MotionLaneData linear{};
        linear.stepped = false;
        linear.points = steppedPts;
        CHECK(motionValueAt(linear, 2.0) == Catch::Approx(0.5f));
    }

    SECTION("NaN coerced to 0, Inf preserved, invalid track/dest skipped, empty replacement clears mask")
    {
        MotionPlayer player;
        FxSlotBank fx;
        RecordingSink sink;
        std::array<std::uint8_t, base::kScenes> patterns{};
        std::array<const double*, base::kScenes> origins{};

        RawMotionBuilder m(16);
        m.addLane(0, ParamId::TrackVolume, {{0.0f, std::numeric_limits<float>::quiet_NaN()}});
        m.addLane(1, ParamId::TrackVolume, {{0.0f, std::numeric_limits<float>::infinity()}});
        m.addLane(2, ParamId::TrackVolume, {{0.0f, -std::numeric_limits<float>::infinity()}});
        m.addLane(static_cast<std::uint8_t>(base::kTracks), ParamId::TrackVolume, {{0.0f, 0.5f}});
        m.addLane(3, engine::mod::kNoDest, {{0.0f, 0.5f}});
        m.addLane(4, ParamId::TrackPan, {{0.0f, 0.3f}});
        m.addLane(4, ParamId::TrackPan, {{0.0f, 0.7f}}); // duplicate updates in place
        player.install(3, 0, m.finish());

        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 4);
        CHECK(sink.valueOf(3, 0, ParamId::TrackVolume).override01 == 0.0f);
        CHECK(std::isinf(sink.valueOf(3, 1, ParamId::TrackVolume).override01));
        CHECK(sink.valueOf(3, 1, ParamId::TrackVolume).override01 > 0.0f);
        CHECK(std::isinf(sink.valueOf(3, 2, ParamId::TrackVolume).override01));
        CHECK(sink.valueOf(3, 2, ParamId::TrackVolume).override01 < 0.0f);
        CHECK(sink.valueOf(3, 4, ParamId::TrackPan).override01 == Catch::Approx(0.7f));

        // Replace with only invalid lanes: releases prior 4 entries and clears bgPublishedMask_ bit.
        RawMotionBuilder invalidOnly(16);
        invalidOnly.addLane(static_cast<std::uint8_t>(base::kTracks), ParamId::TrackVolume, {{0.0f, 0.5f}});
        invalidOnly.addLane(0, engine::mod::kNoDest, {{0.0f, 0.5f}});
        player.install(3, 0, invalidOnly.finish());
        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == 0);
        player.install(3, 0, nullptr);
        sink.clearLog();
        CHECK_FALSE(player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns,
                                                  origins, fx, sink));
        CHECK(sink.releaseCalls == 0);
    }

    SECTION("kMaxPublished cap increments refused() while in-place dedup at cap still succeeds")
    {
        static constexpr std::array<ParamId, engine::mod::kModDestsPerTrack> kDests{{
            ParamId::TrackVolume,
            ParamId::TrackPan,
            ParamId::SendAmount,
            ParamId::SendAmountB,
            ParamId::PlaybackPitch,
            ParamId::EnvVelocity,
            ParamId::EnvAttack,
            ParamId::EnvHold,
            ParamId::EnvDecay,
            ParamId::EnvSustain,
            ParamId::EnvRelease,
            ParamId::RackVolume,
            ParamId::RackPan,
            ParamId::RackSendA,
            ParamId::RackSendB,
            ParamId::ProjectSendVolume,
        }};

        MotionPlayer player;
        FxSlotBank fx;
        RecordingSink sink;
        std::array<std::uint8_t, base::kScenes> patterns{};
        std::array<const double*, base::kScenes> origins{};

        RawMotionBuilder capSet(16);
        for (int t = 0; t < base::kTracks; ++t)
            for (const ParamId d : kDests)
                capSet.addLane(static_cast<std::uint8_t>(t), d, {{0.0f, 0.25f}});
        REQUIRE(static_cast<int>(capSet.laneStore.size()) == MotionPlayer::kMaxPublished);
        // Overflow distinct lane -> increments refused().
        capSet.addLane(0, ParamId::ProjectSendBVolume, {{0.0f, 0.9f}});
        // Duplicate at n == kMaxPublished -> updates in place without incrementing refused().
        capSet.addLane(0, ParamId::TrackVolume, {{0.0f, 0.88f}});
        player.install(3, 0, capSet.finish());

        player.processBackgroundRacks(makeCtx(true, 0.0), makeTiming(0, 0, 0.0), 0, 0xFFFFu, patterns, origins, fx,
                                      sink);
        CHECK(player.bgPublished(3) == MotionPlayer::kMaxPublished);
        CHECK(player.refused() == 1u);
        CHECK(sink.valueOf(3, 0, ParamId::TrackVolume).override01 == Catch::Approx(0.88f));
        CHECK_FALSE(sink.isActive(3, 0, ParamId::ProjectSendBVolume));
    }
}

TEST_CASE("b7a.r3.engine: concurrent Rack 0/5 motion, focus handoff touchAll, and prepare reset",
          "[b7a-r3][engine][motion]")
{
    auto eng = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg{};
    eng->prepare(cfg);

    const int fxType = findAltType(eng->fx(), fx::SlotKind::Insert, -1);
    REQUIRE(fxType >= 0);

    engine::mix::StripParams strip{};
    strip.volume = 100;
    eng->mixer().setStrip(0, 2, strip, 0);
    eng->mixer().setStrip(5, 2, strip, 0);

    const int chain0 = eng->fx().allocateTrackChain(0, 2);
    const int chain5 = eng->fx().allocateTrackChain(5, 2);
    REQUIRE(chain0 >= 0);
    REQUIRE(chain5 >= 0);
    const int p0 = sparseInsertSlot(chain0, 0);
    const int p5 = sparseInsertSlot(chain5, 0);
    REQUIRE(eng->fx().setTrackType(0, 2, 0, fxType));
    REQUIRE(eng->fx().setTrackType(5, 2, 0, fxType));
    REQUIRE(eng->fx().setTrackKnob(0, 2, 0, fxType, 0, 0.2f));
    REQUIRE(eng->fx().setTrackKnob(5, 2, 0, fxType, 0, 0.2f));

    RawMotionBuilder rack5Full(16);
    rack5Full.addLane(2, ParamId::TrackVolume, {{0.0f, 0.5f}});
    rack5Full.addLane(2, ParamId::Fx1P1, {{0.0f, 0.8f}});
    eng->motion().install(5, 0, rack5Full.finish());

    eng->transport().command(engine::TransportCmd{engine::TransportCmd::Play, 0.0});
    runEngineBlocks(*eng, 2);

    REQUIRE(eng->currentScene() == 0);
    REQUIRE(((eng->emitRacksMask() >> 5) & 1u) != 0u);
    CHECK(eng->motion().bgPublished(5) == 2);
    CHECK(eng->motion().published() == 0);
    const int bgVol = static_cast<int>(eng->mixer().applied(5, 2).volume);
    CHECK(bgVol >= 63);
    CHECK(bgVol <= 64);
    CHECK(eng->mixer().applied(0, 2).volume == 100);
    CHECK(eng->fx().physicalSlot(p5).shell(fxType)->param(0) == Catch::Approx(0.8f));
    CHECK(eng->fx().physicalSlot(p0).shell(fxType)->param(0) == Catch::Approx(0.2f));

    // Focus Rack 5 via switcher -> stepModulation() releases background Rack 5 and calls matrix_.touchAll().
    eng->switcher().setUnit(engine::seq::SwitchUnit::Off);
    eng->switcher().request(5, 0);
    runEngineBlocks(*eng, 2);

    REQUIRE(eng->currentScene() == 5);
    CHECK(eng->motion().bgPublished(5) == 0);
    CHECK(eng->motion().published() == 2);
    CHECK(eng->matrix().modulated(2, ParamId::TrackVolume));
    CHECK(eng->fx().physicalSlot(p5).shell(fxType)->param(0) == Catch::Approx(0.8f));
    const int focusedVol = static_cast<int>(eng->mixer().applied(5, 2).volume);
    CHECK(focusedVol >= 63);
    CHECK(focusedVol <= 64);
    CHECK(eng->mixer().applied(0, 2).volume == 100);

    // Re-prepare Engine -> motion_.reset() clears all published, background, playhead, and refused state.
    eng->prepare(cfg);
    CHECK(eng->motion().published() == 0);
    CHECK(eng->motion().bgPublished(5) == 0);
    CHECK(eng->motion().playheadSteps() == 0.0);
    CHECK(eng->motion().refused() == 0u);
}

TEST_CASE("b7a.r3.bridge: EngineMsg <= 32 ABI and single-threaded seqlock armed-mute drain", "[b7a-r3][engine][bridge]")
{
    CHECK(sizeof(engine::bridge::EngineMsg) <= 32u);
    CHECK(std::variant_size_v<engine::bridge::EngineMsg> == 9u);
    CHECK(std::is_trivially_copyable_v<engine::bridge::EngineMsg>);
    CHECK_FALSE(std::is_constructible_v<engine::bridge::EngineMsg, engine::bridge::MuteLatchMsg>);

    auto eng = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg{};
    eng->prepare(cfg);
    engine::bridge::EngineBridge bridge{*eng};
    eng->switcher().setPatternLength(0, 0, 1);

    const std::uint16_t rackA = 0x1235u;
    const auto trackA = deriveTrackMasks(rackA);
    bridge.setArmedMutes(rackA, trackA);
    bridge.drain(*eng);

    BlockBuffers::Timing timing{};
    const auto r1 = eng->switcher().advance(makeCtx(true, 0.0, 0.30), timing);
    REQUIRE(r1.muteLatchCommitted);
    CHECK(r1.committedRackMuteMask == rackA);
    CHECK(r1.committedTrackMuteMask == trackA);

    // Calling drain() again without a new bridge update is a no-op and must not overwrite a direct switcher write.
    const std::uint16_t rackB = 0x00A1u;
    const auto trackB = deriveTrackMasks(rackB);
    eng->switcher().setArmedMutes(rackB, trackB);
    bridge.drain(*eng);

    const auto r2 = eng->switcher().advance(makeCtx(true, 0.30, 0.30), timing);
    REQUIRE(r2.muteLatchCommitted);
    CHECK(r2.committedRackMuteMask == rackB);
    CHECK(r2.committedTrackMuteMask == trackB);
}

TEST_CASE("b7a.r3.bridge: multi-threaded TSan seqlock armed-mute stress test", "[b7a-r3][engine][bridge][tsan]")
{
    auto eng = std::make_unique<engine::Engine>();
    engine::EngineConfig cfg{};
    eng->prepare(cfg);
    engine::bridge::EngineBridge bridge{*eng};
    eng->switcher().setPatternLength(0, 0, 1);

    constexpr int kIterations = 25000;
    constexpr std::uint16_t kSentinelRack = 0x5A3Du;
    const auto kSentinelTrack = deriveTrackMasks(kSentinelRack);

    std::atomic<bool> producerDone{false};
    std::atomic<bool> tornObserved{false};
    std::atomic<std::uint64_t> snapshotsObserved{0};

    std::thread producer(
        [&]()
        {
            for (int i = 1; i <= kIterations; ++i)
            {
                const auto rackMask = static_cast<std::uint16_t>((static_cast<unsigned>(i) & 0xFFFEu) | 1u);
                const auto trackMask = deriveTrackMasks(rackMask);
                bridge.setArmedMutes(rackMask, trackMask);
            }
            bridge.setArmedMutes(kSentinelRack, kSentinelTrack);
            producerDone.store(true, std::memory_order_release);
        });

    std::uint16_t lastRack = 0;
    std::array<std::uint16_t, base::kRacks> lastTrack{};
    double ppq = 0.0;
    BlockBuffers::Timing timing{};

    auto pollOnce = [&]()
    {
        bridge.drain(*eng);
        const auto res = eng->switcher().advance(makeCtx(true, ppq, 0.30), timing);
        ppq += 0.30;
        if (res.muteLatchCommitted)
        {
            if (! coherentSnapshot(res.committedRackMuteMask, res.committedTrackMuteMask))
                tornObserved.store(true, std::memory_order_relaxed);
            snapshotsObserved.fetch_add(1u, std::memory_order_relaxed);
            lastRack = res.committedRackMuteMask;
            lastTrack = res.committedTrackMuteMask;
        }
    };

    while (! producerDone.load(std::memory_order_acquire))
        pollOnce();

    producer.join();
    pollOnce();

    CHECK_FALSE(tornObserved.load(std::memory_order_relaxed));
    CHECK(snapshotsObserved.load(std::memory_order_relaxed) > 0u);
    CHECK(lastRack == kSentinelRack);
    CHECK(lastTrack == kSentinelTrack);
}
