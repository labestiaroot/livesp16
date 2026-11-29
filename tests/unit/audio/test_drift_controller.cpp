// audio/bridge/DriftController against the plan's §8.3 stress matrix, frames counted (the converter itself is
// covered by test_bridge_sim): a secondary clock ±300 ppm off, its capture delivered in URB bursts of 1 / 4 / 8 ms,
// the master and the device thread waking up to 0–2 ms late, master periods of 64 / 128 / 256 frames.
// Gates: no dry period after lock, < 100 ppm rms rate error after lock (worst case measured 30 ppm), the mean within
// 25 ppm over 30 … 120 s (the slow track loop still settling).
#include "audio/bridge/DriftController.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>

using audio::bridge::DriftController;

namespace
{
struct Case
{
    double ppm;
    int period;
    double burstMs;
    double jitterMs;
};

struct Result
{
    int dry = 0;
    double minFill = 1e9, maxFill = -1e9;
    double rmsPpm = 0.0;  // rms of (ratio − true ratio) after lock
    double biasPpm = 0.0; // mean of the same
    bool locked = false;
};

Result simulate(const Case& k, double seconds, double seedPpm = 0.0, unsigned seed = 7)
{
    const double fs = 44100.0, fd = fs * (1.0 + k.ppm * 1e-6);
    const int urb = static_cast<int>(std::lround(k.burstMs * 1e-3 * fd)); // frames per URB burst
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> late(0.0, k.jitterMs * 1e-3);
    DriftController c;
    c.reset(k.period, fs, seedPpm != 0.0, seedPpm);
    double consumed = 0.0;   // device frames the master has read
    long long delivered = 0; // device frames T_usb has pushed
    long long nextUrb = urb; // the frame count at which the next URB completes
    double wake = -1.0;      // when T_usb wakes for it (poll returns, late by up to jitter); −1 = not yet drawn
    bool primed = false;
    Result r;
    double s = 0.0, s2 = 0.0;
    long n = 0;
    const long periods = static_cast<long>(seconds * fs / k.period);
    const long lockAt = static_cast<long>(30.0 * fs / k.period);
    for (long p = 0; p < periods; ++p)
    {
        const double t = (p + 1) * k.period / fs + late(rng); // the master wakes (late by up to jitter)
        // T_usb wakes for each completed URB and pushes everything completed by then.
        while (true)
        {
            if (wake < 0.0)
                wake = static_cast<double>(nextUrb) / fd + late(rng);
            if (wake > t)
                break;
            while (static_cast<double>(nextUrb) / fd <= wake)
            {
                delivered = nextUrb;
                nextUrb += urb;
            }
            c.observeBurst(urb);
            wake = -1.0;
        }
        double fill = static_cast<double>(delivered) - consumed;
        if (! primed)
        {
            if (fill < c.target())
                continue;
            primed = true; // start at exactly the target (the excess is discarded)
            consumed = static_cast<double>(delivered) - c.target();
            fill = c.target();
        }
        const double u = c.update(fill);
        const double need = k.period * (1.0 + u) + 9.0; // + the converter's lookahead
        const bool ok = fill >= need;
        if (ok)
            consumed += k.period * (1.0 + u);
        else
        {
            primed = false; // re-prime
            c.rearm();
        }
        if (p >= lockAt)
        {
            r.dry += ok ? 0 : 1;
            r.minFill = std::min(r.minFill, fill);
            r.maxFill = std::max(r.maxFill, fill);
            const double err = ((1.0 + u) / (1.0 + k.ppm * 1e-6) - 1.0) * 1e6;
            s += err;
            s2 += err * err;
            ++n;
        }
    }
    r.biasPpm = s / static_cast<double>(n);
    r.rmsPpm = std::sqrt(s2 / static_cast<double>(n));
    r.locked = c.locked();
    return r;
}
} // namespace

TEST_CASE("drift: target = P + B_burst + J, the burst learned in the first second", "[audio][drift]")
{
    DriftController c;
    c.reset(256, 44100.0);
    CHECK(c.target() == Catch::Approx(256 + 45 + 132.3));
    c.observeBurst(353); // an 8 ms URB
    CHECK(c.target() == Catch::Approx(256 + 353 + 132.3));
    c.reset(64, 44100.0);
    CHECK_FALSE(c.learned());
    for (int i = 0; i < 1000; ++i) // > 1 s of periods (observations, whether the loop runs or not): learning is over
        c.observeBurst(10.0);
    CHECK(c.learned());
    c.observeBurst(400);
    CHECK(c.burst() == Catch::Approx(45.0));
    // relearn(): the window starts again from the minimum burst (the bridge saw a stall, not a burst).
    c.reset(256, 44100.0);
    for (int i = 0; i < 100; ++i)
        c.observeBurst(2000.0);
    c.relearn();
    CHECK(c.burst() == Catch::Approx(45.0));
    CHECK(c.target() == Catch::Approx(256 + 45 + 132.3));
    CHECK_FALSE(c.learned());
    for (int i = 0; i < 200; ++i) // 1 s at 256
        c.observeBurst(176.0);
    CHECK(c.learned());
    CHECK(c.burst() == Catch::Approx(176.0));
}

TEST_CASE("drift: the plan's stress matrix: no drop after lock, < 100 ppm rms, bias found", "[audio][drift]")
{
    int cases = 0;
    double worstRms = 0.0;
    for (const double ppm : {-300.0, 0.0, 300.0})
        for (const int period : {64, 128, 256})
            for (const double burst : {1.0, 4.0, 8.0})
                for (const double jitter : {0.0, 1.0, 2.0})
                {
                    const Case k {ppm, period, burst, jitter};
                    const Result r = simulate(k, 120.0);
                    INFO("ppm " << ppm << " P " << period << " burst " << burst << " ms, jitter " << jitter
                                << " ms: dry " << r.dry << " fill " << r.minFill << "…" << r.maxFill << " rms "
                                << r.rmsPpm << " bias " << r.biasPpm);
                    CHECK(r.locked);
                    CHECK(r.dry == 0);
                    CHECK(r.minFill > period + 9.0);
                    CHECK(r.maxFill < 2048 - 64);
                    CHECK(r.rmsPpm < 100.0);
                    CHECK(std::fabs(r.biasPpm) < 25.0);
                    worstRms = std::max(worstRms, r.rmsPpm);
                    ++cases;
                }
    CHECK(cases == 81);
    std::printf("drift matrix: %d cases, worst rms rate error %.1f ppm\n", cases, worstRms);
}

TEST_CASE("drift: a seeded re-plug locks fast; the clamp is reported as pinned", "[audio][drift]")
{
    // Seeded with the stored offset: tracking from the first second on, no drop.
    const Result seeded = simulate({250.0, 128, 1.0, 0.5}, 40.0, 250.0);
    CHECK(seeded.dry == 0);
    CHECK(std::fabs(seeded.biasPpm) < 10.0);

    // A clock 2000 ppm off is outside the ±1000 ppm range: the loop pins and says so.
    DriftController c;
    c.reset(256, 44100.0);
    double fill = c.target();
    for (int i = 0; i < 2000; ++i)
    {
        const double u = c.update(fill);
        fill += 256 * (2000e-6 - u);
    }
    CHECK(c.correction() == Catch::Approx(1e-3));
    CHECK(c.pinned());
}
