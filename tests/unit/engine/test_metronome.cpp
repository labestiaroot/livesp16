// engine::mix::Metronome and engine::transport::TransportStage (ported from v1): clicks on the exact beat frames
// (± 0), accents on bar starts, pre-count clicks, the stage's settings. The engine-level cases (the click on MAIN
// through the bridge) wait for the engine skeleton.
#include "dsp/GainLaw.h"
#include "engine/mix/Metronome.h"
#include "engine/transport/Transport.h"
#include "engine/transport/TransportStage.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

using engine::BlockContext;
using engine::TransportCmd;
using engine::mix::Metronome;
using engine::transport::Transport;

namespace
{
constexpr int kBlock = engine::kBlockFrames;

struct Rig
{
    Transport transport;
    Metronome metronome;
    std::vector<float> l, r;

    Rig(double rate, double bpm)
    {
        transport.prepare(rate);
        transport.setTempo(bpm);
        metronome.prepare(rate);
    }
    void run(int blocks)
    {
        l.assign(static_cast<std::size_t>(blocks) * kBlock, 0.0f);
        r.assign(l.size(), 0.0f);
        for (int b = 0; b < blocks; ++b)
        {
            BlockContext c {};
            c.sampleRate = transport.sampleRate();
            c.frames = kBlock;
            transport.advance(c);
            metronome.render(c, l.data() + b * kBlock, r.data() + b * kBlock);
        }
    }
};

// Checks that the buffer holds exactly the clicks at `frames` (accent where `accent`) and silence elsewhere.
void checkClicks(const Rig& rig, const std::vector<std::int64_t>& frames, const std::vector<bool>& accent, float gain)
{
    const int len = rig.metronome.clickFrames();
    std::vector<float> expect(rig.l.size(), 0.0f);
    for (std::size_t i = 0; i < frames.size(); ++i)
    {
        const float* table = accent[i] ? rig.metronome.accentTable() : rig.metronome.beatTable();
        for (int j = 0; j < len && frames[i] + j < static_cast<std::int64_t>(expect.size()); ++j)
            expect[static_cast<std::size_t>(frames[i] + j)] = table[j] * gain;
    }
    std::int64_t mismatches = 0, first = -1;
    for (std::size_t i = 0; i < expect.size(); ++i)
        if (rig.l[i] != expect[i] || rig.r[i] != expect[i])
        {
            if (first < 0)
                first = static_cast<std::int64_t>(i);
            ++mismatches;
        }
    INFO("first mismatch at frame " << first);
    CHECK(mismatches == 0);
}
} // namespace

TEST_CASE("transport.metronome: the clicks are 12 ms decaying sines, accent 1.5 kHz, beat 1 kHz", "[metronome]")
{
    Metronome m;
    m.prepare(44100.0);
    CHECK(m.clickFrames() == 529);
    float peakA = 0, peakB = 0;
    int zeroA = 0, zeroB = 0;
    for (int i = 1; i < m.clickFrames(); ++i)
    {
        peakA = std::fmax(peakA, std::fabs(m.accentTable()[i]));
        peakB = std::fmax(peakB, std::fabs(m.beatTable()[i]));
        zeroA += (m.accentTable()[i - 1] < 0) != (m.accentTable()[i] < 0);
        zeroB += (m.beatTable()[i - 1] < 0) != (m.beatTable()[i] < 0);
    }
    CHECK(m.accentTable()[0] == 0.0f); // starts at 0: no step
    CHECK(std::fabs(m.accentTable()[m.clickFrames() - 1]) < 1e-3f);
    CHECK(peakA > 0.8f);
    CHECK(peakB < peakA);
    CHECK(zeroA == 35); // 1.5 kHz: a crossing every 1/3000 s within 528 / 44100 s
    CHECK(zeroB == 23); // 1 kHz: every 1/2000 s
    m.prepare(96000.0);
    CHECK(m.clickFrames() == Metronome::kMaxClickFrames);
}

TEST_CASE("transport.metronome: clicks fall on the beat frames ± 0 at 120 BPM, accents on bar starts", "[metronome]")
{
    Rig rig(44100.0, 120.0);
    rig.metronome.set(true, 1.0f, false);
    rig.transport.command({TransportCmd::Play, 0});
    rig.run(9 * 22050 / kBlock + 20);
    std::vector<std::int64_t> frames;
    std::vector<bool> accent;
    for (int k = 0; k <= 9; ++k)
    {
        frames.push_back(static_cast<std::int64_t>(k) * 22050);
        accent.push_back(k % 4 == 0);
    }
    checkClicks(rig, frames, accent, 1.0f);
}

TEST_CASE("transport.metronome: clicks fall on the beat frames ± 0 at 133.7 BPM, 48 kHz", "[metronome]")
{
    Rig rig(48000.0, 133.7);
    rig.metronome.set(true, 0.5f, false);
    rig.transport.command({TransportCmd::Play, 0});
    const int blocks = 40 * 21541 / kBlock; // ≈ 40 beats
    rig.run(blocks);
    std::vector<std::int64_t> frames;
    std::vector<bool> accent;
    for (std::int64_t k = 0;; ++k)
    {
        const std::int64_t f = (k * 28800000 + 1336) / 1337; // ⌈k · 60 · 48000 / 133.7⌉, exact
        if (f >= static_cast<std::int64_t>(blocks) * kBlock)
            break;
        frames.push_back(f);
        accent.push_back(k % 4 == 0);
    }
    CHECK(frames.size() >= 39);
    checkClicks(rig, frames, accent, 0.5f);
}

