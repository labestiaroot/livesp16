// audio/bridge/SecondaryBridge in the plan's §16 P9 simulation gates (BridgeSim.h drives the real code):
//   ±300 ppm, USB bursts of 1 / 4 / 8 ms, jitter 0–2 ms, P ∈ {64, 128, 256}: 0 drops after lock, < 100 ppm rms rate
//   error; THD+N < −84 dB up to 15 kHz through the converter (both directions); unplug fade ≤ 6 ms without a click.
#include "BridgeSim.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cstdio>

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
