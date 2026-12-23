// Bloque 5 Pass 2 (Forensic QA): surface-layer pad mode holds, Global Rack View Play override, kCapturePads LED
// precedence, TRACK + pad silentSelect restoration, silenced Flash suppression (mute / anySolo / Rack Mute), and
// 0-frame-lag stepHeld / playStep lamp reflection.
// Covers G1, G4, G5, G7, G8, G9, G10, G11, G12, G13, G14, G15, G16.
#include "surface/InputRouter.h"
#include "surface/LampRules.h"
#include "surface/PadModes.h"
#include "surface/ShellPort.h"

#include "base/rt/RealtimeContract.h"
#include "domain/SliceEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "hal/Input.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

using domain::PadMode;
using hal::Control;
using Kind = hal::ControlEvent::Kind;
using namespace surface;

namespace
{
struct SurfaceShell final : ShellPort
{
    int selected = 0;
    int bar = 0;
    int focusSceneIdx = -1;
    std::uint32_t capture = kCaptureNone;
    bool inScene = false;
    bool inTrack = false;
    bool globalMixer = false;
    bool matrixRackLayer = false;
    std::vector<hal::ControlEvent> forwarded;
    std::vector<int> hits;
    std::vector<std::pair<int, int>> openedTrackViews;

    void forward(const hal::ControlEvent& e, double) override { forwarded.push_back(e); }
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    void trackHit(int t, double) override { hits.push_back(t); }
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
    void openTrackView(int s, int t) override
    {
        focusSceneIdx = s;
        selected = t;
        inScene = false;
        inTrack = true;
        openedTrackViews.emplace_back(s, t);
    }
};

void runBlocks(engine::Engine& eng, int blocks)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out{};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (int k = 0; k < blocks; ++k)
    {
        engine::AudioIO io;
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        eng.process(io);
    }
}

struct EngineRig
{
    std::unique_ptr<engine::Engine> eng = []
    {
        auto e = std::make_unique<engine::Engine>();
        e->prepare(engine::EngineConfig{});
        return e;
    }();
    engine::bridge::EngineBridge bridge{*eng};
    edit::CommandBus bus;
    domain::Performer perf{bus, &bridge};
    SurfaceShell shell;
    InputRouter router{perf, shell};
    double now = 1000.0;

    void ev(Kind k, Control c, int value = 100, std::uint8_t source = hal::kSourceKeyboard)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(value);
        e.source = source;
        router.handle(e, now);
    }
    void press(Control c, int value = 100) { ev(Kind::Press, c, value); }
    void release(Control c) { ev(Kind::Release, c, 0); }
    void tap(Control c, int value = 100)
    {
        press(c, value);
        release(c);
    }
    LampFrame lamps(const LampFeed& feed = {}) const
    {
        LampFrame frame;
        router.lamps(frame, feed, now);
        return frame;
    }
    std::vector<int> playedPadTracks()
    {
        runBlocks(*eng, 1);
        std::vector<int> out;
        for (const auto& n : eng->router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.source == engine::notes::NoteSource::Pad)
                out.push_back(n.track);
        return out;
    }
    void setTrackType(int scene, int track, double typeVal)
    {
        bus.execute(std::make_unique<edit::SetParam>(
            params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track}),
            typeVal));
    }
};
} // namespace