TEST_CASE("transport.metronome: the pre-count clicks with the metronome off, the pattern stays silent", "[metronome]")
{
    Rig rig(44100.0, 120.0);
    rig.metronome.set(true, 1.0f, true); // only the pre-count
    rig.transport.command({TransportCmd::Play, 2});
    rig.run(16 * 22050 / kBlock); // lint-ok: 16 beats
    std::vector<std::int64_t> frames;
    std::vector<bool> accent;
    for (int k = 0; k < 8; ++k) // beats −8 … −1: frames 0, 22050, …; bar starts at −8 and −4
    {
        frames.push_back(static_cast<std::int64_t>(k) * 22050);
        accent.push_back(k % 4 == 0);
    }
    checkClicks(rig, frames, accent, 1.0f);
}

TEST_CASE("transport.metronome: off is silent; the accent follows the pattern start", "[metronome]")
{
    Rig rig(44100.0, 120.0);
    rig.metronome.set(false, 1.0f, false);
    rig.transport.command({TransportCmd::Play, 0});
    rig.run(1000);
    checkClicks(rig, {}, {}, 1.0f);

    Rig shifted(44100.0, 120.0);
    shifted.metronome.set(true, 1.0f, false);
    shifted.metronome.setBarOrigin(1.0); // a pattern that started on beat 2
    shifted.transport.command({TransportCmd::Play, 0});
    shifted.run(6 * 22050 / kBlock + 20);
    checkClicks(shifted, {0, 22050, 44100, 66150, 88200, 110250, 132300},
                {false, true, false, false, false, true, false}, 1.0f);
}

TEST_CASE("transport.stage: the click goes into aux at the metronome volume; the pre-count clicks with it off",
          "[metronome]")
{
    engine::transport::TransportStage stage;
    stage.prepare(44100.0);
    CHECK_FALSE(stage.metronomeOn());
    CHECK(stage.metronomeVolume() == 100);
    stage.setMetronome(true);
    stage.setMetronomeVolume(64);
    auto buffers = std::make_unique<engine::BlockBuffers>();
    stage.command({TransportCmd::Play, 0});
    Metronome ref;
    ref.prepare(44100.0);
    const float gain = dsp::GainLaw::gain(64) * Metronome::kPeak;
    BlockContext c {};
    stage.process(c, *buffers);
    buffers->auxActive = false;
    stage.renderClick(c, *buffers);
    REQUIRE(buffers->auxActive);
    for (int i = 0; i < kBlock; ++i)
    {
        CHECK(buffers->aux.l[i] == ref.accentTable()[i] * gain);
        CHECK(buffers->aux.r[i] == buffers->aux.l[i]);
    }
    // Added on top of what aux already held.
    for (int i = 0; i < kBlock; ++i)
        buffers->aux.l[i] = buffers->aux.r[i] = 0.25f;
    stage.process(c, *buffers);
    stage.renderClick(c, *buffers);
    for (int i = 0; i < kBlock; ++i)
        CHECK(buffers->aux.l[i] == 0.25f + ref.accentTable()[kBlock + i] * gain);
    // Off: nothing once the click has finished; a hard stop silences it at once.
    stage.setMetronome(false);
    stage.command({TransportCmd::HardStop, 0});
    stage.process(c, *buffers);
    CHECK(stage.hardStopThisBlock());
    buffers->auxActive = false;
    stage.renderClick(c, *buffers);
    CHECK_FALSE(buffers->auxActive);
    // A 1-bar pre-count clicks with the metronome off and raises timing.preCount.
    stage.command({TransportCmd::Play, 1});
    stage.process(c, *buffers);
    CHECK(buffers->timing.preCount);
    CHECK(stage.preCount());
    buffers->auxActive = false;
    stage.renderClick(c, *buffers);
    CHECK(buffers->auxActive);
}

TEST_CASE("transport.stage: tempo and nudge settings reach the clock", "[metronome]")
{
    engine::transport::TransportStage stage;
    stage.prepare(44100.0);
    auto buffers = std::make_unique<engine::BlockBuffers>();
    stage.setTempo(150.0);
    stage.command({TransportCmd::Play, 0});
    BlockContext c {};
    stage.process(c, *buffers);
    CHECK(c.bpm == 150.0);
    stage.setNudge(+1);
    stage.process(c, *buffers);
    CHECK(c.bpm == 150.0 * (1.0 + static_cast<double>(0.03f)));
    CHECK(stage.bpm() == 150.0);
    stage.setNudgeAmount(10.0f);
    stage.process(c, *buffers);
    CHECK(c.bpm == 150.0 * (1.0 + static_cast<double>(0.1f)));
    stage.setNudge(-1);
    stage.setNudgeAmount(99.0f); // clamped to 50 %
    stage.process(c, *buffers);
    CHECK(c.bpm == 150.0 * (1.0 - static_cast<double>(0.5f)));
    stage.setNudge(0);
    stage.process(c, *buffers);
    CHECK(c.bpm == 150.0);
    stage.setMetronomeVolume(500);
    CHECK(stage.metronomeVolume() == dsp::GainLaw::kMaxIndex);
}
