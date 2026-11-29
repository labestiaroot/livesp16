// AUDIO IN sync's beat tracker (services/analysis/BeatTracker.h): rendered grooves (four-on-the-floor with loud
// off-beat hats, a backbeat, clicks), a pitch-fader ramp, a breakdown, a track change, noise. The grid's beats are
// checked against the rendered hits to a few milliseconds.
#include "services/analysis/BeatTracker.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <numbers>
#include <random>
#include <vector>

using services::analysis::BeatTracker;
using State = BeatTracker::State;

namespace
{
constexpr double kSr = 44100.0;

enum class Groove
{
    FourFloor,  // kick every beat, clap on 2 and 4, open hats on the off-beats louder than the kick's click
    Backbeat,   // kick on 1 and 3, snare on 2 and 4, sixteenth hats
    Clicks,     // one noise burst per beat
    HatsOnly    // off-beat hats alone (a breakdown with only the hats left)
};

struct Song
{
    std::vector<float> audio;
    std::vector<double> beats; // seconds
};

// Beats from `from` to `to` seconds at a tempo going linearly from bpm0 to bpm1, starting at `phase` seconds.
void beatsAt(std::vector<double>& out, double from, double to, double bpm0, double bpm1, double phase)
{
    double t = phase;
    while (t < from)
        t += 60.0 / bpm0;
    for (; t < to;)
    {
        out.push_back(t);
        const double f = (t - from) / (to - from);
        t += 60.0 / (bpm0 + (bpm1 - bpm0) * f);
    }
}

void renderHits(std::vector<float>& out, const std::vector<double>& beats, Groove g, unsigned seed, int firstBeat = 0)
{
    std::mt19937 rng(seed);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    auto hit = [&](double t, int kind, float amp)
    {
        if (t < 0)
            return;
        const auto s0 = static_cast<std::size_t>(t * kSr);
        for (std::size_t i = 0; i < static_cast<std::size_t>(0.2 * kSr) && s0 + i < out.size(); ++i)
        {
            const double tt = static_cast<double>(i) / kSr;
            float v = 0;
            if (kind == 0) // kick: a falling sine with a short click
                v = amp * static_cast<float>(std::sin(2 * std::numbers::pi * (50 + 90 * std::exp(-tt * 35)) * tt) *
                                             std::exp(-tt * 12));
            else if (kind == 1) // snare / clap / click: noise
                v = amp * noise(rng) * static_cast<float>(std::exp(-tt * 25));
            else // hat
                v = amp * noise(rng) * static_cast<float>(std::exp(-tt * 30));
            out[s0 + i] += v;
        }
    };
    for (std::size_t i = 0; i < beats.size(); ++i)
    {
        const double t = beats[i];
        const double beat = i + 1 < beats.size() ? beats[i + 1] - t : (i > 0 ? t - beats[i - 1] : 0.5);
        const int b = firstBeat + static_cast<int>(i);
        switch (g)
        {
        case Groove::FourFloor:
            hit(t, 0, 0.9f);
            if (b % 2 == 1)
                hit(t, 1, 0.35f);
            hit(t + beat / 2, 2, 0.45f); // open hat
            hit(t + beat / 4, 2, 0.1f);
            hit(t + 3 * beat / 4, 2, 0.1f);
            break;
        case Groove::Backbeat:
            hit(t, b % 2 == 0 ? 0 : 1, b % 2 == 0 ? 0.9f : 0.7f);
            for (int q = 0; q < 4; ++q)
                hit(t + q * beat / 4, 2, q == 0 ? 0.2f : 0.12f);
            break;
        case Groove::Clicks:
            hit(t, 1, 0.8f);
            break;
        case Groove::HatsOnly:
            hit(t + beat / 2, 2, 0.4f);
            break;
        }
    }
}

void addNoise(std::vector<float>& out, float level, unsigned seed)
{
    std::mt19937 rng(seed);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    for (auto& v : out)
        v += level * noise(rng);
}

Song steady(double bpm, double seconds, Groove g, double phase = 0.13, unsigned seed = 1)
{
    Song s;
    s.audio.assign(static_cast<std::size_t>(seconds * kSr), 0.0f);
    beatsAt(s.beats, 0, seconds, bpm, bpm, phase);
    renderHits(s.audio, s.beats, g, seed);
    addNoise(s.audio, 0.01f, seed + 7);
    return s;
}

// The tracker fed in device-sized blocks; `each` sees it after every block.
template <typename F>
void run(BeatTracker& t, const std::vector<float>& x, F&& each, std::size_t block = 256)
{
    for (std::size_t i = 0; i < x.size(); i += block)
    {
        const std::size_t n = std::min(block, x.size() - i);
        t.push(x.data() + i, nullptr, n);
        each(static_cast<double>(i + n) / kSr);
    }
}
void run(BeatTracker& t, const std::vector<float>& x)
{
    run(t, x, [](double) {});
}

// The grid's beat against the nearest rendered beat, in seconds (positive: late).
double phaseError(const BeatTracker::Grid& g, const std::vector<double>& beats)
{
    const double at = g.beatSample / kSr;
    double best = 1e9;
    for (const double b : beats)
        if (std::fabs(at - b) < std::fabs(best))
            best = at - b;
    return best;
}

double lockTime(const std::vector<float>& x)
{
    BeatTracker t;
    double locked = -1;
    run(t, x, [&](double now) {
        if (locked < 0 && t.grid().state == State::Locked)
            locked = now;
    });
    return locked;
}
} // namespace