TEST_CASE("B5 G1/G9/G12/G15/G16: PadModes modeHoldActive, heldMode, modeHoldProgress clamping, reset, and NaN/Inf "
          "fuzzing",
          "[surface][b5][padmodes][hold]")
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    SurfaceShell shell;
    PadModes pads{perf, shell};
    constexpr double kBaseMs = 1000.0;

    // Default holdMs == 0: never enters hold state.
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Play);
    CHECK(pads.modeHoldProgress(kBaseMs) == 0.0f);

    // Adversarial setModeHoldMs inputs clamp safely to 0.0 (IMMEDIATELY).
    for (const double badMs : {std::numeric_limits<double>::quiet_NaN(), -std::numeric_limits<double>::infinity(),
                               std::numeric_limits<double>::infinity(), -1.0, -1e9, 0.0})
    {
        CAPTURE(badMs);
        pads.setModeHoldMs(badMs);
        CHECK(pads.modeKey(Control::PadModeScale, true, kBaseMs));
        CHECK_FALSE(pads.modeHoldActive());
        CHECK(pads.mode() == PadMode::Scale);
        CHECK(pads.modeHoldProgress(kBaseMs) == 0.0f);
        CHECK(pads.modeKey(Control::PadModeScale, false, kBaseMs));
        CHECK(pads.modeKey(Control::PadModeScale, true, kBaseMs));
        CHECK(pads.mode() == PadMode::Play);
        CHECK(pads.modeKey(Control::PadModeScale, false, kBaseMs));
    }

    // Configure 1000 ms hold threshold and verify monotonic progression + boundary clamping.
    pads.setModeHoldMs(1000.0);
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.modeHoldProgress(kBaseMs) == 0.0f);

    const double startMs = 1000.0;
    CHECK(pads.modeKey(Control::PadModeTrack, true, startMs));
    CHECK(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Track);
    CHECK(pads.mode() == PadMode::Play);

    // nowMs < startMs clamps cleanly to 0.0f.
    CHECK(pads.modeHoldProgress(startMs - 500.0) == 0.0f);
    CHECK(pads.modeHoldProgress(startMs - 0.001) == 0.0f);

    float prev = -1.0f;
    for (const double t : {1000.0, 1100.0, 1250.0, 1500.0, 1750.0, 1999.0, 2000.0, 2500.0})
    {
        const float prog = pads.modeHoldProgress(t);
        CAPTURE(t, prog);
        CHECK(std::isfinite(prog));
        CHECK(prog >= 0.0f);
        CHECK(prog <= 1.0f);
        CHECK(prog >= prev);
        prev = prog;
    }
    CHECK(pads.modeHoldProgress(1250.0) == Catch::Approx(0.25f));
    CHECK(pads.modeHoldProgress(1500.0) == Catch::Approx(0.5f));
    CHECK(pads.modeHoldProgress(1750.0) == Catch::Approx(0.75f));
    CHECK(pads.modeHoldProgress(2000.0) == Catch::Approx(1.0f));
    CHECK(pads.modeHoldProgress(9999.0) == Catch::Approx(1.0f));

    // Non-finite and extreme timestamps remain finite and clamped within [0.0f, 1.0f].
    CHECK(pads.modeHoldProgress(std::numeric_limits<double>::quiet_NaN()) == 0.0f);
    CHECK(pads.modeHoldProgress(std::numeric_limits<double>::infinity()) == 0.0f);
    CHECK(pads.modeHoldProgress(-std::numeric_limits<double>::infinity()) == 0.0f);
    CHECK(pads.modeHoldProgress(std::numeric_limits<double>::lowest()) == 0.0f);
    CHECK(pads.modeHoldProgress(-1e18) == 0.0f);
    CHECK(pads.modeHoldProgress(std::numeric_limits<double>::max()) == 1.0f);
    CHECK(pads.modeHoldProgress(1e18) == 1.0f);

    // tick() with NaN, -Inf, or below threshold must NOT prematurely latch.
    pads.tick(std::numeric_limits<double>::quiet_NaN());
    CHECK(pads.modeHoldActive());
    CHECK(pads.mode() == PadMode::Play);
    pads.tick(-std::numeric_limits<double>::infinity());
    CHECK(pads.modeHoldActive());
    CHECK(pads.mode() == PadMode::Play);
    pads.tick(1999.0);
    CHECK(pads.modeHoldActive());
    CHECK(pads.mode() == PadMode::Play);

    // Setting the same holdMs preserves the active hold; changing holdMs resets it cleanly.
    pads.setModeHoldMs(1000.0);
    CHECK(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Track);
    pads.setModeHoldMs(500.0);
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Play);
    CHECK(pads.modeHoldProgress(1500.0) == 0.0f);
    pads.modeKey(Control::PadModeTrack, false, 1500.0);

    // Restore 1000 ms: early release cancels hold for every mode key.
    pads.setModeHoldMs(1000.0);
    for (const auto& entry :
         {std::pair{Control::PadModeTrack, PadMode::Track}, std::pair{Control::PadModeMute, PadMode::Mute},
          std::pair{Control::PadModeSlice, PadMode::Slice}, std::pair{Control::PadModeScale, PadMode::Scale}})
    {
        CAPTURE(static_cast<int>(entry.second));
        pads.modeKey(entry.first, true, 2000.0);
        CHECK(pads.modeHoldActive());
        CHECK(pads.heldMode() == entry.second);
        CHECK(pads.modeHoldProgress(2500.0) == Catch::Approx(0.5f));
        pads.modeKey(entry.first, false, 2900.0);
        CHECK_FALSE(pads.modeHoldActive());
        CHECK(pads.heldMode() == PadMode::Play);
        CHECK(pads.modeHoldProgress(2900.0) == 0.0f);
        CHECK(pads.mode() == PadMode::Play);
    }

    // Holding past threshold latches on tick() and clears hold state.
    pads.modeKey(Control::PadModeScale, true, 3000.0);
    CHECK(pads.modeHoldActive());
    pads.tick(4000.0);
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Play);
    CHECK(pads.modeHoldProgress(4000.0) == 0.0f);
    CHECK(pads.mode() == PadMode::Scale);
    pads.modeKey(Control::PadModeScale, false, 4050.0);

    // MUTE hold cancelled by solo() / muteOthers() clears modeHoldActive cleanly.
    pads.modeKey(Control::PadModeMute, true, 5000.0);
    CHECK(pads.modeHoldActive());
    pads.solo(2, 5200.0);
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Play);
    CHECK(pads.modeHoldProgress(5200.0) == 0.0f);
    pads.modeKey(Control::PadModeMute, false, 5300.0);
    CHECK(pads.mode() == PadMode::Scale);

    pads.modeKey(Control::PadModeMute, true, 6000.0);
    CHECK(pads.modeHoldActive());
    pads.muteOthers(1, 6200.0);
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Play);
    pads.modeKey(Control::PadModeMute, false, 6300.0);
    CHECK(pads.mode() == PadMode::Scale);

    // silentSelect() cancels a held TRACK key; out-of-range pad indices are ignored safely.
    pads.modeKey(Control::PadModeTrack, true, 7000.0);
    CHECK(pads.modeHoldActive());
    pads.silentSelect(-1);
    pads.silentSelect(base::kPads);
    CHECK(pads.modeHoldActive());
    pads.silentSelect(3);
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Play);
    CHECK(pads.modeHoldProgress(7200.0) == 0.0f);
    CHECK(shell.selected == 3);
    pads.modeKey(Control::PadModeTrack, false, 7300.0);
    CHECK(pads.mode() == PadMode::Scale);

    // SLICE hold reaching threshold on a MIDI track is refused and clears hold state.
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                 base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{4}), 2.0));
    shell.selected = 4;
    pads.sync();
    pads.modeKey(Control::PadModeSlice, true, 8000.0);
    CHECK(pads.modeHoldActive());
    pads.tick(9000.0);
    CHECK_FALSE(pads.modeHoldActive());
    CHECK(pads.heldMode() == PadMode::Play);
    CHECK(pads.mode() == PadMode::Scale);
    pads.modeKey(Control::PadModeSlice, false, 9050.0);
}

