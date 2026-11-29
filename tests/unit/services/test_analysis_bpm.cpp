// AUDIO INPUT BPM (manual A p.16: "detects the BPM of the audio input, 70–180"; services/analysis/BpmDetector.h):
// synthetic click tracks and drum patterns across the range, at 44.1 and 48 kHz, read to the BPM field's 0.1.
#include "services/analysis/BpmDetector.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

using services::analysis::BpmDetector;

namespace
{
enum class Groove
{
    Clicks,   // one noise burst per beat
    FourFloor, // kick every beat, snare on 2 and 4, hats on eighths
    Backbeat  // kick on 1 and 3, snare on 2 and 4, quiet sixteenth hats
};

std::vector<float> render(double bpm, double seconds, Groove g, unsigned seed, double sr)
{
    std::vector<float> out(static_cast<std::size_t>(seconds * sr));
    std::mt19937 rng(seed);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    const double beat = 60.0 / bpm;
    auto hit = [&](double t, int kind, float amp)
    {
        const auto s0 = static_cast<std::size_t>(t * sr);
        for (std::size_t i = 0; i < static_cast<std::size_t>(0.12 * sr) && s0 + i < out.size(); ++i)
        {
            const double tt = static_cast<double>(i) / sr;
            float v = 0;
            if (kind == 0) // kick: falling sine
                v = amp * static_cast<float>(std::sin(2 * std::numbers::pi * (55 + 80 * std::exp(-tt * 30)) * tt) *
                                             std::exp(-tt * 18));
            else if (kind == 1) // snare / click: noise
                v = amp * noise(rng) * static_cast<float>(std::exp(-tt * 25));
            else // hat: short noise
                v = amp * noise(rng) * static_cast<float>(std::exp(-tt * 80));
            out[s0 + i] += v;
        }
    };
    int b = 0;
    for (double t = 0.05; t < seconds; t += beat, ++b)
        switch (g)
        {
        case Groove::Clicks:
            hit(t, 1, 0.8f);
            break;
        case Groove::FourFloor:
            hit(t, 0, 0.9f);
            if (b % 2 == 1)
                hit(t, 1, 0.6f);
            hit(t, 2, 0.25f);
            hit(t + beat / 2, 2, 0.2f);
            break;
        case Groove::Backbeat:
            hit(t, b % 2 == 0 ? 0 : 1, b % 2 == 0 ? 0.9f : 0.7f);
            for (int q = 0; q < 4; ++q)
                hit(t + q * beat / 4, 2, q == 0 ? 0.2f : 0.12f);
            break;
        }
    for (auto& v : out)
        v += 0.01f * noise(rng);
    return out;
}

BpmDetector::Estimate detect(const std::vector<float>& x, double sr, std::size_t block = 512)
{
    BpmDetector::Options o;
    o.sampleRate = sr;
    BpmDetector d(o);
    for (std::size_t i = 0; i < x.size(); i += block)
        d.push(x.data() + i, std::min(block, x.size() - i));
    return d.estimate();
}
} // namespace

TEST_CASE("audio input bpm reads click tracks and grooves across 70-180")
{
    const double tempos[] = {70.0, 72.5, 85.0, 90.0, 100.0, 118.0, 120.0, 128.0, 133.3, 140.0, 160.0, 174.0, 180.0};
    for (const auto g : {Groove::Clicks, Groove::FourFloor, Groove::Backbeat})
        for (const double bpm : tempos)
        {
            const auto e = detect(render(bpm, 10.0, g, static_cast<unsigned>(bpm * 10) + static_cast<unsigned>(g),
                                         44100.0),
                                  44100.0);
            INFO("groove " << static_cast<int>(g) << " bpm " << bpm << " -> " << e.bpm << " conf " << e.confidence);
            CHECK(e.valid);
            CHECK(std::abs(e.bpm - bpm) <= 0.15);
        }
}

TEST_CASE("audio input bpm at 48 kHz and with odd block sizes")
{
    for (const double bpm : {75.0, 123.0, 171.0})
    {
        const auto x = render(bpm, 9.0, Groove::FourFloor, 7, 48000.0);
        const auto e = detect(x, 48000.0, 37);
        INFO(bpm << " -> " << e.bpm);
        CHECK(e.valid);
        CHECK(std::abs(e.bpm - bpm) <= 0.15);
    }
}

TEST_CASE("audio input bpm stereo input is the mid signal")
{
    const auto x = render(126.0, 8.0, Groove::Backbeat, 3, 44100.0);
    BpmDetector d;
    d.pushStereo(x.data(), x.data(), x.size());
    const auto e = d.estimate();
    CHECK(e.valid);
    CHECK(std::abs(e.bpm - 126.0) <= 0.15);
    // One side silent (null) still works.
    d.reset();
    d.pushStereo(nullptr, x.data(), x.size());
    CHECK(std::abs(d.estimate().bpm - 126.0) <= 0.15);
}

TEST_CASE("audio input bpm has no reading without a beat")
{
    BpmDetector d;
    // Too short: under four beats at the slowest tempo.
    const auto shortClip = render(120.0, 2.0, Groove::Clicks, 1, 44100.0);
    d.push(shortClip.data(), shortClip.size());
    CHECK_FALSE(d.estimate().valid);

    // Silence, steady noise, a steady tone: no tempo.
    d.reset();
    std::vector<float> silence(44100 * 10, 0.0f);
    d.push(silence.data(), silence.size());
    CHECK_FALSE(d.estimate().valid);

    d.reset();
    std::mt19937 rng(9);
    std::normal_distribution<float> n(0.0f, 0.3f);
    std::vector<float> hiss(44100 * 10);
    for (auto& v : hiss)
        v = n(rng);
    d.push(hiss.data(), hiss.size());
    CHECK_FALSE(d.estimate().valid);

    for (const double hz : {41.0, 55.0, 100.0, 440.0, 1000.0})
    {
        d.reset();
        std::vector<float> tone(44100 * 10);
        for (std::size_t i = 0; i < tone.size(); ++i)
            tone[i] = 0.5f * static_cast<float>(std::sin(2 * std::numbers::pi * hz * static_cast<double>(i) / 44100.0));
        d.push(tone.data(), tone.size());
        INFO("tone " << hz << " Hz: " << d.estimate().bpm << " conf " << d.estimate().confidence);
        CHECK_FALSE(d.estimate().valid);
    }

    // Non-finite input is treated as silence.
    d.reset();
    std::vector<float> bad(44100, std::numeric_limits<float>::quiet_NaN());
    d.push(bad.data(), bad.size());
    CHECK_FALSE(d.estimate().valid);
}

TEST_CASE("audio input bpm follows a tempo change within the window")
{
    BpmDetector d;
    const auto a = render(96.0, 10.0, Groove::FourFloor, 4, 44100.0);
    const auto b = render(150.0, 10.0, Groove::FourFloor, 5, 44100.0);
    d.push(a.data(), a.size());
    CHECK(std::abs(d.estimate().bpm - 96.0) <= 0.15);
    d.push(b.data(), b.size()); // longer than the 8 s window: only the new tempo is left
    CHECK(std::abs(d.estimate().bpm - 150.0) <= 0.15);
    CHECK(d.secondsHeard() == Catch::Approx(d.options().windowSeconds).margin(0.05));
}
