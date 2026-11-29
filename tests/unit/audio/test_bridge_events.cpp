// SecondaryBridge events in the simulation (plan §8.5): attach fade-in, unplug (lost flag and dry ring), routing
// change, requested stop, a stalled master (ring overflow), a stalled device thread (at start and while running), and
// an output-only device. The capture signal is DC 0.5, so every fade shows directly as the gain curve and a click as
// a step.
#include "unit/audio/BridgeSim.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>

using namespace bridgesim;
using audio::bridge::BridgeState;

namespace
{
constexpr double kDc = 0.5;
constexpr long kSixMs = static_cast<long>(0.006 * kFs) + 1; // 265 samples

double maxStep(const std::vector<float>& x, long from, long to)
{
    double m = 0.0;
    for (long i = std::max(from, 1L); i < to && i < static_cast<long>(x.size()); ++i)
        m = std::max(m, std::fabs(static_cast<double>(x[static_cast<std::size_t>(i)]) -
                                  static_cast<double>(x[static_cast<std::size_t>(i - 1)])));
    return m;
}
bool atDc(float v) { return std::fabs(static_cast<double>(v) - kDc) < 2e-3; }

// The fade that starts after `from`: [last sample at full level, first sample at zero].
struct Fade
{
    long start = -1, end = -1;
};
Fade fadeAfter(const std::vector<float>& x, long from)
{
    Fade f;
    for (long i = from; i < static_cast<long>(x.size()); ++i)
    {
        if (atDc(x[static_cast<std::size_t>(i)]))
            f.start = i;
        else if (f.start >= 0 && x[static_cast<std::size_t>(i)] == 0.0f)
        {
            f.end = i;
            break;
        }
    }
    return f;
}

Scenario dcScenario()
{
    Scenario s;
    s.ppm = 200.0;
    s.period = 128;
    s.burstMs = 4.0;
    s.jitterMs = 1.0;
    s.captureHz = 0.0; // DC
    s.seconds = 20.0;
    s.lockSeconds = 12.0;
    return s;
}
} // namespace

TEST_CASE("bridge events: attach fades in over 256 samples", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.seconds = 4.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    long first = -1;
    for (long i = 0; i < static_cast<long>(r.capture.size()); ++i)
        if (r.capture[static_cast<std::size_t>(i)] != 0.0f)
        {
            first = i;
            break;
        }
    REQUIRE(first > 0);
    // The burst-learning second passes in silence, then a linear 256-sample ramp to full level.
    CHECK(first >= static_cast<long>(0.9 * kFs));
    CHECK(maxStep(r.capture, first - 1, first + 300) < kDc / 256.0 * 1.5);
    CHECK(atDc(r.capture[static_cast<std::size_t>(first + 300)]));
    CHECK(r.end.state == BridgeState::Running);
}

TEST_CASE("bridge events: unplug fades the inputs out within 6 ms, then they are absent", "[audio][bridge][events]")
{
    for (const double lostDelay : {0.0, 0.5}) // reported at once (lost flag) / later (the ring runs dry first)
    {
        Scenario s = dcScenario();
        s.unplugAt = 15.0;
        s.lostDelay = lostDelay;
        const Run r = simulate(s);
        INFO("lost delay " << lostDelay << " s");
        REQUIRE(r.rtClean);
        const Fade f = fadeAfter(r.capture, r.lockSample);
        REQUIRE(f.end > 0);
        CHECK(f.start >= r.unplugSample - static_cast<long>(0.02 * kFs)); // not before the device went quiet
        CHECK(f.end - f.start <= kSixMs);
        // A fade, not a click: the lost flag fades over what the ring holds (≤ 256); a ring that runs dry first fades
        // over what is left once the device is clearly late (≥ 16 samples here; 64 when the delay is caught earlier).
        CHECK(maxStep(r.capture, f.start, f.end + 1) < kDc / (lostDelay > 0.0 ? 16.0 : 64.0) * 1.5);
        CHECK(r.end.state == BridgeState::Lost);
        CHECK(r.present.back() == 0); // absent: the engine sees a null input
        for (long i = f.end; i < static_cast<long>(r.capture.size()); ++i)
            REQUIRE(r.capture[static_cast<std::size_t>(i)] == 0.0f);
    }
}

TEST_CASE("bridge events: a routing change fades out 64 and in 256 samples without a click", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.routeChangeAt = 14.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    const long from = static_cast<long>(14.0 * kFs) - 1024;
    const long to = from + static_cast<long>(0.1 * kFs);
    float lowest = 1.0f;
    for (long i = from; i < to; ++i)
        lowest = std::min(lowest, r.capture[static_cast<std::size_t>(i)]);
    CHECK(lowest < 0.01f); // the old route faded out before the new one came in
    CHECK(maxStep(r.capture, from, to) < kDc / 64.0 * 1.5);
    CHECK(atDc(r.capture[static_cast<std::size_t>(to)]));
    CHECK(r.end.drops == r.dropsAtLock);
}

