// audio/bridge/SecondaryBridge in the plan's §16 P9 simulation gates (BridgeSim.h drives the real code):
//   ±300 ppm, USB bursts of 1 / 4 / 8 ms, jitter 0–2 ms, P ∈ {64, 128, 256}: 0 drops after lock, < 100 ppm rms rate
//   error; THD+N < −84 dB up to 15 kHz through the converter (both directions); unplug fade ≤ 6 ms without a click.
#include "BridgeSim.h"
#include "audio/bridge/SecondaryBridge.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <span>
#include <vector>

using namespace bridgesim;

namespace
{
void matrix(int period)
{
    double worst = 0.0;
    for (const double ppm : {-300.0, 300.0})
        for (const double burst : {1.0, 4.0, 8.0})
            for (const double jitter : {0.0, 2.0})
            {
                Scenario s;
                s.ppm = ppm;
                s.period = period;
                s.burstMs = burst;
                s.jitterMs = jitter;
                s.seconds = 32.0;
                s.lockSeconds = 12.0;
                s.record = false;
                const Run r = simulate(s);
                INFO("ppm " << ppm << " P " << period << " burst " << burst << " ms jitter " << jitter
                            << " ms: drops " << r.end.drops - r.dropsAtLock << " play drops "
                            << r.end.playDrops - r.playDropsAtLock << " rms " << r.rmsRateErrorPpm << " mean "
                            << r.meanRateErrorPpm << " fill " << r.end.captureFill << "/" << r.end.captureTarget);
                CHECK(r.rtClean);
                CHECK(r.end.locked);
                CHECK(r.end.drops == r.dropsAtLock);
                CHECK(r.end.playDrops == r.playDropsAtLock);
                CHECK(r.end.overflows == 0);
                CHECK(r.rmsRateErrorPpm < 100.0);
                CHECK(std::fabs(r.end.ppm - ppm) < 25.0); // DRIFT
                worst = std::max(worst, r.rmsRateErrorPpm);
            }
    std::printf("bridge matrix P %d: worst rms rate error %.1f ppm\n", period, worst);
}
} // namespace

TEST_CASE("bridge: no drop after lock at P 64", "[audio][bridge][sim]") { matrix(64); }
TEST_CASE("bridge: no drop after lock at P 128", "[audio][bridge][sim]") { matrix(128); }
TEST_CASE("bridge: no drop after lock at P 256", "[audio][bridge][sim]") { matrix(256); }

TEST_CASE("bridge: THD+N through the bridge stays below -84 dB up to 15 kHz", "[audio][bridge][sim]")
{
    for (const double hz : {1000.0, 5000.0, 10000.0, 15000.0})
    {
        Scenario s;
        s.ppm = 300.0;
        s.period = 128;
        s.burstMs = 4.0;
        s.jitterMs = 1.0;
        s.seconds = 20.0;
        s.lockSeconds = 12.0;
        s.captureHz = hz;
        s.playHz = hz;
        const Run r = simulate(s);
        const double cap = thdn(r.capture, r.lockSample, static_cast<long>(r.capture.size()), hz, kFs);
        const double fd = kFs * (1.0 + s.ppm * 1e-6);
        const double play = thdn(r.playback, r.lockDeviceSample, static_cast<long>(r.playback.size()), hz, fd);
        INFO(hz << " Hz: capture " << cap << " dB, playback " << play << " dB");
        CHECK(cap < -84.0);
        CHECK(play < -84.0);
        std::printf("bridge THD+N %5.0f Hz: capture %.1f dB, playback %.1f dB\n", hz, cap, play);
    }
}

TEST_CASE("bridge: SecondaryBridge AtomicRatio publish/load round-trips cleanly under drift", "[audio][bridge][ratio]")
{
    CHECK(audio::bridge::SecondaryBridge::isRatioLockFree());

    audio::bridge::SecondaryBridge bridge;
    audio::bridge::BridgeConfig cfg;
    cfg.masterPeriod = 128;
    cfg.devicePeriod = 128;
    cfg.deviceInputs = 2;
    cfg.deviceOutputs = 2;
    bridge.prepare(cfg);
    CHECK(std::isfinite(bridge.ratio()));
    CHECK(bridge.ratio() > 0.9);
    CHECK(bridge.ratio() < 1.1);

    std::array<float, 128> zeros {};
    std::array<const float*, 12> engineOut {};
    for (auto& p : engineOut)
        p = zeros.data();
    std::array<const float*, 36> engineIn {};
    std::vector<double> ratios(64, 0.0);
    {
        base::rt::ScopedRealtimeThread rt;
        for (int p = 0; p < 64; ++p)
        {
            const auto nowNs = static_cast<std::int64_t>(p * 128) * 1000000000LL / static_cast<std::int64_t>(kFs);
            bridge.beginPeriod(128, static_cast<std::uint64_t>(p), nowNs);
            bridge.collectInputs(engineIn.data(), 36);
            bridge.endPeriod(engineOut.data(), 12, 128);
            ratios[static_cast<std::size_t>(p)] = bridge.ratio();
        }
    }
    for (double v : ratios)
    {
        CHECK(std::isfinite(v));
        CHECK(v > 0.99);
        CHECK(v < 1.01);
    }
    const double published = bridge.ratio();
    const double correctionPpm = bridge.stats().correctionPpm;
    CHECK(correctionPpm == Catch::Approx((published - 1.0) * 1.0e6).margin(1.0));

    Scenario s;
    s.ppm = 200.0;
    s.period = 128;
    s.burstMs = 4.0;
    s.jitterMs = 1.0;
    s.seconds = 20.0;
    s.lockSeconds = 12.0;
    const Run r = simulate(s);
    CHECK(r.rtClean);
    CHECK(r.end.locked);
    for (double v : r.ratios)
    {
        CHECK(std::isfinite(v));
        CHECK(v > 0.99);
        CHECK(v < 1.01);
    }
}
