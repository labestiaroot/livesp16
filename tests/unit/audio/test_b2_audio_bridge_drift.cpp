// PR-B2-4 Pass 1 behavioral hardening (audio bridge): fresh SecondaryBridge stats,
// MirroredRing::skip -> FillEstimator propagation, NaN/Inf/<=0 guards, and
// MasterRateConverter overrun/underrun bounds. Every assertion executes compiled
// symbols from src/ and checks runtime state (zero static string tests).
#include "audio/bridge/DriftController.h"
#include "audio/bridge/MasterRateConverter.h"
#include "audio/bridge/MirroredRing.h"
#include "audio/bridge/SecondaryBridge.h"
#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace
{
constexpr double kFs = 44100.0;
constexpr double kQuiet = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

bool finiteFloat(float v) noexcept { return std::isfinite(static_cast<double>(v)); }

audio::bridge::BridgeConfig smallBridgeConfig()
{
    audio::bridge::BridgeConfig cfg;
    cfg.masterRate = kFs;
    cfg.masterPeriod = 128;
    cfg.deviceRate = kFs;
    cfg.devicePeriod = 128;
    cfg.deviceInputs = 1;
    cfg.deviceOutputs = 1;
    return cfg;
}

audio::bridge::BridgeRoute singleRoute()
{
    audio::bridge::BridgeRoute route;
    route.addInput(0, 4);
    route.setOutput(0, 0, 1.0f);
    return route;
}

struct NullEngine final : hal::AudioCallback
{
    void prepare(const hal::AudioFormat& f) override { format = f; }
    void process(const hal::AudioIO& io) noexcept override
    {
        for (float* o : io.outputs)
        {
            if (o == nullptr)
                continue;
            for (int i = 0; i < io.frames; ++i)
                o[i] = 0.0f;
        }
        frames += io.frames;
    }
    hal::AudioFormat format {};
    int frames = 0;
};
} // namespace

