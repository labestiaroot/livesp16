// audio/bridge FillEstimator and ReaderClock: the two clock models the bridge's loops are fed through.
//   FillEstimator  a writer that delivers in bursts, read at a steady rate: the estimate is smooth (no burst sawtooth),
//                  follows a writer clock off its nominal rate, and survives skipped (dropped) frames.
//   ReaderClock    a reader woken late by up to 2 ms finds its ideal time; a stall re-anchors it.
#include "audio/bridge/DriftController.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>

using audio::bridge::FillEstimator;
using audio::bridge::ReaderClock;

namespace
{
constexpr double kFs = 44100.0;
}

TEST_CASE("fill estimator: bursts do not reach the estimate", "[audio][drift][estimator]")
{
    for (const double ppm : {-300.0, 0.0, 300.0})
    {
        const double fw = kFs * (1.0 + ppm * 1e-6); // the writer's true rate
        const int urb = 353;                        // 8 ms bursts
        std::mt19937 rng(3);
        std::uniform_real_distribution<double> late(0.0, 2e-3);
        FillEstimator est;
        std::uint64_t written = 0;
        std::int64_t stamp = 0;
        double nextUrb = urb / fw;
        double lo = 1e9, hi = -1e9;
        for (int p = 1; p < 20000; ++p) // reader: 128 frames per period, base advancing at the true rate
        {
            const double t = p * 128.0 / kFs;
            while (nextUrb + 0.0 <= t)
            {
                written += urb;
                stamp = static_cast<std::int64_t>((nextUrb + late(rng)) * 1e9);
                nextUrb += urb / fw;
            }
            const double base = fw * t - 600.0; // the reader keeps 600 frames behind the writer's true position
            const double raw = static_cast<double>(written) - base;
            const double e = est.update(raw, written, std::min<std::int64_t>(stamp, static_cast<std::int64_t>(t * 1e9)),
                                        static_cast<std::int64_t>(t * 1e9), kFs);
            if (p > 2000)
            {
                lo = std::min(lo, e);
                hi = std::max(hi, e);
            }
        }
        INFO("ppm " << ppm << ": estimate " << lo << " … " << hi);
        CHECK(hi - lo < 40.0); // the raw fill swings by a whole burst (353) plus the lateness
        CHECK(lo > 600.0 - 40.0);
        CHECK(hi < 600.0 + 10.0);
    }
}

TEST_CASE("fill estimator: skipped frames keep the model on the delivered count", "[audio][drift][estimator]")
{
    FillEstimator est;
    std::uint64_t written = 0, skipped = 0;
    double e = 0.0;
    for (int p = 1; p <= 2000; ++p)
    {
        const double t = p * 128.0 / kFs;
        if (p > 1000 && p <= 1100)
            skipped += 128; // the ring was full: the writer dropped these
        else
            written += 128;
        e = est.update(300.0, written, static_cast<std::int64_t>(t * 1e9), static_cast<std::int64_t>(t * 1e9), kFs,
                       skipped);
    }
    CHECK(e == Catch::Approx(300.0).margin(2.0)); // without the skip count the estimate would be 12800 frames high
}

TEST_CASE("reader clock: finds the ideal time under jitter, re-anchors after a stall", "[audio][drift][estimator]")
{
    std::mt19937 rng(5);
    std::uniform_real_distribution<double> late(0.0, 2e-3);
    ReaderClock clock;
    double worst = 0.0;
    std::uint64_t pos = 0;
    for (int p = 0; p < 5000; ++p, pos += 256)
    {
        const double ideal = static_cast<double>(pos) / kFs;
        const auto now = clock.update(pos, static_cast<std::int64_t>((ideal + late(rng)) * 1e9), kFs);
        if (p > 100)
            worst = std::max(worst, std::fabs(static_cast<double>(now) * 1e-9 - ideal));
    }
    CHECK(worst < 6e-4); // the 1500 ppm rise between rare on-time wakes, against 2 ms of wake-up jitter
    // A 100 ms stall: the next wake is far later than its position says; the clock follows it at once.
    const double ideal = static_cast<double>(pos) / kFs + 0.1;
    const auto now = clock.update(pos, static_cast<std::int64_t>(ideal * 1e9), kFs);
    CHECK(std::fabs(static_cast<double>(now) * 1e-9 - ideal) < 1e-6);
}
