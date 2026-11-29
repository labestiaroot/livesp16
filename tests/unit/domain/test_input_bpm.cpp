// domain::InputBpm (AUDIO INPUT BPM, manual A p.16): the engine's input tap runs only while BPM/QUANTIZE polls it, the
// tap's input (AUDIO IN SOURCE, LINE IN by default; Engine::setInputTapSource) reaches the detector through it, and
// the reading follows the input's tempo.
#include "base/rt/CaptureHub.h"
#include "base/rt/RealtimeContract.h"
#include "domain/InputBpm.h"
#include "engine/Engine.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <vector>

using engine::AudioIO;
using engine::Engine;

namespace
{
constexpr int kPeriod = 512;
constexpr double kRate = 44100.0;

std::unique_ptr<Engine> makeEngine()
{
    auto e = std::make_unique<Engine>();
    engine::EngineConfig cfg;
    e->prepare(cfg);
    return e;
}

// A decaying 1 kHz click every beat at `bpm` on LINE IN (both sides).
float click(std::int64_t f, double bpm)
{
    const double beat = 60.0 * kRate / bpm;
    const double into = std::fmod(static_cast<double>(f), beat);
    if (into > 0.03 * kRate)
        return 0.0f;
    return static_cast<float>(0.5 * std::exp(-into / (0.005 * kRate)) * std::sin(2.0 * std::numbers::pi * 1000.0 * into / kRate));
}

// Runs `seconds` of input in device periods, polling the reader after each one (UI time = audio time). The clicks are
// on engine inputs `first`, `first` + 1 (0 = LINE IN, 4 = USB 1/2); the others are absent.
void run(Engine& e, domain::InputBpm* reader, double seconds, double bpm, std::int64_t& pos, bool poll = true,
         int first = 0)
{
    std::vector<float> inL(kPeriod), inR(kPeriod), oL(kPeriod), oR(kPeriod);
    std::array<const float*, 6> in {};
    in[static_cast<std::size_t>(first)] = inL.data();
    in[static_cast<std::size_t>(first + 1)] = inR.data();
    std::array<float*, Engine::kOutputs> out {};
    out[0] = oL.data();
    out[1] = oR.data();
    const auto end = pos + static_cast<std::int64_t>(seconds * kRate);
    while (pos < end)
    {
        for (int i = 0; i < kPeriod; ++i)
            inL[static_cast<std::size_t>(i)] = inR[static_cast<std::size_t>(i)] = click(pos + i, bpm);
        AudioIO io;
        io.in = in.data();
        io.numIn = first + 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = kPeriod;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        pos += kPeriod;
        if (reader != nullptr)
        {
            const double now = 1000.0 * static_cast<double>(pos) / kRate;
            if (poll)
                reader->poll(now);
            reader->idle(now);
        }
    }
}
} // namespace

TEST_CASE("input bpm: the tap is off until the screen polls it, and goes off again after it closes")
{
    auto e = makeEngine();
    std::int64_t pos = 0;
    run(*e, nullptr, 0.5, 120.0, pos);
    CHECK(e->inputTap().head() == 0); // nothing written while nobody asked

    domain::InputBpm reader(e.get());
    run(*e, &reader, 0.5, 120.0, pos);
    CHECK(reader.active());
    const auto written = e->inputTap().head();
    CHECK(written > 0);

    run(*e, &reader, 1.5, 120.0, pos, false); // the screen closed: no polls
    CHECK_FALSE(reader.active());
    CHECK_FALSE(reader.reading().valid);
    const auto stopped = e->inputTap().head();
    run(*e, nullptr, 0.5, 120.0, pos);
    CHECK(e->inputTap().head() == stopped);
}

TEST_CASE("input bpm: a click track on LINE IN reads as its tempo")
{
    const double bpm = GENERATE(95.0, 128.0, 174.0);
    auto e = makeEngine();
    domain::InputBpm reader(e.get());
    std::int64_t pos = 0;
    run(*e, &reader, 1.0, bpm, pos);
    CHECK_FALSE(reader.reading().valid); // not four beats yet
    run(*e, &reader, 9.0, bpm, pos);
    REQUIRE(reader.reading().valid);
    CHECK(reader.reading().bpm == Catch::Approx(bpm).margin(0.3));
}

TEST_CASE("input bpm: the tap hears AUDIO IN SOURCE, not LINE IN, once it is set")
{
    auto e = makeEngine();
    domain::InputBpm reader(e.get());
    std::int64_t pos = 0;
    run(*e, &reader, 10.0, 128.0, pos, true, 4); // the clicks on USB 1/2, the tap on LINE IN (silent)
    CHECK_FALSE(reader.reading().valid);
    e->setInputTapSource(model::input::kCodeUsbFirst); // USB 1/2
    run(*e, &reader, 10.0, 128.0, pos, true, 4);
    REQUIRE(reader.reading().valid);
    CHECK(reader.reading().bpm == Catch::Approx(128.0).margin(0.3));
}

TEST_CASE("input bpm: no engine, no reading")
{
    domain::InputBpm reader(nullptr);
    reader.poll(0);
    reader.poll(1000);
    CHECK_FALSE(reader.reading().valid);
}