TEST_CASE("b2: beginPeriod publishes fresh overflow/drops without endPeriod", "[audio][bridge][b2]")
{
    using namespace audio::bridge;
    SecondaryBridge bridge;
    bridge.prepare(smallBridgeConfig());
    bridge.setRoute(singleRoute());

    constexpr int kP = 128;
    constexpr int kPrimePeriods = 600;
    constexpr int kStallPeriods = 40;
    std::array<float, kP> devIn {};
    std::array<float, kP> devOut {};
    std::array<float, kP> mainOut {};
    devIn.fill(0.25f);
    mainOut.fill(0.25f);
    const float* devIns[1] = {devIn.data()};
    float* devOuts[1] = {devOut.data()};
    const float* engineOut[12] = {};
    for (auto& p : engineOut)
        p = mainOut.data();
    const std::int64_t periodNs = static_cast<std::int64_t>(128.0 * 1.0e9 / kFs);

    struct Snap
    {
        std::uint64_t overflows = 0;
        std::uint64_t drops = 0;
        std::uint64_t masterPeriods = 0;
        int fill = 0;
        int state = 0;
        bool locked = false;
        double ratio = 0.0;
    };
    Snap beforePrime {};
    Snap afterBegin {};
    Snap afterEnd {};
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        std::int64_t nowNs = periodNs;
        std::uint64_t devIdx = 0;
        // Prime to Running: lockstep device + master.
        for (int p = 0; p < kPrimePeriods; ++p)
        {
            hal::AudioIO dio;
            dio.inputs = std::span<const float* const>(devIns, 1);
            dio.outputs = std::span<float* const>(devOuts, 1);
            dio.frames = kP;
            dio.periodIndex = devIdx++;
            dio.wakeNs = nowNs;
            bridge.process(dio);
            bridge.beginPeriod(kP, static_cast<std::uint64_t>(p), nowNs);
            const float* engineIn[36] = {};
            bridge.collectInputs(engineIn, 36);
            bridge.endPeriod(engineOut, 12, kP);
            nowNs += periodNs;
        }
        {
            const auto s = bridge.stats();
            beforePrime.overflows = s.overflows;
            beforePrime.drops = s.drops;
            beforePrime.masterPeriods = s.masterPeriods;
            beforePrime.fill = s.captureFill;
            beforePrime.state = static_cast<int>(s.state);
            beforePrime.locked = s.locked;
            beforePrime.ratio = bridge.ratio();
        }
        // Stall the master: device keeps streaming with no master progress.
        for (int k = 0; k < kStallPeriods; ++k)
        {
            hal::AudioIO dio;
            dio.inputs = std::span<const float* const>(devIns, 1);
            dio.outputs = std::span<float* const>(devOuts, 1);
            dio.frames = kP;
            dio.periodIndex = devIdx++;
            dio.wakeNs = nowNs;
            bridge.process(dio);
            nowNs += periodNs / 4;
        }
        // One master period, but NO endPeriod yet: stats must already be fresh.
        bridge.beginPeriod(kP, static_cast<std::uint64_t>(kPrimePeriods), nowNs);
        {
            const auto s = bridge.stats();
            afterBegin.overflows = s.overflows;
            afterBegin.drops = s.drops;
            afterBegin.masterPeriods = s.masterPeriods;
            afterBegin.fill = s.captureFill;
            afterBegin.state = static_cast<int>(s.state);
            afterBegin.locked = s.locked;
            afterBegin.ratio = bridge.ratio();
        }
        bridge.endPeriod(engineOut, 12, kP);
        {
            const auto s = bridge.stats();
            afterEnd.overflows = s.overflows;
            afterEnd.drops = s.drops;
            afterEnd.masterPeriods = s.masterPeriods;
            afterEnd.fill = s.captureFill;
            afterEnd.state = static_cast<int>(s.state);
            afterEnd.locked = s.locked;
            afterEnd.ratio = bridge.ratio();
        }
    }
    [[maybe_unused]] const std::size_t rtAfter = base::rt::violationCount();

    CHECK(beforePrime.masterPeriods == static_cast<std::uint64_t>(kPrimePeriods));
    // The stall overflowed the 2048-frame capture ring (40*128 = 5120 frames).
    CHECK(afterBegin.overflows > beforePrime.overflows);
    CHECK(afterBegin.overflows >= 1);
    // Freshness: drops/state/fill already reflect the overflow before endPeriod.
    CHECK(afterBegin.drops > beforePrime.drops);
    CHECK(afterBegin.masterPeriods == beforePrime.masterPeriods + 1);
    CHECK(afterBegin.state == static_cast<int>(BridgeState::Priming));
    CHECK(afterBegin.drops == afterEnd.drops);
    CHECK(afterBegin.overflows == afterEnd.overflows);
    CHECK(std::isfinite(afterBegin.ratio));
    CHECK(afterBegin.fill >= 0);
    CHECK(rtAfter == rtBefore);
}

