// C28 (engine::mod::Ribbon + Engine): Mode::Scratch ledMask, scratchActive/scratchTargets across HeldPads/SelectedTrack/
// AllTracks, ControlId::RibbonScratchLaw via EngineBridge, and end-to-end Engine audio scratch under ScopedRealtimeThread.
#include "base/rt/RealtimeContract.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "unit/engine/VoiceHarness.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <vector>

using engine::AudioIO;
using engine::Engine;
using engine::bridge::ControlId;
using engine::bridge::EngineBridge;
using engine::mod::Ribbon;
using ApplyTo = engine::mod::RibbonApplyTo;
using Mode = engine::mod::RibbonMode;
using params::ParamId;

namespace
{
engine::notes::NoteEvent padNote(int track, bool down)
{
    engine::notes::NoteEvent e {};
    e.track = static_cast<std::uint8_t>(track);
    e.velocity = static_cast<std::uint8_t>(down ? 100 : 0);
    e.kind = down ? engine::notes::NoteKind::On : engine::notes::NoteKind::Off;
    e.source = engine::notes::NoteSource::Pad;
    return e;
}

struct EngineOut
{
    std::vector<float> l, r;
};

EngineOut runEngineBlocks(Engine& e, int blocks)
{
    EngineOut o;
    std::vector<std::vector<float>> bufs(Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::array<float*, Engine::kOutputs> out {};
    for (int c = 0; c < Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    std::array<float, engine::kBlockFrames> sil {};
    std::array<const float*, 2> in {sil.data(), sil.data()};

    for (int b = 0; b < blocks; ++b)
    {
        AudioIO io;
        io.in = in.data();
        io.numIn = 2;
        io.out = out.data();
        io.numOut = Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        {
            base::rt::ScopedRealtimeThread rt;
            e.process(io);
        }
        o.l.insert(o.l.end(), bufs[0].begin(), bufs[0].end());
        o.r.insert(o.r.end(), bufs[1].begin(), bufs[1].end());
    }
    return o;
}
} // namespace

TEST_CASE("ribbon.scratch: ledMask, scratchActive, scratchTargets across ApplyTo modes", "[engine][ribbon][scratch]")
{
    Ribbon r;
    r.prepare(44100.0);
    engine::notes::PadState pads;
    pads.selected = 3;

    // Outside Mode::Scratch, scratchActive is false and scratchTargets is 0.
    r.setMode(Mode::Pitch);
    r.onStrip(64, true);
    r.observe({}, pads);
    CHECK_FALSE(r.scratchActive());
    CHECK(r.scratchTargets() == 0);
    r.onStrip(64, false);

    // Switch to Mode::Scratch: single-LED position dot when touched, 0 when lifted without hold.
    r.setMode(Mode::Scratch);
    CHECK_FALSE(r.scratchActive());
    CHECK(r.ledMask() == 0);

    r.onStrip(0, true);
    r.observe({}, pads);
    CHECK(r.scratchActive());
    CHECK(r.ledMask() == 0x01u);
    CHECK(r.scratchPos01() == Catch::Approx(0.0f));

    r.onStrip(64, true);
    CHECK(r.ledMask() == 0x10u);
    CHECK(r.scratchPos01() == Catch::Approx(64.0f / 127.0f));

    r.onStrip(127, true);
    CHECK(r.ledMask() == 0x80u);
    CHECK(r.scratchPos01() == Catch::Approx(1.0f));

    // HeldPads: only held pad tracks.
    r.setApplyTo(ApplyTo::HeldPads);
    {
        const auto ev = padNote(2, true);
        r.observe(std::span<const engine::notes::NoteEvent>(&ev, 1), pads);
    }
    CHECK(r.scratchTargets() == (1u << 2));

    // Under HOLD, releasing strip keeps scratchActive and ledMask latched.
    r.setHold(true);
    r.onStrip(127, false);
    r.observe({}, pads);
    CHECK(r.scratchActive());
    CHECK(r.ledMask() == 0x80u);
    CHECK(r.scratchHold());
    CHECK_FALSE(r.scratchContact());
    // Releasing pad under HOLD retains sticky target.
    {
        const auto ev = padNote(2, false);
        r.observe(std::span<const engine::notes::NoteEvent>(&ev, 1), pads);
    }
    CHECK(r.scratchTargets() == (1u << 2));

    // SelectedTrack: targets selected track even with no held pads.
    r.setHold(false);
    r.onStrip(48, true);
    r.setApplyTo(ApplyTo::SelectedTrack);
    r.observe({}, pads);
    CHECK(r.scratchTargets() == (1u << 3));

    // AllTracks: targets all 16 tracks.
    r.setApplyTo(ApplyTo::AllTracks);
    r.observe({}, pads);
    CHECK(r.scratchTargets() == 0xFFFFu);

    // Changing mode cancels HOLD and deactivates scratch.
    r.setHold(true);
    r.onStrip(64, false);
    r.setMode(Mode::Pitch);
    r.observe({}, pads);
    CHECK_FALSE(r.hold());
    CHECK_FALSE(r.scratchActive());
    CHECK(r.scratchTargets() == 0);
}

TEST_CASE("engine.scratch: ControlId::RibbonScratchLaw and end-to-end Engine audio scratch", "[engine][scratch][rt]")
{
    voicetest::TestBuffer buf(voicetest::sine(88200, 330.0, voicetest::kRate, 0.5f)); // 2.0 s loop
    auto e = std::make_unique<Engine>();
    e->prepare(engine::EngineConfig {});
    EngineBridge bridge(*e);

    // Verify ControlId::RibbonScratchLaw reaches Engine::ribbon().
    REQUIRE(bridge.control(ControlId::RibbonScratchLaw, 0.0f, true));
    runEngineBlocks(*e, 2);
    CHECK(e->ribbon().scratchDirect());
    REQUIRE(bridge.control(ControlId::RibbonScratchLaw, 0.0f, false));
    runEngineBlocks(*e, 2);
    CHECK_FALSE(e->ribbon().scratchDirect());

    // Install looping sample on track 0, target SelectedTrack (track 0), trigger pad 0.
    REQUIRE(bridge.installSample(0, 0, buf.get()));
    const auto scope0 = base::Scope::ofTrack(base::SceneIndex {0}, base::TrackIndex {0});
    REQUIRE(bridge.setParam(ParamId::PlaybackLoop, scope0, 1.0f));
    REQUIRE(bridge.control(ControlId::RibbonApplyTo, static_cast<float>(ApplyTo::SelectedTrack)));
    runEngineBlocks(*e, 4);

    engine::notes::LiveNote hit;
    hit.pad = 0;
    hit.track = 0;
    hit.velocity = 127;
    REQUIRE(bridge.postNote(hit));

    // Advance playback into the middle of the 2 s sample (~0.35).
    runEngineBlocks(*e, 480);
    const float posBeforeScratch = e->sources().sample(0).voice().playPosition();
    REQUIRE(posBeforeScratch > 0.25f);
    REQUIRE(posBeforeScratch < 0.50f);

    // Switch to Mode::Scratch and sweep down across multiple blocks.
    REQUIRE(bridge.control(ControlId::RibbonMode, static_cast<float>(Mode::Scratch)));
    REQUIRE(bridge.control(ControlId::RibbonStrip, 112.0f, true));
    runEngineBlocks(*e, 2);

    float downPeak = 0.0f;
    for (int step = 1; step <= 24; ++step)
    {
        const float pos = std::max(0.0f, 112.0f - 4.0f * static_cast<float>(step));
        REQUIRE(bridge.control(ControlId::RibbonStrip, pos, true));
        const auto out = runEngineBlocks(*e, 1);
        for (float s : out.l)
        {
            REQUIRE(std::isfinite(s));
            downPeak = std::max(downPeak, std::fabs(s));
        }
    }
    const float posAfterDown = e->sources().sample(0).voice().playPosition();
    CHECK(downPeak > 0.05f);
    CHECK(posAfterDown < posBeforeScratch - 0.01f);

    // Sweep up across multiple blocks -> playPosition moves forward with audible finite output.
    float upPeak = 0.0f;
    for (int step = 1; step <= 32; ++step)
    {
        const float pos = std::min(127.0f, 16.0f + 3.5f * static_cast<float>(step));
        REQUIRE(bridge.control(ControlId::RibbonStrip, pos, true));
        const auto out = runEngineBlocks(*e, 1);
        for (float s : out.l)
        {
            REQUIRE(std::isfinite(s));
            upPeak = std::max(upPeak, std::fabs(s));
        }
    }
    const float posAfterUp = e->sources().sample(0).voice().playPosition();
    CHECK(upPeak > 0.05f);
    CHECK(posAfterUp > posAfterDown + 0.01f);

    // Release scratch strip (no hold) -> smooth forward continuation.
    REQUIRE(bridge.control(ControlId::RibbonStrip, 127.0f, false));
    const auto tailOut = runEngineBlocks(*e, 48);
    float tailPeak = 0.0f;
    for (float s : tailOut.l)
    {
        REQUIRE(std::isfinite(s));
        tailPeak = std::max(tailPeak, std::fabs(s));
    }
    const float posAfterRelease = e->sources().sample(0).voice().playPosition();
    CHECK(tailPeak > 0.05f);
    CHECK(posAfterRelease > posAfterUp + 0.01f);
}