TEST_CASE("B5 G4: InputRouter forces PadMode::Play in Global Rack View across Slice/Scale transitions and restores on "
          "exit",
          "[surface][b5][g4][global]")
{
    EngineRig rig;
    rig.shell.focusSceneIdx = -1;

    // Exercise all three canonical Global Rack surfaces: Home scene grid, Mixer Racks layer, DeviceMatrix Rack tab.
    for (const int surfaceIdx : {0, 1, 2})
    {
        CAPTURE(surfaceIdx);
        rig.shell.inScene = (surfaceIdx == 0);
        rig.shell.globalMixer = (surfaceIdx == 1);
        rig.shell.matrixRackLayer = (surfaceIdx == 2);
        rig.shell.focusSceneIdx = -1;
        REQUIRE(isGlobalRackView(rig.shell));

        // Transition Play -> Slice: Performer is forced to Play, Slice LED is suppressed.
        // In SceneView without SHIFT/MUTE, sceneViewSilent encodes engine router padState().mode as Mute.
        rig.tap(Control::PadModeSlice);
        runBlocks(*rig.eng, 1);
        CHECK(rig.router.pads().mode() == PadMode::Slice);
        CHECK(rig.perf.padMode() == PadMode::Play);
        CHECK(rig.eng->router().padState().mode ==
              (rig.shell.inScene ? engine::notes::PadMode::Mute : engine::notes::PadMode::Play));
        auto f = rig.lamps();
        CHECK(f[Control::PadModeSlice].mode == LampMode::Off);
        CHECK(f[Control::PadModeScale].mode == LampMode::Off);

        // Transition Slice -> Scale: Performer stays forced to Play, Scale LED is suppressed.
        rig.tap(Control::PadModeScale);
        runBlocks(*rig.eng, 1);
        CHECK(rig.router.pads().mode() == PadMode::Scale);
        CHECK(rig.perf.padMode() == PadMode::Play);
        CHECK(rig.eng->router().padState().mode ==
              (rig.shell.inScene ? engine::notes::PadMode::Mute : engine::notes::PadMode::Play));
        f = rig.lamps();
        CHECK(f[Control::PadModeScale].mode == LampMode::Off);
        CHECK(f[Control::PadModeSlice].mode == LampMode::Off);

        // Holding MUTE while in Global Rack View + Scale allows Rack SOLO (perf.padMode() == Mute), then returns to
        // forced Play upon release after a pad solo gesture.
        rig.press(Control::PadModeMute);
        CHECK(rig.perf.padMode() == PadMode::Mute);
        rig.tap(Control::Pad2);
        CHECK(rig.perf.rackBus(1, 1).solo);
        rig.release(Control::PadModeMute);
        CHECK(rig.router.pads().mode() == PadMode::Scale);
        CHECK(rig.perf.padMode() == PadMode::Play);
        rig.perf.toggleRackSolo(1, 1);

        // Exit Global Rack View (focus a scene): Scale override lifts immediately on frame().
        rig.shell.focusSceneIdx = 0;
        REQUIRE_FALSE(isGlobalRackView(rig.shell));
        rig.router.frame(rig.now);
        runBlocks(*rig.eng, 1);
        CHECK(rig.perf.padMode() == PadMode::Scale);
        CHECK(rig.eng->router().padState().mode ==
              (rig.shell.inScene ? engine::notes::PadMode::Mute : engine::notes::PadMode::Scale));
        CHECK(rig.lamps()[Control::PadModeScale].mode == LampMode::On);

        // Re-enter Global Rack View: Play override re-engages immediately on frame().
        rig.shell.focusSceneIdx = -1;
        REQUIRE(isGlobalRackView(rig.shell));
        rig.router.frame(rig.now);
        runBlocks(*rig.eng, 1);
        CHECK(rig.perf.padMode() == PadMode::Play);
        CHECK(rig.eng->router().padState().mode ==
              (rig.shell.inScene ? engine::notes::PadMode::Mute : engine::notes::PadMode::Play));
        CHECK(rig.lamps()[Control::PadModeScale].mode == LampMode::Off);

        rig.tap(Control::PadModeScale);
        CHECK(rig.router.pads().mode() == PadMode::Play);
    }

    // Pressing pads in Mixer Global layer while pads_.mode() == Scale routes to Rack = pad (never track scale notes).
    rig.shell.inScene = false;
    rig.shell.globalMixer = true;
    rig.shell.matrixRackLayer = false;
    rig.shell.focusSceneIdx = -1;
    rig.tap(Control::PadModeScale);
    CHECK(rig.perf.padMode() == PadMode::Play);
    rig.press(Control::Pad3, 100);
    CHECK(rig.shell.selected == 2);
    CHECK(rig.shell.hits == std::vector<int>{2});
    rig.release(Control::Pad3);
}