TEST_CASE("BeatTracker: the onset delay puts the grid on the hits (kicks and clicks)")
{
    for (const auto g : {Groove::FourFloor, Groove::Clicks})
    {
        const auto s = steady(122.0, 20.0, g);
        BeatTracker t;
        double sum = 0, worst = 0;
        int n = 0;
        run(t, s.audio, [&](double now) {
            if (now > 10.0 && t.grid().state == State::Locked)
            {
                const double e = phaseError(t.grid(), s.beats);
                sum += e;
                worst = std::max(worst, std::fabs(e));
                ++n;
            }
        });
        INFO("groove " << static_cast<int>(g) << " mean " << sum / std::max(n, 1) * 1000 << " ms, worst "
                       << worst * 1000 << " ms");
        REQUIRE(n > 0);
        CHECK(std::fabs(sum / n) < 0.003);
        CHECK(worst < 0.006);
    }
}

TEST_CASE("BeatTracker: locks on steady grooves across the range, tempo to 0.05 BPM, beats to 5 ms")
{
    struct Case
    {
        double bpm;
        Groove g;
    };
    for (const auto c : {Case {124.0, Groove::FourFloor}, Case {128.0, Groove::FourFloor},
                         Case {100.0, Groove::Backbeat}, Case {90.0, Groove::Backbeat}, Case {140.0, Groove::Clicks},
                         Case {174.0, Groove::Clicks}, Case {75.0, Groove::Clicks}})
    {
        INFO(c.bpm << " BPM, groove " << static_cast<int>(c.g));
        const auto s = steady(c.bpm, 24.0, c.g);
        BeatTracker t;
        double locked = -1;
        run(t, s.audio, [&](double now) {
            if (locked < 0 && t.grid().state == State::Locked)
                locked = now;
        });
        CHECK(locked > 0);
        CHECK(locked < 8.0);
        REQUIRE(t.grid().state == State::Locked);
        CHECK(std::fabs(t.grid().bpm - c.bpm) < 0.05);
        CHECK(std::fabs(phaseError(t.grid(), s.beats)) < 0.005);
        CHECK(t.grid().confidence > 0.9);
    }
}

TEST_CASE("BeatTracker: loud off-beat hats do not pull the grid onto the off-beat")
{
    const auto s = steady(126.0, 20.0, Groove::FourFloor, 0.21);
    BeatTracker t;
    run(t, s.audio);
    REQUIRE(t.grid().state == State::Locked);
    CHECK(std::fabs(phaseError(t.grid(), s.beats)) < 0.005); // the kicks, not the hats half a beat away
}