TEST_CASE("bridge events: requestStop fades out over 256 samples and reports Quiet", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.stopAt = 14.0;
    s.seconds = 15.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    const Fade f = fadeAfter(r.capture, r.lockSample);
    REQUIRE(f.end > 0);
    CHECK(f.end - f.start <= kSixMs);
    CHECK(maxStep(r.capture, f.start, f.end + 1) < kDc / 256.0 * 1.5);
    CHECK(r.end.state == BridgeState::Quiet);
}

TEST_CASE("bridge events: a stalled master overflows the ring and recovers with fades", "[audio][bridge][events]")
{
    Scenario s = dcScenario();
    s.stallAt = 14.0;
    s.stallMs = 100.0; // 4410 frames > the 2048-frame ring
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    CHECK(r.end.overflows >= 1);
    CHECK(r.end.drops > r.dropsAtLock);
    CHECK(r.end.state == BridgeState::Running);
    CHECK(r.end.locked);
    CHECK(maxStep(r.capture, r.lockSample, static_cast<long>(r.capture.size())) < kDc / 64.0 * 1.5);
    CHECK(atDc(r.capture.back()));
}

TEST_CASE("bridge events: an output-only device is steered by its playback ring", "[audio][bridge][events]")
{
    for (const double ppm : {-300.0, 300.0})
    {
        Scenario s;
        s.ppm = ppm;
        s.period = 128;
        s.burstMs = 4.0;
        s.jitterMs = 1.0;
        s.deviceInputs = 0;
        s.playHz = 5000.0;
        s.seconds = 24.0;
        s.lockSeconds = 12.0;
        const Run r = simulate(s);
        INFO("ppm " << ppm << ": play drops " << r.end.playDrops - r.playDropsAtLock << " rms "
                    << r.rmsRateErrorPpm << " drift " << r.end.ppm);
        REQUIRE(r.rtClean);
        CHECK(r.end.locked);
        CHECK(r.end.playDrops == r.playDropsAtLock);
        CHECK(r.rmsRateErrorPpm < 100.0);
        CHECK(std::fabs(r.end.ppm - ppm) < 60.0); // the raw-fill loop: coarser than the capture side's (open item)
        const double play = thdn(r.playback, r.lockDeviceSample, static_cast<long>(r.playback.size()) - 4096, 5000.0,
                                 kFs * (1.0 + ppm * 1e-6));
        INFO("playback THD+N " << play << " dB");
        CHECK(play < -84.0);
    }
}



TEST_CASE("bridge events: a device stall while the burst is learned (boot) is not learned as a burst",
          "[audio][bridge][events]")
{
    // Before: the stall became the burst, the target outgrew the 2048-frame ring and the bridge never primed (no
    // input, no output) until the device was reopened.
    for (const double at : {0.05, 0.5, 0.9})
        for (const double ms : {30.0, 60.0, 300.0})
        {
            Scenario s = dcScenario();
            s.deviceStallAt = at;
            s.deviceStallMs = ms;
            const Run r = simulate(s);
            INFO("stall " << ms << " ms at " << at << " s: target " << r.end.captureTarget << " play target "
                          << r.end.playTarget);
            REQUIRE(r.rtClean);
            CHECK(r.end.state == BridgeState::Running);
            CHECK(r.end.locked);
            CHECK(r.end.captureTarget < 600); // as without the stall (532)
            CHECK(r.end.playTarget < 600);
            CHECK(r.end.drops == r.dropsAtLock);
            CHECK(atDc(r.capture.back()));
        }
}

TEST_CASE("bridge events: a device stall while running does not raise the playback target", "[audio][bridge][events]")
{
    // Before: the device thread's catch-up run counted as a burst; past 45 ms the play target outgrew the ring and
    // the outputs stayed silent.
    Scenario s = dcScenario();
    s.deviceStallAt = 14.0;
    s.deviceStallMs = 60.0;
    const Run r = simulate(s);
    REQUIRE(r.rtClean);
    CHECK(r.end.state == BridgeState::Running);
    CHECK(r.end.playTarget < 600);
    CHECK(r.end.drops > r.dropsAtLock); // the stall itself: fade out, re-prime
    CHECK(atDc(r.capture.back()));
    double sum = 0.0;
    const auto n = r.playback.size();
    for (std::size_t i = n - 4096; i < n; ++i)
        sum += static_cast<double>(r.playback[i]) * static_cast<double>(r.playback[i]);
    CHECK(std::sqrt(sum / 4096.0) > 0.3); // the 0.5 sine plays again (rms 0.35)
}
