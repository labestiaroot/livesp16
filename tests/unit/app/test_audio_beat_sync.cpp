// app/AudioBeatSync end to end: a groove on LINE IN through Engine::process, the engine's input tap, the beat tracker's
// thread, the grid in the MIDI hub (engine frames: the input frame less the render → input round trip), BEAT 1 marked;
// and MidiHost starting / stopping it with SYNC SOURCE = AUDIO IN.
#include "app/AudioBeatSync.h"
#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/SettingsValues.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/midi_rt/MidiStage.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <cmath>
#include <numbers>
#include <thread>
#include <vector>

namespace
{
constexpr double kSr = 44100.0;
constexpr int kPeriod = 256;
using engine::midi_rt::BeatGrid;

class NoMidi final : public hal::MidiSystem
{
public:
    std::vector<hal::MidiPortInfo> list() override { return {}; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string& id) override
    {
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("MIDI port not found", id);
    }
    std::uint64_t changeCount() noexcept override { return 0; }
};

// Kicks at `bpm` from `first` seconds, a quiet hat on each off-beat.
std::vector<float> groove(double bpm, double seconds, double first)
{
    std::vector<float> x(static_cast<std::size_t>(seconds * kSr), 0.0f);
    std::uint32_t noise = 1;
    const auto rnd = [&] {
        noise = noise * 1664525u + 1013904223u;
        return static_cast<float>(noise >> 8) / 8388608.0f - 1.0f;
    };
    const double beat = 60.0 / bpm;
    for (double t = first; t < seconds; t += beat)
    {
        const auto k = static_cast<std::size_t>(t * kSr), h = static_cast<std::size_t>((t + beat / 2) * kSr);
        for (std::size_t i = 0; i < static_cast<std::size_t>(0.2 * kSr); ++i)
        {
            const double tt = static_cast<double>(i) / kSr;
            if (k + i < x.size())
                x[k + i] += 0.8f * static_cast<float>(std::sin(2 * std::numbers::pi * (50 + 90 * std::exp(-tt * 35)) * tt) *
                                                      std::exp(-tt * 12));
            if (h + i < x.size())
                x[h + i] += 0.15f * rnd() * static_cast<float>(std::exp(-tt * 60));
        }
    }
    return x;
}

// Runs the engine over `x` as LINE IN L/R in device periods, at about 8× real time (the tracker's thread keeps up).
void play(app::EngineHost& host, const std::vector<float>& x, std::size_t& at, std::size_t until)
{
    std::vector<float> outL(kPeriod), outR(kPeriod);
    float* outs[2] = {outL.data(), outR.data()};
    for (int periods = 0; at + kPeriod <= std::min(until, x.size()); at += kPeriod)
    {
        const float* ins[2] = {x.data() + at, x.data() + at};
        engine::AudioIO io;
        io.in = ins;
        io.numIn = 2;
        io.out = outs;
        io.numOut = 2;
        io.frames = kPeriod;
        host.engine().process(io);
        if (++periods % 64 == 0) // 0.37 s of audio
            std::this_thread::sleep_for(std::chrono::milliseconds(45));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(60)); // two of the thread's polls
}
} // namespace