TEST_CASE("BeatTracker: follows a pitch-fader ramp (+6 % over 8 s) without losing the beat")
{
    Song s;
    const double seconds = 30.0;
    s.audio.assign(static_cast<std::size_t>(seconds * kSr), 0.0f);
    for (double t = 0.1; t < seconds;) // 124 BPM, from 10 s a linear ramp to 131.44 at 18 s, then steady
    {
        s.beats.push_back(t);
        const double bpm = t < 10.0 ? 124.0 : (t < 18.0 ? 124.0 + (131.44 - 124.0) * (t - 10.0) / 8.0 : 131.44);
        t += 60.0 / bpm;
    }
    renderHits(s.audio, s.beats, Groove::FourFloor, 3);
    addNoise(s.audio, 0.01f, 4);
    BeatTracker t;
    double worst = 0;
    bool lost = false;
    run(t, s.audio, [&](double now) {
        if (now > 8.0)
        {
            lost |= t.grid().state != State::Locked;
            if (t.grid().state == State::Locked)
                worst = std::max(worst, std::fabs(phaseError(t.grid(), s.beats)));
        }
    });
    CHECK_FALSE(lost);
    CHECK(worst < 0.012);
    CHECK(std::fabs(t.grid().bpm - 131.44) < 0.1);
}

TEST_CASE("BeatTracker: a breakdown holds the grid; the kick back on it locks again, keeping the beat count")
{
    const double bpm = 128.0, beat = 60.0 / bpm;
    Song s;
    s.audio.assign(static_cast<std::size_t>(40.0 * kSr), 0.0f);
    std::vector<double> all;
    beatsAt(all, 0, 40.0, bpm, bpm, 0.05);
    std::vector<double> intro, outro;
    for (const double b : all)
        (b < 14.0 ? intro : (b >= 26.0 ? outro : s.beats)).push_back(b);
    renderHits(s.audio, intro, Groove::FourFloor, 5);
    renderHits(s.audio, s.beats, Groove::HatsOnly, 6); // the breakdown: only the off-beat hats
    renderHits(s.audio, outro, Groove::FourFloor, 7);
    addNoise(s.audio, 0.01f, 8);
    BeatTracker t;
    State at20 = State::Searching;
    std::int64_t indexAt13 = 0;
    std::uint32_t generation = 0;
    double grid13 = 0;
    run(t, s.audio, [&](double now) {
        if (now <= 13.0)
        {
            indexAt13 = t.grid().beatIndex;
            grid13 = t.grid().beatSample / kSr;
            generation = t.grid().generation;
        }
        if (now <= 20.0)
            at20 = t.grid().state;
    });
    CHECK(at20 == State::Holding);
    REQUIRE(t.grid().state == State::Locked);
    CHECK(t.grid().generation == generation); // the same grid: the beat count goes on
    const double beats = (t.grid().beatSample / kSr - grid13) / beat;
    CHECK(std::fabs(static_cast<double>(t.grid().beatIndex - indexAt13) - beats) < 0.1);
    CHECK(std::fabs(phaseError(t.grid(), outro)) < 0.005);
}

TEST_CASE("BeatTracker: a fader pulled down 12 dB keeps (or soon finds again) the same grid")
{
    auto s = steady(127.0, 36.0, Groove::FourFloor, 0.08, 21);
    for (std::size_t i = static_cast<std::size_t>(12.0 * kSr); i < s.audio.size(); ++i)
        s.audio[i] *= 0.25f;
    BeatTracker t;
    std::uint32_t generation = 0;
    double lockedAfter = 0;
    run(t, s.audio, [&](double now) {
        if (now <= 12.0)
            generation = t.grid().generation;
        else if (t.grid().state == State::Locked)
            lockedAfter += 256.0 / kSr;
    });
    REQUIRE(t.grid().state == State::Locked);
    CHECK(t.grid().generation == generation);
    CHECK(lockedAfter > 12.0);
    CHECK(std::fabs(phaseError(t.grid(), s.beats)) < 0.005);
}