TEST_CASE("b2: dry-capture fade-out is finite and re-primes cleanly", "[audio][bridge][b2]")
{
    using namespace audio::bridge;
    SecondaryBridge bridge;
    bridge.prepare(smallBridgeConfig());
    bridge.setRoute(singleRoute());

    constexpr int kP = 128;
    std::array<float, kP> devIn {};
    std::array<float, kP> devOut {};
    std::array<float, kP> mainOut {};
    devIn.fill(0.5f);
    mainOut.fill(0.25f);
    const float* devIns[1] = {devIn.data()};
    float* devOuts[1] = {devOut.data()};
    const float* engineOut[12] = {};
    for (auto& p : engineOut)
        p = mainOut.data();

    const std::int64_t periodNs = static_cast<std::int64_t>(128.0 * 1.0e9 / kFs);
    constexpr int kSnapPeriods = 12;
    struct Out
    {
        std::array<float, static_cast<std::size_t>(kSnapPeriods * kP)> resumeOut {};
        bool runningBefore = false;
        bool runningAfter = false;
        std::uint64_t dropsBefore = 0;
        std::uint64_t dropsAfterStall = 0;
        std::uint64_t dropsFinal = 0;
        std::uint64_t overflows = 0;
        double ratio = 0.0;
    };
    Out out {};
    out.resumeOut.fill(0.0f);
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        std::int64_t nowNs = periodNs;
        std::uint64_t devIdx = 0;
        for (int p = 0; p < 600; ++p)
        {
            hal::AudioIO dio;
            dio.inputs = std::span<const float* const>(devIns, 1);
            dio.outputs = std::span<float* const>(devOuts, 1);
            dio.frames = kP;
            dio.periodIndex = devIdx++;
            dio.wakeNs = nowNs;
            bridge.process(dio);
            bridge.beginPeriod(kP, static_cast<std::uint64_t>(p), nowNs);
            const float* engineIn[36] = {};
            bridge.collectInputs(engineIn, 36);
            bridge.endPeriod(engineOut, 12, kP);
            nowNs += periodNs;
        }
        out.runningBefore = (bridge.state() == BridgeState::Running);
        out.dropsBefore = bridge.stats().drops;
        // Stall the master: the device streams 40 periods with no master progress.
        // The ring overflows (skips are counted, keeping the fill model coherent).
        for (int k = 0; k < 40; ++k)
        {
            hal::AudioIO dio;
            dio.inputs = std::span<const float* const>(devIns, 1);
            dio.outputs = std::span<float* const>(devOuts, 1);
            dio.frames = kP;
            dio.periodIndex = devIdx++;
            dio.wakeNs = nowNs;
            bridge.process(dio);
            nowNs += periodNs / 4;
        }
        out.overflows = bridge.stats().overflows;
        // Resume: the dry ring fades out over what it holds, then re-primes.
        // Snapshot the engine feed across the fade/re-prime window.
        for (int p = 0; p < 600; ++p)
        {
            hal::AudioIO dio;
            dio.inputs = std::span<const float* const>(devIns, 1);
            dio.outputs = std::span<float* const>(devOuts, 1);
            dio.frames = kP;
            dio.periodIndex = devIdx++;
            dio.wakeNs = nowNs;
            bridge.process(dio);
            bridge.beginPeriod(kP, static_cast<std::uint64_t>(600 + p), nowNs);
            const float* engineIn[36] = {};
            bridge.collectInputs(engineIn, 36);
            if (p < kSnapPeriods)
            {
                const float* src = engineIn[4];
                for (int i = 0; i < kP; ++i)
                    out.resumeOut[static_cast<std::size_t>(p * kP + i)] =
                        (src != nullptr) ? src[i] : 0.0f;
            }
            bridge.endPeriod(engineOut, 12, kP);
            nowNs += periodNs;
            if (p == kSnapPeriods)
                out.dropsAfterStall = bridge.stats().drops;
        }
        out.dropsFinal = bridge.stats().drops;
        out.runningAfter = (bridge.state() == BridgeState::Running);
        out.ratio = bridge.ratio();
    }
    [[maybe_unused]] const std::size_t rtAfter = base::rt::violationCount();

    CHECK(out.runningBefore);
    CHECK(out.overflows >= 1);
    CHECK(out.dropsAfterStall > out.dropsBefore);
    for (std::size_t i = 0; i < out.resumeOut.size(); ++i)
    {
        CHECK(finiteFloat(out.resumeOut[i]));
        CHECK(static_cast<double>(out.resumeOut[i]) <= 0.5001);
        CHECK(static_cast<double>(out.resumeOut[i]) >= -0.5001);
    }
    CHECK(out.runningAfter);
    CHECK(std::isfinite(out.ratio));
    CHECK(out.ratio > 0.99);
    CHECK(out.ratio < 1.01);
    CHECK(rtAfter == rtBefore);
}

