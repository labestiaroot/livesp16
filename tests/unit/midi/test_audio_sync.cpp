// AUDIO IN sync (v2) in the engine's MIDI stage: the audio input's beat grid (engine frames, published by
// app/AudioBeatSync through MidiHub::publishAudioGrid) steers the transport through the same correction as PRO DJ LINK:
// BEAT aligns the beat, BAR (beat 1 marked) the bar; a holding grid shows the sync as lost and keeps the tempo; the
// followed tempo is what the UI feed shows (UiFeed::syncBpm / syncLost).
#include "MidiRig.h"

#include <catch_amalgamated.hpp>

#include <cmath>

using engine::midi_rt::BeatGrid;
using engine::midi_rt::SyncSource;
using miditest::Rig;

namespace
{
constexpr double kRate = base::kEngineRate;
constexpr int kBlock = engine::kBlockFrames;

BeatGrid grid(double bpm, double beatFrame, BeatGrid::Mode mode, int beatInBar = 1)
{
    BeatGrid g;
    g.valid = true;
    g.bpm = bpm;
    g.beatFrame = beatFrame;
    g.beatInBar = beatInBar;
    g.mode = mode;
    return g;
}
double off(double a, double period) { return std::fabs(std::remainder(a, period)); }
} // namespace

TEST_CASE("AUDIO IN sync: the transport takes the grid's tempo and beat (BEAT) or bar (BAR)")
{
    for (const auto mode : {BeatGrid::Beat, BeatGrid::Bar})
    {
        INFO("mode " << static_cast<int>(mode));
        Rig r;
        r.midi().setSyncSource(SyncSource::AudioIn);
        r.play(120.0);
        r.blocks(10);
        const double beatFrame = 30000.5; // beat 2 of the input's bar
        r.e->midi().hub().publishAudioGrid(grid(126.0, beatFrame, mode, 2));
        r.blocks(static_cast<int>(3.0 * kRate / kBlock));
        CHECK(std::fabs(r.e->transport().effectiveBpm() - 126.0) < 0.3);
        const double F = static_cast<double>(r.frame());
        const double input = 1.0 + (F - beatFrame) * 126.0 / (60.0 * kRate); // quarters since the input's bar start
        const double ppq = r.e->transport().ppq();
        CHECK(off(ppq - input, mode == BeatGrid::Bar ? 4.0 : 1.0) < 0.003);
        CHECK(r.midi().syncSource() == SyncSource::AudioIn);
        CHECK(r.midi().syncTempo() == Catch::Approx(126.0f)); // UiFeed::syncBpm
        CHECK_FALSE(r.midi().syncLost());
    }
}

TEST_CASE("AUDIO IN sync: a small phase error is steered (no jump), a large one jumps")
{
    Rig r;
    r.midi().setSyncSource(SyncSource::AudioIn);
    r.play(124.0);
    r.midi().setAudioGrid(grid(124.0, 0.0, BeatGrid::Beat));
    r.blocks(400);
    const auto phase = [&](double beatFrame)
    {
        const double input = (static_cast<double>(r.frame()) - beatFrame) * 124.0 / (60.0 * kRate);
        return std::remainder(r.e->transport().ppq() - input, 1.0);
    };
    REQUIRE(std::fabs(phase(0.0)) < 0.002);
    // 10 ms later beats (0.02 quarters): under kAudioJump, steered within ±2 %.
    const double later = 0.010 * kRate;
    r.midi().setAudioGrid(grid(124.0, later, BeatGrid::Beat));
    double last = r.e->transport().ppq();
    double minStep = 1e9;
    for (int i = 0; i < 1000; ++i) // ~1.5 s: four of the audio steering's time constants
    {
        r.blocks(1);
        const double now = r.e->transport().ppq();
        minStep = std::min(minStep, now - last);
        last = now;
    }
    const double nominal = 124.0 / (60.0 * kRate) * kBlock;
    CHECK(minStep > nominal * 0.97); // never a jump back
    CHECK(std::fabs(phase(later)) < 0.002);
    // A quarter-beat away: jumps.
    const double far = later + 0.25 * 60.0 / 124.0 * kRate;
    r.midi().setAudioGrid(grid(124.0, far, BeatGrid::Beat));
    r.blocks(2);
    CHECK(std::fabs(phase(far)) < 0.01);
}

TEST_CASE("AUDIO IN sync: a holding grid keeps the tempo and shows the sync lost; INTERNAL clears the display")
{
    Rig r;
    r.midi().setSyncSource(SyncSource::AudioIn);
    r.play(120.0);
    auto g = grid(130.0, 0.0, BeatGrid::Beat);
    r.midi().setAudioGrid(g);
    r.blocks(300);
    CHECK(std::fabs(r.e->transport().effectiveBpm() - 130.0) < 0.3);
    g.holding = true;
    r.midi().setAudioGrid(g);
    r.blocks(2);
    CHECK(r.midi().syncLost());
    CHECK(std::fabs(r.e->transport().effectiveBpm() - 130.0) < 0.3);
    r.midi().setAudioGrid(BeatGrid {}); // nothing found (searching): the transport keeps its corrected rate
    r.blocks(100);
    CHECK(r.midi().syncLost());
    CHECK(std::fabs(r.e->transport().effectiveBpm() - 130.0) < 0.3);
    r.midi().setSyncSource(SyncSource::Internal);
    r.blocks(2);
    CHECK(r.midi().syncTempo() == 0.0f);
    CHECK_FALSE(r.midi().syncLost());
    CHECK_FALSE(r.midi().followingGrid());
}