TEST_CASE("B5 G7/G8: LampModel under kCapturePads suppresses SLICE/SCALE/MUTE LEDs and enforces pad precedence",
          "[surface][b5][g7][g8][capture]")
{
    EngineRig rig;
    // Scene 0: selected track 2 has 4 slices (pads 0..3; kGridCounts = {2, 4, 8, 16, 32, 64}).
    // Give tracks 0 and 7 content; leave tracks 3, 4, and 8 empty.
    rig.setTrackType(0, 0, 1.0); // THRU (has content, overlaps slice 0 on pad 0)
    rig.setTrackType(0, 2, 1.0); // THRU (selected track 2, overlaps slice 2 on pad 2)
    rig.setTrackType(0, 7, 1.0); // THRU (has content, no slice on pad 7)
    REQUIRE(domain::slice::setCount(rig.bus, 0, 2, 4));
    REQUIRE(domain::slice::setSliceColour(rig.bus, 0, 2, 0, 12));
    REQUIRE(domain::slice::setSliceColour(rig.bus, 0, 2, 2, 14));
    REQUIRE(domain::slice::setSliceColour(rig.bus, 0, 2, 3, 9));

    rig.shell.selected = 2;
    rig.shell.capture = kCapturePads;

    // 1. SLICE mode captured: SLICE/SCALE/MUTE mode LEDs are all Off.
    rig.tap(Control::PadModeSlice);
    auto f = rig.lamps();
    CHECK(f[Control::PadModeSlice].mode == LampMode::Off);
    CHECK(f[Control::PadModeScale].mode == LampMode::Off);
    CHECK(f[Control::PadModeMute].mode == LampMode::Off);

    // Precedence: selected track (On) > slice pad (Dim, slice colour) > populated track (Faint, track colour) > Off.
    CHECK(f[Control::Pad3].mode == LampMode::On); // pad 2 == selected track 2 (beats slice 2 + content)
    CHECK(f[Control::Pad3].rgb == ledColour(rig.perf.track(0, 2).colour));
    CHECK(f[Control::Pad1].mode == LampMode::Dim); // pad 0 has slice 0 + populated track 0 (slice wins)
    CHECK(f[Control::Pad1].rgb == ledColour(12));
    CHECK(f[Control::Pad4].mode == LampMode::Dim); // pad 3 has slice 3 + empty track 3
    CHECK(f[Control::Pad4].rgb == ledColour(9));
    CHECK(f[Control::Pad5].mode == LampMode::Off);   // pad 4 is empty, no slice
    CHECK(f[Control::Pad8].mode == LampMode::Faint); // pad 7 has populated track 7, no slice
    CHECK(f[Control::Pad8].rgb == ledColour(rig.perf.track(0, 7).colour));
    CHECK(f[Control::Pad9].mode == LampMode::Off); // pad 8 is empty, no slice

    // 2. SCALE mode captured: SCALE LED suppressed.
    rig.tap(Control::PadModeScale);
    f = rig.lamps();
    CHECK(f[Control::PadModeScale].mode == LampMode::Off);
    CHECK(f[Control::PadModeSlice].mode == LampMode::Off);
    CHECK(f[Control::PadModeMute].mode == LampMode::Off);

    // 3. MUTE mode captured: MUTE LED suppressed.
    rig.tap(Control::PadModeMute);
    f = rig.lamps();
    CHECK(f[Control::PadModeMute].mode == LampMode::Off);
    CHECK(f[Control::PadModeSlice].mode == LampMode::Off);
    CHECK(f[Control::PadModeScale].mode == LampMode::Off);

    // 4. Held MUTE captured: does NOT blink fast; stays Off.
    rig.tap(Control::PadModeMute); // back to Play
    rig.press(Control::PadModeMute);
    CHECK(rig.router.pads().muteHeld());
    f = rig.lamps();
    CHECK(f[Control::PadModeMute].mode == LampMode::Off);
    rig.release(Control::PadModeMute);

    // 5. Held TRACK while captured still lights TRACK white.
    rig.press(Control::PadModeTrack);
    f = rig.lamps();
    CHECK(f[Control::PadModeTrack].mode == LampMode::On);
    CHECK(f[Control::PadModeTrack].rgb == lampcolour::white);
    rig.release(Control::PadModeTrack);

    // 6. Focused scene (editScene != playing scene): captured pad lamps inspect editScene 3, not scene 0.
    // Set scene 3 track 2 slice count to 4 so pad 10 (track 10) has no slice (default is 16) and tests Faint.
    REQUIRE(domain::slice::setCount(rig.bus, 3, 2, 4));
    rig.setTrackType(3, 10, 1.0);
    rig.shell.focusSceneIdx = 3;
    f = rig.lamps();
    CHECK(f[Control::Pad11].mode == LampMode::Faint); // scene 3 track 10 populated
    CHECK(f[Control::Pad8].mode == LampMode::Off);    // scene 3 track 7 is empty (scene 0 track 7 does not leak)
}