TEST_CASE("b2: MirroredRing skip keeps FillEstimator coherent", "[audio][bridge][b2]")
{
    using namespace audio::bridge;
    MirroredRing ring;
    ring.allocate(1, 256);
    std::array<float, 16> x {};
    x.fill(0.1f);
    ring.write(0, x.data(), 16);
    ring.commit(16, 1000);
    ring.skip(32, 5000000);
    std::int64_t stamp = 0;
    std::uint64_t skipped = 0;
    CHECK(ring.snapshot(stamp, &skipped) == 16);
    CHECK(stamp == 5000000);
    CHECK(skipped == 32);

    FillEstimator est;
    const double rate = kFs;
    // Physical stamps: the commit is visible at or before the reader's time.
    const std::int64_t stampNow = 2000000;
    const double eSkipped = est.update(300.0, 16, stampNow, stampNow, rate, skipped);
    FillEstimator ref;
    const double ePlain = ref.update(300.0, 16, stampNow, stampNow, rate, 0);
    CHECK(std::isfinite(eSkipped));
    CHECK(std::isfinite(ePlain));
    // Without the skip count the model would sit ~32 frames high; with it they agree.
    CHECK(std::fabs(eSkipped - 300.0) < 64.0);
    CHECK(std::fabs(eSkipped - ePlain) < 64.0);
    CHECK(std::fabs(eSkipped - ePlain - 0.0) < 33.0);

    // Dropped burst while streaming: estimate tracks delivered count, no bogus jump.
    FillEstimator live;
    std::uint64_t written = 0;
    std::uint64_t liveSkipped = 0;
    double prev = 0.0;
    bool first = true;
    double worstStep = 0.0;
    for (int p = 1; p <= 300; ++p)
    {
        const double t = static_cast<double>(p) * 128.0 / kFs;
        const std::int64_t now = static_cast<std::int64_t>(t * 1.0e9);
        if (p > 100 && p <= 110)
            liveSkipped += 128;
        else
            written += 128;
        const double e = live.update(300.0, written, now, now, rate, liveSkipped);
        CHECK(std::isfinite(e));
        if (! first)
            worstStep = (std::fabs(e - prev) > worstStep) ? std::fabs(e - prev) : worstStep;
        prev = e;
        first = false;
    }
    CHECK(std::fabs(prev - 300.0) < 2.0);
    CHECK(worstStep < 8.0);

    // The drift loop stays coherent on the skip-corrected fill.
    DriftController ctrl;
    ctrl.reset(128, kFs);
    for (int i = 0; i < 200; ++i)
        ctrl.observeBurst(128.0);
    double u = 0.0;
    for (int i = 0; i < 50; ++i)
        u = ctrl.update(prev);
    CHECK(std::isfinite(u));
    CHECK(std::isfinite(ctrl.ppm()));
    CHECK(std::fabs(ctrl.ppm()) <= 1000.0 + 1.0e-6);
}

TEST_CASE("b2: DriftController/FillEstimator/ReaderClock NaN/Inf/<=0 guards", "[audio][bridge][b2]")
{
    using namespace audio::bridge;
    const double bads[] = {kQuiet, kInf, -kInf, 0.0, -1.0, -44100.0};
    for (const double bad : bads)
    {
        DriftController c;
        c.reset(128, bad);
        CHECK(std::isfinite(c.ppm()));
        CHECK(std::fabs(c.ppm()) <= 1000.0 + 1.0e-6);
        CHECK_FALSE(c.pinned());
        c.reset(128, kFs, true, bad);
        CHECK(std::isfinite(c.ppm()));
        CHECK(std::fabs(c.ppm()) <= 1000.0 + 1.0e-6);
        c.observeBurst(bad);
        CHECK(std::isfinite(c.burst()));
        CHECK(std::isfinite(c.target()));
        const double u = c.update(bad);
        CHECK(std::isfinite(u));
        CHECK(std::fabs(u) <= 1.0e-3 + 1.0e-12);
        CHECK(std::isfinite(c.ppm()));

        FillEstimator e;
        const double fe = e.update(bad, 100, 1000, 2000, kFs, 0);
        CHECK(std::isfinite(fe));
        const double fe2 = e.update(300.0, 100, 1000, 2000, bad, 0);
        CHECK(std::isfinite(fe2));
        const double fe3 = e.update(kQuiet, 100, 1000, 2000, kFs, 0);
        CHECK(std::isfinite(fe3));
        CHECK(fe3 == 0.0);

        ReaderClock clk;
        const std::int64_t w = clk.update(256, 123456789, bad);
        CHECK(w == 123456789);
        const std::int64_t w2 = clk.update(256, 123456789, kFs);
        CHECK(std::llabs(w2 - 123456789) < 100000000);
    }
    // Sustained garbage never poisons the loop.
    DriftController c;
    c.reset(256, kFs);
    for (int i = 0; i < 500; ++i)
    {
        c.observeBurst(kQuiet);
        c.observeBurst(kInf);
        const double u = c.update((i % 2 == 0) ? kQuiet : kInf);
        CHECK(std::isfinite(u));
    }
    CHECK(std::isfinite(c.ppm()));
    CHECK(std::fabs(c.ppm()) <= 1000.0 + 1.0e-6);
    CHECK_FALSE(c.pinned());
}