TEST_CASE("BeatTracker: the kick back half a beat off, or a new track at another tempo, starts over and locks there")
{
    SECTION("half a beat off after a breakdown")
    {
        const double bpm = 124.0, beat = 60.0 / bpm;
        Song s;
        s.audio.assign(static_cast<std::size_t>(40.0 * kSr), 0.0f);
        std::vector<double> intro, outro;
        beatsAt(intro, 0, 12.0, bpm, bpm, 0.05);
        beatsAt(outro, 16.0, 40.0, bpm, bpm, 0.05 + beat / 2);
        renderHits(s.audio, intro, Groove::FourFloor, 9);
        renderHits(s.audio, outro, Groove::FourFloor, 10);
        addNoise(s.audio, 0.01f, 11);
        BeatTracker t;
        std::uint32_t generation = 0;
        run(t, s.audio, [&](double now) {
            if (now <= 12.0)
                generation = t.grid().generation;
        });
        REQUIRE(t.grid().state == State::Locked);
        CHECK(t.grid().generation > generation);
        CHECK(std::fabs(phaseError(t.grid(), outro)) < 0.005);
    }
    SECTION("124 then 132 BPM, cut")
    {
        Song s;
        s.audio.assign(static_cast<std::size_t>(40.0 * kSr), 0.0f);
        std::vector<double> a, b;
        beatsAt(a, 0, 16.0, 124.0, 124.0, 0.05);
        beatsAt(b, 16.0, 40.0, 132.0, 132.0, 16.2);
        renderHits(s.audio, a, Groove::FourFloor, 12);
        renderHits(s.audio, b, Groove::FourFloor, 13);
        addNoise(s.audio, 0.01f, 14);
        BeatTracker t;
        double relocked = -1;
        run(t, s.audio, [&](double now) {
            if (now > 16.0 && relocked < 0 && t.grid().state == State::Locked && std::fabs(t.grid().bpm - 132.0) < 0.2)
                relocked = now;
        });
        CHECK(relocked > 0);
        CHECK(relocked < 30.0);
        REQUIRE(t.grid().state == State::Locked);
        CHECK(std::fabs(t.grid().bpm - 132.0) < 0.05);
        CHECK(std::fabs(phaseError(t.grid(), b)) < 0.005);
    }
}

TEST_CASE("BeatTracker: noise, silence and a steady tone never lock")
{
    std::vector<float> x(static_cast<std::size_t>(20.0 * kSr), 0.0f);
    CHECK(lockTime(x) < 0);
    addNoise(x, 0.2f, 15);
    CHECK(lockTime(x) < 0);
    std::vector<float> tone(x.size());
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.5f * static_cast<float>(std::sin(2 * std::numbers::pi * 55.0 * static_cast<double>(i) / kSr));
    CHECK(lockTime(tone) < 0);
}

TEST_CASE("BeatTracker: beatIndexNear names the grid beat nearest a sample; reset forgets the grid")
{
    const auto s = steady(120.0, 16.0, Groove::FourFloor);
    BeatTracker t;
    run(t, s.audio);
    REQUIRE(t.grid().state == State::Locked);
    const auto& g = t.grid();
    const double beat = 60.0 / g.bpm * kSr;
    CHECK(t.beatIndexNear(g.beatSample) == g.beatIndex);
    CHECK(t.beatIndexNear(g.beatSample - 0.4 * beat) == g.beatIndex);
    CHECK(t.beatIndexNear(g.beatSample - 0.6 * beat) == g.beatIndex - 1);
    CHECK(t.beatIndexNear(g.beatSample - 3.0 * beat) == g.beatIndex - 3);
    const auto seq = t.seq();
    t.reset();
    CHECK(t.seq() != seq);
    CHECK(t.grid().state == State::Searching);
    CHECK(t.samplesPushed() == 0);
}