TEST_CASE("B5 G10: TRACK short tap under hold mode does not latch; TRACK+pad silentSelect restores Play/Mute/Slice/"
          "Scale and guards MIDI tracks",
          "[surface][b5][g10][track]")
{
    EngineRig rig;
    rig.shell.focusSceneIdx = 0;
    rig.setTrackType(0, 5, 2.0); // MIDI track for SLICE safety guard
    REQUIRE(domain::slice::setCount(rig.bus, 0, 0, 8));

    auto setHoldMs = [&](double ms)
    {
        SurfaceOptions opts = rig.router.options();
        opts.modeHoldMs = ms;
        rig.router.setOptions(opts);
    };

    // A. Under holdMs == 1000 ms, short tap on TRACK never latches from any starting mode.
    setHoldMs(1000.0);
    for (const auto& start :
         {std::pair{Control::Count, PadMode::Play}, std::pair{Control::PadModeMute, PadMode::Mute},
          std::pair{Control::PadModeSlice, PadMode::Slice}, std::pair{Control::PadModeScale, PadMode::Scale}})
    {
        CAPTURE(static_cast<int>(start.second));
        rig.shell.selected = 0;
        rig.router.frame(rig.now);
        if (start.first != Control::Count)
        {
            rig.press(start.first);
            rig.now += 1000.0;
            rig.router.frame(rig.now);
            rig.release(start.first);
        }
        REQUIRE(rig.router.pads().mode() == start.second);

        rig.press(Control::PadModeTrack);
        rig.now += 200.0;
        rig.router.frame(rig.now);
        rig.release(Control::PadModeTrack);
        CHECK(rig.router.pads().mode() == start.second);
        CHECK_FALSE(rig.router.pads().modeHoldActive());

        // TRACK + pad executes silentSelect (0 pad notes) and restores exact previous mode on release.
        rig.press(Control::PadModeTrack);
        rig.now += 100.0;
        rig.tap(Control::Pad4);
        CHECK(rig.shell.selected == 3);
        CHECK(rig.playedPadTracks().empty());
        CHECK(rig.router.pads().mode() == start.second);
        rig.release(Control::PadModeTrack);
        CHECK(rig.router.pads().mode() == start.second);

        // Even if TRACK was held past holdMs so tick() latched Track, TRACK + pad still restores modeBeforeTrack_.
        rig.press(Control::PadModeTrack);
        rig.now += 1100.0;
        rig.router.frame(rig.now);
        CHECK(rig.router.pads().mode() == PadMode::Track);
        rig.tap(Control::Pad2);
        CHECK(rig.shell.selected == 1);
        CHECK(rig.playedPadTracks().empty());
        CHECK(rig.router.pads().mode() == start.second);
        rig.release(Control::PadModeTrack);
        CHECK(rig.router.pads().mode() == start.second);

        if (start.first != Control::Count)
        {
            rig.press(start.first);
            rig.now += 1000.0;
            rig.router.frame(rig.now);
            rig.release(start.first);
        }
        REQUIRE(rig.router.pads().mode() == PadMode::Play);
    }

    // B. Under holdMs == 0 ms, TRACK + pad silently selects and restores Play/Mute/Slice/Scale cleanly on release.
    setHoldMs(0.0);
    for (const auto& start :
         {std::pair{Control::Count, PadMode::Play}, std::pair{Control::PadModeMute, PadMode::Mute},
          std::pair{Control::PadModeSlice, PadMode::Slice}, std::pair{Control::PadModeScale, PadMode::Scale}})
    {
        CAPTURE(static_cast<int>(start.second));
        rig.shell.selected = 0;
        rig.router.frame(rig.now);
        if (start.first != Control::Count)
            rig.tap(start.first);
        REQUIRE(rig.router.pads().mode() == start.second);

        rig.press(Control::PadModeTrack);
        CHECK(rig.router.pads().trackHeld());
        CHECK(rig.router.pads().mode() == start.second); // pressing TRACK never switches mode before release
        rig.tap(Control::Pad3);
        CHECK(rig.shell.selected == 2);
        CHECK(rig.playedPadTracks().empty());
        CHECK(rig.router.pads().mode() == start.second);
        rig.release(Control::PadModeTrack);
        CHECK_FALSE(rig.router.pads().trackHeld());
        CHECK(rig.router.pads().mode() == start.second);

        if (start.first != Control::Count)
            rig.tap(start.first);
        REQUIRE(rig.router.pads().mode() == PadMode::Play);
    }

    // C. Starting in Slice on audio track 0, TRACK + Pad6 (MIDI track 5) drops Slice -> Play and never restores Slice.
    rig.shell.selected = 0;
    rig.router.frame(rig.now);
    rig.tap(Control::PadModeSlice);
    REQUIRE(rig.router.pads().mode() == PadMode::Slice);
    rig.press(Control::PadModeTrack);
    rig.tap(Control::Pad6);
    CHECK(rig.shell.selected == 5);
    CHECK(rig.router.pads().mode() == PadMode::Play);
    rig.release(Control::PadModeTrack);
    CHECK(rig.router.pads().mode() == PadMode::Play);

    // D. Switching to Mute via modeKey while TRACK is held updates modeBeforeTrack_ and clears heldSliceMask on
    // restore.
    rig.shell.selected = 0;
    rig.router.frame(rig.now);
    rig.tap(Control::PadModeSlice);
    rig.press(Control::Pad2); // populates heldSliceMask_
    CHECK(rig.router.pads().heldSliceMask() != 0);
    rig.press(Control::PadModeTrack);
    rig.tap(Control::PadModeMute);
    rig.tap(Control::Pad4);
    rig.release(Control::PadModeTrack);
    CHECK(rig.router.pads().mode() == PadMode::Mute);
    CHECK(rig.router.pads().heldSliceMask() == 0);
    rig.release(Control::Pad2);
    runBlocks(*rig.eng, 1); // drain Pad2 note fired before TRACK hold so section E measures only TRACK + Pad5
    rig.tap(Control::PadModeMute);

    // E. In Global Rack View (SceneView, focused == -1), TRACK + pad opens TrackView(pad, pad) silently & restores
    // mode.
    rig.shell.inScene = true;
    rig.shell.focusSceneIdx = -1;
    rig.tap(Control::PadModeScale);
    rig.press(Control::PadModeTrack);
    rig.tap(Control::Pad5);
    CHECK(rig.shell.openedTrackViews == std::vector<std::pair<int, int>>{{4, 4}});
    CHECK(rig.playedPadTracks().empty());
    rig.release(Control::PadModeTrack);
    CHECK(rig.router.pads().mode() == PadMode::Scale);
}