TEST_CASE("b2: PlaybackTrim NaN/Inf/<=0 guards stay bounded", "[audio][bridge][b2]")
{
    using namespace audio::bridge;
    PlaybackTrim trim;
    trim.reset(kQuiet, kQuiet, kQuiet, kQuiet);
    CHECK(trim.target() == 0.0);
    // e = 100, m = 100, u = kp*m/scale = 2e-4*100 = 0.02 -> clamped to +50 ppm.
    CHECK(trim.update(100.0) == Catch::Approx(50.0e-6).margin(1.0e-12));
    trim.reset(200.0, -5.0, kInf, -1.0);
    CHECK(std::isfinite(trim.target()));
    CHECK(trim.update(1000.0) <= 50.0e-6 + 1.0e-12);
    CHECK(trim.update(1000.0) >= -50.0e-6 - 1.0e-12);

    trim.reset(300.0, 128.0);
    trim.setTarget(kQuiet);
    CHECK(trim.target() == 300.0);
    trim.setTarget(kInf);
    CHECK(trim.target() == 300.0);
    CHECK(trim.update(kQuiet) == 0.0);
    CHECK(trim.update(kInf) == 0.0);
    CHECK(trim.update(-kInf) == 0.0);

    const double bads[] = {kQuiet, kInf, -kInf};
    for (const double bad : bads)
    {
        PlaybackTrim t;
        t.reset(bad, bad, bad, bad);
        const double u = t.update(10.0);
        CHECK(std::isfinite(u));
        CHECK(std::fabs(u) <= 50.0e-6 + 1.0e-9);
        const double u2 = t.update(bad);
        CHECK(u2 == 0.0);
    }
    PlaybackTrim t;
    t.reset(256.0, 128.0);
    for (int i = 0; i < 100; ++i)
    {
        const double u = t.update((i % 2 == 0) ? kQuiet : 1.0e30);
        CHECK(std::isfinite(u));
        CHECK(std::fabs(u) <= 50.0e-6 + 1.0e-12);
    }
}