TEST_CASE("AudioBeatSync: the input's beats reach the MIDI hub as engine frames; BEAT 1 makes it BAR")
{
    app::EngineHost host {2, 2, kSr};
    base::threads::ThreadMap map;
    app::AudioBeatSync sync(host.engine(), map);
    const double bpm = 124.0, first = 0.3;
    const auto x = groove(bpm, 16.0, first);
    REQUIRE(sync.start());
    CHECK(host.engine().inputTapOn());
    std::size_t at = 0;
    play(host, x, at, static_cast<std::size_t>(12.0 * kSr));

    const auto g = host.engine().midi().hub().audioGrid();
    REQUIRE(g.valid);
    CHECK_FALSE(g.holding);
    CHECK(g.mode == BeatGrid::Beat);
    CHECK(std::fabs(g.bpm - bpm) < 0.05);
    // Input frame i is processed in the block that renders frame i + one block; the frame heard with it is earlier by
    // the round trip (synthetic clock: two periods of output latency, one of capture, the engine's block).
    const double roundTrip = app::AudioBeatSync::roundTrip(0, 0, kPeriod);
    CHECK(roundTrip == 3 * kPeriod + engine::kBlockFrames);
    const double beatInput = g.beatFrame + roundTrip - engine::kBlockFrames; // the input frame of that beat
    const double beatFrames = 60.0 / bpm * kSr;
    const double err = std::remainder(beatInput - first * kSr, beatFrames);
    INFO("error " << err / kSr * 1000.0 << " ms");
    CHECK(std::fabs(err) < 0.005 * kSr);
    CHECK(sync.status().state == app::AudioBeatSync::State::Locked);

    // TAP on a downbeat: the beat heard now is beat 1.
    sync.markDownbeat();
    play(host, x, at, x.size());
    const auto bar = host.engine().midi().hub().audioGrid();
    REQUIRE(bar.valid);
    CHECK(bar.mode == BeatGrid::Bar);
    CHECK(bar.beatInBar >= 1);
    CHECK(bar.beatInBar <= 4);
    CHECK(sync.status().bar);

    sync.stop();
    CHECK_FALSE(host.engine().inputTapOn());
    CHECK_FALSE(host.engine().midi().hub().audioGrid().valid);
}

TEST_CASE("AudioBeatSync: the round trip is the analog filter loop's measured latency, else the estimate")
{
    CHECK(app::AudioBeatSync::roundTrip(1234, 512, 256) == 1234);
    CHECK(app::AudioBeatSync::roundTrip(0, 512, 256) == 512 + 256 + engine::kBlockFrames);
    CHECK(app::AudioBeatSync::roundTrip(-1, 0, 128) == 3 * 128 + engine::kBlockFrames); // failed / unknown
    app::AudioBeatSync::Timing t;
    t.tapBase = 1000;
    t.origin = 64;
    t.latency = 832;
    t.offsetFrames = 44.1;
    CHECK(app::AudioBeatSync::renderFrameOf(5000.0, t) == Catch::Approx(1000 + 64 + 5000 - 832 + 44.1));
}

TEST_CASE("MidiHost: SYNC SOURCE = AUDIO IN runs the beat tracker and follows it; AUDIO IN OFFSET reaches it")
{
    NoMidi system;
    app::EngineHost engine {2, 2, kSr};
    base::threads::ThreadMap map;
    app::SettingsValues settings;
    edit::CommandBus bus;
    settings.attachProject(&bus);
    app::MidiHost host(system, engine, map, settings, &bus);
    double now = 0;
    const auto step = [&] {
        host.frame(now += 16);
        engine.engine().processBlock();
        engine.engine().processBlock();
    };
    step();
    CHECK_FALSE(host.audioSync().running());
    settings.set("midi.syncSource", 0, 3);
    settings.set("sync.audioOffset", 0, 12);
    step();
    CHECK(host.wanted().audioSync);
    CHECK(host.wanted().audioOffsetMs == 12);
    CHECK(host.audioSync().running());
    CHECK(engine.engine().midi().syncSource() == engine::midi_rt::SyncSource::AudioIn);
    CHECK(engine.engine().midi().followingGrid());
    CHECK(engine.engine().inputTapOn());
    CHECK(host.describe().find("AUDIO IN") != std::string::npos);
    settings.set("midi.syncSource", 0, 2); // PRO DJ LINK instead
    step();
    CHECK_FALSE(host.audioSync().running());
    CHECK_FALSE(engine.engine().inputTapOn());
    settings.set("midi.syncSource", 0, 0);
    step();
    CHECK(engine.engine().midi().syncSource() == engine::midi_rt::SyncSource::Internal);
}