TEST_CASE("B5 G11/G13: LampModel paintScenePads and paintTrackPads suppress Flash on track mute, anySolo non-solo, and "
          "Rack Mute",
          "[surface][b5][g11][g13][lamps]")
{
    EngineRig rig;

    // 1. paintScenePads (Global Rack View).
    rig.shell.inScene = true;
    rig.shell.focusSceneIdx = -1;
    REQUIRE(isGlobalRackView(rig.shell));
    rig.perf.toggleRackMute(1, 1); // Rack 2 muted
    rig.perf.toggleRackMute(4, 4); // Rack 5 muted + later soloed

    LampFeed sceneFeed{};
    sceneFeed.playing = true;
    sceneFeed.sceneTriggeredMask = 0x001Fu; // trigger Racks 0..4

    auto f = rig.lamps(sceneFeed);
    CHECK(f[Control::Pad1].mode == LampMode::Flash); // Rack 0 audible
    CHECK(f[Control::Pad2].mode == LampMode::Off);   // Rack 1 muted (mutedPadLevel == 0): never Flash
    CHECK(f[Control::Pad3].mode == LampMode::Flash); // Rack 2 audible
    CHECK(f[Control::Pad5].mode == LampMode::Off);   // Rack 4 muted

    // With MUTE LED BRIGHTNESS == MEDIUM: muted Rack 1 stays steady Level (never Flash).
    auto opts = rig.router.options();
    opts.mutedPadLevel = mutedPadLevel(3);
    rig.router.setOptions(opts);
    f = rig.lamps(sceneFeed);
    CHECK(f[Control::Pad2].mode == LampMode::Level);
    CHECK(f[Control::Pad2].level == mutedPadLevel(3));

    // With MUTE LED BRIGHTNESS == FAINT: muted Rack 1 stays steady Faint (never Flash).
    opts.mutedPadLevel = mutedPadLevel(1);
    rig.router.setOptions(opts);
    f = rig.lamps(sceneFeed);
    CHECK(f[Control::Pad2].mode == LampMode::Faint);

    // Activate anyRackSolo on Rack 3 (solo) and Rack 4 (muted + solo).
    opts.mutedPadLevel = mutedPadLevel(3);
    rig.router.setOptions(opts);
    rig.perf.toggleRackSolo(3, 3);
    rig.perf.toggleRackSolo(4, 4);
    f = rig.lamps(sceneFeed);
    CHECK(f[Control::Pad4].mode == LampMode::Flash); // soloed + unmuted Rack 3 flashes, settles to Pulse
    CHECK(f[Control::Pad4].settle == LampMode::Pulse);
    CHECK(f[Control::Pad3].mode == LampMode::Faint); // non-solo Rack 2 under anyRackSolo: Faint, never Flash
    CHECK(f[Control::Pad2].mode == LampMode::Off);   // muted Rack 1 under anyRackSolo: Off, never Flash
    CHECK(f[Control::Pad5].mode == LampMode::Off);   // muted + soloed Rack 4: mute wins, never Flash

    // Clear rack mutes/solos before paintTrackPads assertions.
    rig.perf.toggleRackSolo(3, 3);
    rig.perf.toggleRackSolo(4, 4);
    rig.perf.toggleRackMute(1, 1);
    rig.perf.toggleRackMute(4, 4);
    opts.mutedPadLevel = 0;
    rig.router.setOptions(opts);

    // 2. paintTrackPads (SceneView focused on currentScene == 0).
    rig.shell.inScene = true;
    rig.shell.focusSceneIdx = 0;
    rig.shell.selected = 0;
    for (int t = 0; t < 5; ++t)
    {
        rig.setTrackType(0, t, 1.0); // THRU = hasContent
        rig.perf.setStepTrigger(0, 0, t, 2, true);
    }
    rig.perf.toggleMute(0, 1); // Track 1 muted
    rig.perf.toggleMute(0, 4); // Track 4 muted + soloed
    rig.perf.toggleSolo(0, 2); // Track 2 soloed -> anySolo == true
    rig.perf.toggleSolo(0, 4);

    LampFeed trackFeed{};
    trackFeed.playing = true;
    trackFeed.playStep = 2;
    trackFeed.stepSinceMs = rig.now;
    f = rig.lamps(trackFeed);
    CHECK(f[Control::Pad1].mode == LampMode::Faint); // Track 0 non-solo under anySolo: never Flash
    CHECK(f[Control::Pad2].mode == LampMode::Off);   // Track 1 muted: never Flash
    CHECK(f[Control::Pad3].mode == LampMode::Flash); // Track 2 soloed + unmuted: flashes
    CHECK(f[Control::Pad3].settle == LampMode::Pulse);
    CHECK(f[Control::Pad4].mode == LampMode::Faint); // Track 3 non-solo under anySolo: never Flash
    CHECK(f[Control::Pad5].mode == LampMode::Off);   // Track 4 muted + soloed: never Flash

    // Clear track solos and verify Rack Mute on targetScene suppresses Flash even for audible tracks.
    rig.perf.toggleSolo(0, 2);
    rig.perf.toggleSolo(0, 4);
    rig.perf.toggleMute(0, 4);
    rig.perf.toggleRackMute(0, 0);
    f = rig.lamps(trackFeed);
    CHECK(f[Control::Pad1].mode == LampMode::On);  // selected Track 0: On, NOT Flash
    CHECK(f[Control::Pad2].mode == LampMode::Off); // muted Track 1: Off, NOT Flash
    CHECK(f[Control::Pad3].mode == LampMode::Dim); // unmuted Track 2 under Rack Mute: Dim, NOT Flash

    // Clear Rack 0 mute, solo another Rack (Rack 5) -> rackSilenced(0) is true, Flash still suppressed.
    rig.perf.toggleRackMute(0, 0);
    rig.perf.toggleRackSolo(5, 5);
    f = rig.lamps(trackFeed);
    CHECK(f[Control::Pad1].mode == LampMode::On);  // NOT Flash
    CHECK(f[Control::Pad3].mode == LampMode::Dim); // NOT Flash
    rig.perf.toggleRackSolo(5, 5);

    // 3. Standard non-SceneView track/slice branch also suppresses Flash under Rack Mute and track mute.
    rig.shell.inScene = false;
    rig.shell.focusSceneIdx = 0;
    f = rig.lamps(trackFeed);
    CHECK(f[Control::Pad1].mode == LampMode::Flash); // baseline: audible Track 0 flashes
    CHECK(f[Control::Pad2].mode == LampMode::Off);   // muted Track 1 does not flash
    rig.perf.toggleRackMute(0, 0);
    f = rig.lamps(trackFeed);
    CHECK(f[Control::Pad1].mode == LampMode::On);  // Rack Mute suppresses Flash
    CHECK(f[Control::Pad3].mode == LampMode::Dim); // Rack Mute suppresses Flash

    // SLICE mode under Rack Mute also suppresses Flash.
    REQUIRE(domain::slice::setCount(rig.bus, 0, 0, 4));
    rig.tap(Control::PadModeSlice);
    f = rig.lamps(trackFeed);
    CHECK(f[Control::Pad1].mode == LampMode::On); // NOT Flash
    CHECK(f[Control::Pad2].mode == LampMode::Dim);
    rig.perf.toggleRackMute(0, 0);
}