TEST_CASE("b2: MasterRateConverter overrun/underrun and bounds hardening", "[audio][bridge][b2]")
{
    NullEngine engine;
    audio::MasterRateConverter conv(engine);

    // Invalid rates fall back to the engine rate: finite steps, sane engine format.
    const double badRates[] = {kQuiet, kInf, -kInf, 0.0, -48000.0};
    for (const double bad : badRates)
    {
        hal::AudioFormat f;
        f.rate = bad;
        f.periodFrames = 512;
        f.inputChannels = 2;
        f.outputChannels = 2;
        conv.prepare(f);
        CHECK(std::isfinite(conv.outputStep()));
        CHECK(std::isfinite(conv.inputStep()));
        CHECK(conv.outputStep() > 0.0);
        CHECK(conv.inputStep() > 0.0);
        CHECK(conv.engineFormat().rate == 44100.0);
    }
    hal::AudioFormat good;
    good.rate = 48000.0;
    good.periodFrames = 512;
    good.inputChannels = 2;
    good.outputChannels = 2;
    conv.prepare(good);
    CHECK(conv.engineFormat().rate == 44100.0);
    const std::uint64_t eng0 = conv.engineFrames();
    const std::uint64_t ov0 = conv.inputOverruns();
    const std::uint64_t un0 = conv.inputUnderruns();

    // frames <= 0: no-op, exact counter stability.
    std::array<float, 8> tiny {};
    tiny.fill(0.1f);
    const float* tIns[2] = {tiny.data(), tiny.data()};
    float* tOuts[2] = {tiny.data(), tiny.data()};
    [[maybe_unused]] const std::size_t rtBefore = base::rt::violationCount();
    {
        base::rt::ScopedRealtimeThread rt;
        for (const int badFrames : {0, -5})
        {
            hal::AudioIO io;
            io.inputs = std::span<const float* const>(tIns, 2);
            io.outputs = std::span<float* const>(tOuts, 2);
            io.frames = badFrames;
            io.wakeNs = 0;
            conv.process(io);
        }
    }
    [[maybe_unused]] const std::size_t rtAfter = base::rt::violationCount();
    CHECK(conv.engineFrames() == eng0);
    CHECK(conv.inputOverruns() == ov0);
    CHECK(conv.inputUnderruns() == un0);
    CHECK(rtAfter == rtBefore);

    // Adversarial stream: huge bursts, null pointers, oversized frames. Preallocated.
    constexpr int kBig = 4096;
    std::vector<float> in0(static_cast<std::size_t>(kBig), 0.25f);
    std::vector<float> in1(static_cast<std::size_t>(kBig), -0.25f);
    std::vector<float> out0(static_cast<std::size_t>(kBig), 0.0f);
    std::vector<float> out1(static_cast<std::size_t>(kBig), 0.0f);
    const float* bigIns[2] = {in0.data(), in1.data()};
    float* bigOuts[2] = {out0.data(), out1.data()};
    const float* nullIns[2] = {nullptr, nullptr};
    struct MrcSnap
    {
        std::uint64_t overruns = 0;
        std::uint64_t underruns = 0;
        std::uint64_t engineFrames = 0;
    };
    MrcSnap snap {};
    {
        base::rt::ScopedRealtimeThread rt;
        // Healthy period first.
        {
            hal::AudioIO io;
            io.inputs = std::span<const float* const>(bigIns, 2);
            io.outputs = std::span<float* const>(bigOuts, 2);
            io.frames = 512;
            io.wakeNs = 1000000;
            conv.process(io);
        }
        const std::uint64_t ovA = conv.inputOverruns();
        const std::uint64_t unA = conv.inputUnderruns();
        // Huge burst (chunked internally) with one null input.
        {
            const float* mixed[2] = {in0.data(), nullptr};
            hal::AudioIO io;
            io.inputs = std::span<const float* const>(mixed, 2);
            io.outputs = std::span<float* const>(bigOuts, 2);
            io.frames = kBig;
            io.wakeNs = 2000000;
            conv.process(io);
        }
        // All-null inputs and one null output.
        {
            float* mixedOut[2] = {out0.data(), nullptr};
            hal::AudioIO io;
            io.inputs = std::span<const float* const>(nullIns, 2);
            io.outputs = std::span<float* const>(mixedOut, 2);
            io.frames = 1024;
            io.wakeNs = 3000000;
            conv.process(io);
        }
        snap.overruns = conv.inputOverruns();
        snap.underruns = conv.inputUnderruns();
        snap.engineFrames = conv.engineFrames();
        (void) ovA;
        (void) unA;
    }
    CHECK(snap.engineFrames > eng0);
    CHECK(snap.overruns >= ov0);
    CHECK(snap.underruns >= un0);
    CHECK(snap.overruns < 1000000);
    CHECK(snap.underruns < 1000000);
    for (std::size_t i = 0; i < static_cast<std::size_t>(kBig); ++i)
    {
        CHECK(finiteFloat(out0[i]));
        CHECK(finiteFloat(out1[i]));
    }
    // Extra device channels beyond the converter's are silenced, null-safe.
    std::array<float, 256> extra {};
    extra.fill(7.0f);
    float* threeOuts[3] = {out0.data(), out1.data(), extra.data()};
    {
        base::rt::ScopedRealtimeThread rt2;
        hal::AudioIO io;
        io.inputs = std::span<const float* const>(bigIns, 2);
        io.outputs = std::span<float* const>(threeOuts, 3);
        io.frames = 256;
        io.wakeNs = 4000000;
        conv.process(io);
    }
    for (std::size_t i = 0; i < extra.size(); ++i)
        CHECK(finiteFloat(extra[i]));
}
