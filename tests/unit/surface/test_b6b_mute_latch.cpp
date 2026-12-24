// PR-B6B Pass 2 (Forensic QA): Two-layer 16x16 Mute Latch across Performer, PadModes, InputRouter,
// LampModel (BlinkSlow/BlinkFast, BOMB #1 rack mute silencing, SLICE/SCALE suppression),
// ScenePatternSwitcher atomic wrap-boundary commit, and end-to-end Engine/EngineBridge/UiFeed reconcile.
#include "surface/InputRouter.h"
#include "surface/LampRules.h"
#include "surface/PadModes.h"
#include "surface/ShellPort.h"

#include "base/rt/RealtimeContract.h"
#include "domain/EngineSync.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "hal/Input.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

using domain::PadMode;
using hal::Control;
using Kind = hal::ControlEvent::Kind;
using namespace surface;

namespace
{
struct LatchShell final : ShellPort
{
    int selected = 0;
    int bar = 0;
    int focusSceneIdx = -1;
    std::uint32_t capture = kCaptureNone;
    bool inScene = false;
    bool inTrack = false;
    bool globalMixer = false;
    bool matrixRackLayer = false;

    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    bool showing(Destination) const override { return false; }
    void open(Destination) override {}
    void back() override {}
    std::uint32_t captures() const override { return capture; }
    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    bool inMixer() const override { return globalMixer; }
    bool inGlobalMixerLayer() const override { return globalMixer; }
    bool inDeviceMatrixRackLayer() const override { return matrixRackLayer; }
};

void runBlocks(engine::Engine& eng, int blocks, std::array<float*, engine::Engine::kOutputs>& out)
{
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io{};
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

struct EngineLatchRig
{
    std::unique_ptr<engine::Engine> eng = []
    {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig{});
        return e;
    }();
    engine::bridge::EngineBridge bridge{*eng};
    domain::EngineSync sync{bridge, eng->fx()};
    edit::CommandBus bus;
    domain::Performer perf{bus, &bridge};
    LatchShell shell;
    InputRouter router{perf, shell};
    std::vector<std::vector<float>> bufs;
    std::array<float*, engine::Engine::kOutputs> out{};
    double now = 1000.0;

    EngineLatchRig()
    {
        bufs.reserve(engine::Engine::kOutputs);
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
        {
            bufs.push_back(std::vector<float>(engine::kBlockFrames, 0.0f));
            out[static_cast<std::size_t>(c)] = bufs.back().data();
        }
        bus.setApplyHook([this](const edit::ChangeSet& changes, const model::Project& proj)
                         { sync.apply(changes, proj); });
        sync.installProject(bus.project(), [this] { pump(1); });
        pump(4);
    }

    void pump(int blocks) { runBlocks(*eng, blocks, out); }

    void ev(Kind k, Control c, int value = 100)
    {
        hal::ControlEvent e{};
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = hal::kSourceKeyboard;
        router.handle(e, now);
    }
    void press(Control c, int value = 100) { ev(Kind::Press, c, value); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void tapShiftMute()
    {
        press(Control::Shift);
        now += 20.0;
        press(Control::PadModeMute);
        now += 20.0;
        release(Control::PadModeMute);
        now += 20.0;
        release(Control::Shift);
        now += 20.0;
    }
    void chordShiftMutePad(Control pad)
    {
        press(Control::Shift);
        now += 20.0;
        press(Control::PadModeMute);
        now += 20.0;
        press(pad);
        now += 20.0;
        release(pad);
        now += 20.0;
        release(Control::PadModeMute);
        now += 20.0;
        release(Control::Shift);
        now += 20.0;
    }
};
} // namespace

TEST_CASE("Performer two-layer 16x16 armed mute masks, bounds checks, and clearArmedMutes", "[b6b][surface]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};

    CHECK_FALSE(perf.toggleArmRackMute(-1));
    CHECK_FALSE(perf.toggleArmRackMute(base::kRacks));
    CHECK_FALSE(perf.toggleArmTrackMute(-1, 0));
    CHECK_FALSE(perf.toggleArmTrackMute(base::kRacks, 0));
    CHECK_FALSE(perf.toggleArmTrackMute(0, -1));
    CHECK_FALSE(perf.toggleArmTrackMute(0, base::kTracks));
    CHECK(perf.armedTrackMuteMask(-1) == 0u);
    CHECK(perf.armedTrackMuteMask(base::kRacks) == 0u);

    CHECK(perf.toggleArmRackMute(0));
    CHECK(perf.toggleArmRackMute(5));
    CHECK(perf.toggleArmRackMute(15));
    CHECK(perf.armedRackMuteMask() == ((1u << 0) | (1u << 5) | (1u << 15)));
    CHECK_FALSE(perf.toggleArmRackMute(5));
    CHECK(perf.armedRackMuteMask() == ((1u << 0) | (1u << 15)));

    CHECK(perf.toggleArmTrackMute(0, 0));
    CHECK(perf.toggleArmTrackMute(0, 3));
    CHECK(perf.toggleArmTrackMute(4, 7));
    CHECK(perf.toggleArmTrackMute(4, 15));
    CHECK(perf.toggleArmTrackMute(15, 1));
    CHECK(perf.toggleArmTrackMute(15, 14));
    CHECK(perf.armedTrackMuteMask(0) == ((1u << 0) | (1u << 3)));
    CHECK(perf.armedTrackMuteMask(4) == ((1u << 7) | (1u << 15)));
    CHECK(perf.armedTrackMuteMask(15) == ((1u << 1) | (1u << 14)));
    CHECK(perf.armedTrackMuteMask(2) == 0u);

    // Re-tap disarms one track without disturbing others
    CHECK_FALSE(perf.toggleArmTrackMute(4, 7));
    CHECK(perf.armedTrackMuteMask(4) == (1u << 15));

    // clearArmedMutes clears both layers
    perf.clearArmedMutes();
    CHECK(perf.armedRackMuteMask() == 0u);
    for (int r = 0; r < base::kRacks; ++r)
        CHECK(perf.armedTrackMuteMask(r) == 0u);

    // Safe no-op when already cleared
    perf.clearArmedMutes();
    CHECK(perf.armedRackMuteMask() == 0u);
    CHECK(perf.applyCommittedMuteLatch(0, {}) == false);
}

TEST_CASE("InputRouter and PadModes arm-mute chords work on both Rack and Track layers", "[b6b][surface]")
{
    EngineLatchRig r;

    // Global Rack View: SHIFT+MUTE+pad with armMuteMode OFF keeps manual A p.89 muteOthers (does NOT arm)
    r.shell.globalMixer = true;
    r.shell.focusScene(-1);
    REQUIRE_FALSE(r.router.pads().armMuteMode());
    r.chordShiftMutePad(hal::pad(1));
    CHECK(r.perf.armedRackMuteMask() == 0u);
    CHECK(r.perf.rackBus(1, 1).mute);
    REQUIRE(r.perf.undo()); // revert muteOthers

    // Tap SHIFT+MUTE -> enables armMuteMode and enters Mute mode
    r.tapShiftMute();
    CHECK(r.router.pads().armMuteMode());
    CHECK(r.router.pads().mode() == PadMode::Mute);

    // Plain pad in Global Rack View while armMuteMode ON arms & disarms Rack mask without muting immediately
    r.press(hal::pad(3));
    r.now += 20.0;
    r.release(hal::pad(3));
    r.now += 20.0;
    CHECK(r.perf.armedRackMuteMask() == (1u << 2));
    CHECK_FALSE(r.perf.rackBus(2, 2).mute);

    // SHIFT+MUTE+pad chord in Global Rack View arms Rack 5 and re-tap disarms Rack 3
    r.chordShiftMutePad(hal::pad(6));
    CHECK(r.perf.armedRackMuteMask() == ((1u << 2) | (1u << 5)));
    CHECK(r.router.pads().armMuteMode());
    CHECK(r.router.pads().mode() == PadMode::Mute);
    r.chordShiftMutePad(hal::pad(3));
    CHECK(r.perf.armedRackMuteMask() == (1u << 5));

    // Focused Rack View (Rack 2): plain pad and SHIFT+MUTE+pad arm/disarm Layer 2 tracks on Rack 2 only
    r.shell.globalMixer = false;
    r.shell.focusScene(2);
    r.press(hal::pad(4));
    r.now += 20.0;
    r.release(hal::pad(4));
    r.now += 20.0;
    CHECK(r.perf.armedTrackMuteMask(2) == (1u << 3));
    CHECK_FALSE(r.perf.track(2, 3).muted);

    r.chordShiftMutePad(hal::pad(9));
    CHECK(r.perf.armedTrackMuteMask(2) == ((1u << 3) | (1u << 8)));
    CHECK(r.perf.armedTrackMuteMask(0) == 0u);
    CHECK(r.perf.armedRackMuteMask() == (1u << 5));

    r.chordShiftMutePad(hal::pad(4));
    CHECK(r.perf.armedTrackMuteMask(2) == (1u << 8));

    // Second SHIFT+MUTE tap exits armMuteMode and leaves Mute mode back to Play
    r.tapShiftMute();
    CHECK_FALSE(r.router.pads().armMuteMode());
    CHECK(r.router.pads().mode() == PadMode::Play);

    // Out-of-range armMute calls are safe no-ops
    r.router.pads().armMute(-1);
    r.router.pads().armMute(base::kPads);
    CHECK(r.perf.armedTrackMuteMask(2) == (1u << 8));
}

TEST_CASE("LampModel differentiates armed BlinkSlow/BlinkFast, muted, unmuted, SLICE/SCALE suppression and BOMB #1",
          "[b6b][surface]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    LatchShell shell;
    InputRouter router{perf, shell};

    // Global Rack View lamps
    shell.inScene = true;
    shell.focusScene(-1);
    REQUIRE(perf.toggleRackMute(1, 1)); // muted, unarmed
    REQUIRE(perf.toggleRackMute(3, 3)); // muted, armed-to-unmute
    REQUIRE(perf.toggleArmRackMute(2)); // unmuted, armed-to-mute
    REQUIRE(perf.toggleArmRackMute(3)); // muted, armed-to-unmute

    SurfaceOptions opts{};
    opts.mutedPadLevel = 0;
    router.setOptions(opts);

    LampFeed feed{};
    feed.playing = true;
    feed.playStep = 12; // boundary: patLen=16 -> 16-4 = 12 => BlinkSlow
    LampFrame fSlow{};
    router.lamps(fSlow, feed, 100.0);
    CHECK(fSlow[hal::pad(1)].mode == LampMode::On);        // current scene 0, unmuted unarmed
    CHECK(fSlow[hal::pad(2)].mode == LampMode::Off);       // muted unarmed (mutedPadLevel=0)
    CHECK(fSlow[hal::pad(3)].mode == LampMode::BlinkSlow); // unmuted armed-to-mute
    CHECK(fSlow[hal::pad(4)].mode == LampMode::BlinkSlow); // muted armed-to-unmute (visible even at level 0!)

    feed.playStep = 13; // > 12 => BlinkFast
    LampFrame fFast{};
    router.lamps(fFast, feed, 100.0);
    CHECK(fFast[hal::pad(3)].mode == LampMode::BlinkFast);
    CHECK(fFast[hal::pad(4)].mode == LampMode::BlinkFast);

    // Focused Rack View Track lamps (default shell and inScene view)
    shell.inScene = false;
    shell.focusScene(0);
    REQUIRE(perf.toggleMute(0, 1));         // muted, unarmed
    REQUIRE(perf.toggleMute(0, 3));         // muted, armed-to-unmute
    REQUIRE(perf.toggleArmTrackMute(0, 2)); // unmuted, armed-to-mute
    REQUIRE(perf.toggleArmTrackMute(0, 3)); // muted, armed-to-unmute

    feed.playStep = 12;
    LampFrame ftSlow{};
    router.lamps(ftSlow, feed, 100.0);
    CHECK(ftSlow[hal::pad(1)].mode == LampMode::On);
    CHECK(ftSlow[hal::pad(2)].mode == LampMode::Off);
    CHECK(ftSlow[hal::pad(3)].mode == LampMode::BlinkSlow);
    CHECK(ftSlow[hal::pad(4)].mode == LampMode::BlinkSlow);

    feed.playStep = 14;
    LampFrame ftFast{};
    router.lamps(ftFast, feed, 100.0);
    CHECK(ftFast[hal::pad(3)].mode == LampMode::BlinkFast);
    CHECK(ftFast[hal::pad(4)].mode == LampMode::BlinkFast);

    // SLICE / SCALE modes suppress armed track blinking on pads so scale/slice layout stays faithful
    hal::ControlEvent scalePress{};
    scalePress.kind = Kind::Press;
    scalePress.control = Control::PadModeScale;
    scalePress.source = hal::kSourceKeyboard;
    router.handle(scalePress, 200.0);
    LampFrame fScale{};
    router.lamps(fScale, feed, 200.0);
    CHECK(fScale[hal::pad(3)].mode != LampMode::BlinkFast);
    CHECK(fScale[hal::pad(3)].mode != LampMode::BlinkSlow);
    router.handle(scalePress, 220.0); // back to Play

    // BOMB #1: muting Rack 1 silences child tracks in Track lamp rendering (no hit Flash even with step activity)
    REQUIRE(perf.setStepTrigger(1, 0, 0, 0, true));
    shell.focusScene(1);
    LampFeed fHit{};
    fHit.playing = true;
    fHit.playStep = 0;
    fHit.stepSinceMs = 500.0;
    LampFrame fRackMuted{};
    router.lamps(fRackMuted, fHit, 500.0);
    CHECK(fRackMuted[hal::pad(1)].mode != LampMode::Flash);

    // With mutedPadLevel > 0, muted unarmed pad shows Level while armed-to-unmute stays Blink
    opts.mutedPadLevel = 24;
    router.setOptions(opts);
    shell.focusScene(0);
    LampFrame fLevel{};
    router.lamps(fLevel, feed, 500.0);
    CHECK(fLevel[hal::pad(2)].mode == LampMode::Level);
    CHECK(fLevel[hal::pad(2)].level == 24);
    CHECK(fLevel[hal::pad(4)].mode == LampMode::BlinkFast);
}

TEST_CASE("ScenePatternSwitcher commits armed mutes atomically at wrap boundary and switch frame", "[b6b][surface]")
{
    engine::seq::ScenePatternSwitcher sw;
    std::array<std::uint16_t, base::kRacks> trackMask{};
    trackMask[0] = (1u << 1) | (1u << 4);
    trackMask[7] = (1u << 12);
    sw.setArmedMutes((1u << 0) | (1u << 9), trackMask);

    engine::BlockBuffers::Timing timing{};
    engine::BlockContext ctx{};
    ctx.frames = engine::kBlockFrames;

    // Stopped: never commits
    ctx.playing = false;
    ctx.ppqStart = 0.0;
    ctx.ppqEnd = 4.5;
    auto r = sw.advance(ctx, timing);
    CHECK_FALSE(r.muteLatchCommitted);

    // Mid-bar: never commits
    ctx.playing = true;
    ctx.startedThisBlock = true;
    ctx.ppqStart = 0.0;
    ctx.ppqEnd = 0.25;
    r = sw.advance(ctx, timing);
    CHECK_FALSE(r.muteLatchCommitted);

    ctx.startedThisBlock = false;
    ctx.ppqStart = 3.5;
    ctx.ppqEnd = 3.9;
    r = sw.advance(ctx, timing);
    CHECK_FALSE(r.muteLatchCommitted);

    // Crossing wrap boundary at PPQ 4.0 inside [3.9, 4.1)
    ctx.ppqStart = 3.9;
    ctx.ppqEnd = 4.1;
    r = sw.advance(ctx, timing);
    CHECK(r.muteLatchCommitted);
    CHECK(r.frame == engine::seq::frameAt(4.0, 3.9, 0.2 / static_cast<double>(engine::kBlockFrames)));
    CHECK(r.committedRackMuteMask == ((1u << 0) | (1u << 9)));
    CHECK(r.committedTrackMuteMask[0] == ((1u << 1) | (1u << 4)));
    CHECK(r.committedTrackMuteMask[7] == (1u << 12));

    // Subsequent wrap does not re-commit cleared armed masks
    ctx.ppqStart = 7.9;
    ctx.ppqEnd = 8.1;
    r = sw.advance(ctx, timing);
    CHECK_FALSE(r.muteLatchCommitted);

    // Wrap exactly at block start commits at frame 0
    sw.setArmedMutes(1u << 2, {});
    ctx.ppqStart = 12.0;
    ctx.ppqEnd = 12.2;
    r = sw.advance(ctx, timing);
    CHECK(r.muteLatchCommitted);
    CHECK(r.frame == 0);
    CHECK(r.committedRackMuteMask == (1u << 2));

    // Quantized Beat switch mid-bar also commits armed mutes at switch frame
    sw.setUnit(engine::seq::SwitchUnit::Beat);
    sw.setArmedMutes(1u << 4, {});
    sw.request(0, 1);
    ctx.ppqStart = 12.9;
    ctx.ppqEnd = 13.1;
    r = sw.advance(ctx, timing);
    CHECK(r.switched);
    CHECK(r.muteLatchCommitted);
    CHECK(r.committedRackMuteMask == (1u << 4));
    CHECK(r.frame == engine::seq::frameAt(13.0, 12.9, 0.2 / static_cast<double>(engine::kBlockFrames)));

    // reset() clears armed masks
    sw.setArmedMutes(0x00FFu, trackMask);
    sw.reset();
    ctx.playing = true;
    ctx.startedThisBlock = true;
    ctx.ppqStart = 3.9;
    ctx.ppqEnd = 4.1;
    r = sw.advance(ctx, timing);
    CHECK_FALSE(r.muteLatchCommitted);
}

TEST_CASE("End-to-end 16x16 Mute Latch commit through Engine, UiFeed, BOMB #1 gating and single undo group",
          "[b6b][surface]")
{
    EngineLatchRig r;

    // Pre-mute Rack 2 and (Rack 1, Track 4) to verify simultaneous arm-to-mute and arm-to-unmute
    REQUIRE(r.perf.toggleRackMute(2, 2));
    REQUIRE(r.perf.toggleMute(1, 4));
    r.pump(4);
    REQUIRE(r.eng->mixer().rackBus(2).mute);
    REQUIRE(r.eng->mixer().strip(1, 4).mute);
    REQUIRE((r.eng->emitRacksMask() & (1u << 0)) != 0u);
    REQUIRE((r.eng->emitRacksMask() & (1u << 2)) == 0u); // BOMB #1 initially gating Rack 2

    // Arm multiple racks and tracks across multiple racks simultaneously
    REQUIRE(r.perf.toggleArmRackMute(0));      // unmuted -> mute (BOMB #1)
    REQUIRE(r.perf.toggleArmRackMute(2));      // muted -> unmute
    REQUIRE(r.perf.toggleArmTrackMute(0, 2));  // unmuted -> mute
    REQUIRE(r.perf.toggleArmTrackMute(1, 4));  // muted -> unmute
    REQUIRE(r.perf.toggleArmTrackMute(5, 11)); // unmuted -> mute
    REQUIRE(r.perf.toggleArmTrackMute(15, 0)); // unmuted -> mute
    REQUIRE(r.perf.toggleArmTrackMute(15, 15));

    // Start transport and advance mid-bar (~200 blocks at 120 BPM, 44.1 kHz, 64 frames/block)
    r.perf.play();
    r.pump(200);
    const auto midFeed = r.eng->uiFeed();
    CHECK(midFeed.muteLatchCommitSeq == 0u);
    CHECK_FALSE(r.eng->mixer().rackBus(0).mute);
    CHECK(r.eng->mixer().rackBus(2).mute);
    CHECK_FALSE(r.eng->mixer().strip(5, 11).mute);
    CHECK((r.eng->emitRacksMask() & (1u << 0)) != 0u);

    // Advance past 1-bar wrap (1378.125 blocks)
    r.pump(1200);
    const auto postFeed = r.eng->uiFeed();
    REQUIRE(postFeed.muteLatchCommitSeq == 1u);
    CHECK(postFeed.muteLatchCommittedRackMask == ((1u << 0) | (1u << 2)));
    CHECK(postFeed.muteLatchCommittedTrackMask[0] == (1u << 2));
    CHECK(postFeed.muteLatchCommittedTrackMask[1] == (1u << 4));
    CHECK(postFeed.muteLatchCommittedTrackMask[5] == (1u << 11));
    CHECK(postFeed.muteLatchCommittedTrackMask[15] == ((1u << 0) | (1u << 15)));

    // Engine mixer and BOMB #1 emitRacksMask updated atomically at wrap
    CHECK(r.eng->mixer().rackBus(0).mute);
    CHECK_FALSE(r.eng->mixer().rackBus(2).mute);
    CHECK((r.eng->emitRacksMask() & (1u << 0)) == 0u);
    CHECK((r.eng->emitRacksMask() & (1u << 2)) != 0u);
    CHECK(r.eng->mixer().strip(0, 2).mute);
    CHECK_FALSE(r.eng->mixer().strip(1, 4).mute);
    CHECK(r.eng->mixer().strip(5, 11).mute);
    CHECK(r.eng->mixer().strip(15, 0).mute);
    CHECK(r.eng->mixer().strip(15, 15).mute);

    // Arm Rack 7 AFTER wrap snapshot before reconcile: must stay armed!
    REQUIRE(r.perf.toggleArmRackMute(7));

    // Reconcile into Performer in 1 single "MUTE LATCH" undo group
    REQUIRE(r.perf.applyCommittedMuteLatch(postFeed.muteLatchCommittedRackMask, postFeed.muteLatchCommittedTrackMask));
    CHECK(r.perf.undoLabel() == "MUTE LATCH");
    CHECK(r.perf.armedRackMuteMask() == (1u << 7));
    for (int rack = 0; rack < base::kRacks; ++rack)
        CHECK(r.perf.armedTrackMuteMask(rack) == 0u);

    CHECK(r.perf.rackBus(0, 0).mute);
    CHECK_FALSE(r.perf.rackBus(2, 2).mute);
    CHECK(r.perf.track(0, 2).muted);
    CHECK_FALSE(r.perf.track(1, 4).muted);
    CHECK(r.perf.track(5, 11).muted);
    CHECK(r.perf.track(15, 0).muted);
    CHECK(r.perf.track(15, 15).muted);

    // 1 single Undo reverts ALL committed racks & tracks across 16x16 in both model and engine
    REQUIRE(r.perf.undo());
    r.pump(4);
    CHECK_FALSE(r.perf.rackBus(0, 0).mute);
    CHECK(r.perf.rackBus(2, 2).mute);
    CHECK_FALSE(r.perf.track(0, 2).muted);
    CHECK(r.perf.track(1, 4).muted);
    CHECK_FALSE(r.perf.track(5, 11).muted);
    CHECK_FALSE(r.perf.track(15, 0).muted);
    CHECK_FALSE(r.perf.track(15, 15).muted);
    CHECK_FALSE(r.eng->mixer().rackBus(0).mute);
    CHECK(r.eng->mixer().rackBus(2).mute);
    CHECK_FALSE(r.eng->mixer().strip(5, 11).mute);

    // 1 single Redo reapplies ALL atomically
    REQUIRE(r.perf.redo());
    r.pump(4);
    CHECK(r.perf.rackBus(0, 0).mute);
    CHECK_FALSE(r.perf.rackBus(2, 2).mute);
    CHECK(r.perf.track(5, 11).muted);
    CHECK(r.eng->mixer().rackBus(0).mute);
    CHECK_FALSE(r.eng->mixer().rackBus(2).mute);

    // Next wrap commits Rack 7, bumping muteLatchCommitSeq to 2
    r.pump(1400);
    const auto secondFeed = r.eng->uiFeed();
    CHECK(secondFeed.muteLatchCommitSeq == 2u);
    CHECK(secondFeed.muteLatchCommittedRackMask == (1u << 7));
    CHECK(r.eng->mixer().rackBus(7).mute);

    // clearArmedMutes prevents pending armed masks from committing on the next wrap
    REQUIRE(r.perf.toggleArmRackMute(11));
    r.perf.clearArmedMutes();
    r.pump(1400);
    CHECK(r.eng->uiFeed().muteLatchCommitSeq == 2u);
    CHECK_FALSE(r.eng->mixer().rackBus(11).mute);
}