TEST_CASE("B5 G5/G14: LampModel reflects stepHeld/stepHeldMask and playStep updates with 0-frame lag",
          "[surface][b5][g5][g14][lamps]")
{
    EngineRig rig;
    rig.shell.selected = 0;
    rig.setTrackType(0, 0, 1.0); // THRU = hasContent

    // Holding Step3 and Step7 updates heldMask/heldStep and step lamps immediately without a frame() tick.
    rig.press(Control::Step3);
    rig.now += 20.0;
    rig.press(Control::Step7);
    CHECK(rig.router.steps().heldMask() == static_cast<std::uint16_t>((1u << 2) | (1u << 6)));
    CHECK(rig.router.steps().heldStep() == 7);
    auto f = rig.lamps();
    CHECK(f[Control::Step3].mode == LampMode::On);
    CHECK(f[Control::Step7].mode == LampMode::On);

    // Release Step7: heldMask/heldStep update immediately.
    rig.now += 20.0;
    rig.release(Control::Step7);
    CHECK(rig.router.steps().heldMask() == static_cast<std::uint16_t>(1u << 2));
    CHECK(rig.router.steps().heldStep() == 3);

    // Changing LampFeed::playStep moves the white playhead lamp immediately (0-frame lag) and flashes track pad.
    rig.perf.setStepTrigger(0, 0, 0, 4, true);
    LampFeed lf{};
    lf.playing = true;
    lf.playStep = 0;
    lf.stepSinceMs = rig.now;
    f = rig.lamps(lf);
    CHECK(f[Control::Step1].rgb == lampcolour::white);
    CHECK(f[Control::Pad1].mode != LampMode::Flash);

    lf.playStep = 4;
    lf.stepSinceMs = rig.now;
    f = rig.lamps(lf);
    CHECK(f[Control::Step5].rgb == lampcolour::white);
    CHECK(f[Control::Step1].mode == LampMode::Off);
    CHECK(resolve(f[Control::Step1], rig.now, LampBrightness::Normal).level == 0);
    CHECK(f[Control::Pad1].mode == LampMode::Flash);
}
