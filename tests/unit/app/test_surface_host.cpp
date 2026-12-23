// The physical UI in the application: GuiHost::control → app::SurfaceHost → surface::InputRouter, with the real GUI
// shell and its screens. The chords open the real screens (with their breadcrumb parent), the capture masks hand the
// screens their keys, and the status row follows REC and the MUTE key.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"

#include "edit/CommandBus.h"
#include "engine/EngineEvent.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/sequence/SequenceView.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <limits>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct Rig
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    double now = 1000.0;
    void ev(Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10;
    }
    void tap(Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    }
    void shiftTap(Control c)
    {
        ev(Kind::Press, Control::Shift);
        tap(c);
        ev(Kind::Release, Control::Shift, 0);
    }
    std::string_view screen() { return gui.shell().current().id; }
    bool frame() { return gui.surface().frame(now, nullptr); }
};
} // namespace

TEST_CASE("surface in the app: chords open the screens, BACK returns to their parent")
{
    Rig r;
    r.frame();
    CHECK(r.screen() == "home");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "home");
    r.shiftTap(Control::Scene);
    CHECK(r.screen() == "home");
    r.shiftTap(Control::PadModeTrack);
    CHECK(r.screen() == "sampling.live");
    r.tap(Control::Back);
    CHECK(r.screen() == "track.menu");
    r.tap(Control::Home);
    r.tap(Control::PadModeScale);
    r.shiftTap(Control::PadModeScale);
    CHECK(r.screen() == "track.playback.setScale");
    r.tap(Control::Back);
    CHECK(r.screen() == "track.playback");
}

TEST_CASE("surface in the app: pads select silently, HOLD SCENE/TRACK navigate SceneView -> TrackView, and REC/MUTE "
          "reach status row")
{
    Rig r;
    // On SceneView (home), plain Pad4 silently selects Track 4 without changing focusedScene or leaving home.
    r.tap(Control::Pad4);
    CHECK(r.gui.shell().state().selectedTrack == 4);
    CHECK(r.gui.shell().state().focusedScene == -1);
    CHECK(r.screen() == "home");
    // HOLD SCENE + Pad4 focuses Scene 4; HOLD TRACK + Pad4 opens TrackView (R04 > T04).
    r.ev(Kind::Press, Control::Scene);
    r.tap(Control::Pad4);
    r.ev(Kind::Release, Control::Scene, 0);
    CHECK(r.gui.shell().state().focusedScene == 3);
    CHECK(r.screen() == "home");
    r.ev(Kind::Press, Control::PadModeTrack);
    r.tap(Control::Pad4);
    r.ev(Kind::Release, Control::PadModeTrack, 0);
    CHECK(r.screen() == "track.menu");
    CHECK(r.gui.shell().state().selectedTrack == 4);
    r.tap(Control::Pad6); // Inside TrackView, pads select & play normally.
    CHECK(r.gui.shell().state().selectedTrack == 6);
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2);
    CHECK(r.bus.project().scenes[3].tracks[1].mute);
    CHECK_FALSE(r.bus.project().scenes[0].tracks[1].mute);
    CHECK(r.frame()); // input since the last frame: GuiHost draws
    CHECK_FALSE(r.frame());
    CHECK(r.gui.shell().state().padMuteView == gui::UiState::PadMuteView::Mute);
    r.tap(Control::Rec);
    r.frame();
    CHECK(r.gui.shell().state().recArmed);
}

TEST_CASE("surface in the app: UTILITY's MUTE LED BRIGHTNESS lights a muted pad at its level")
{
    Rig r;
    r.tap(Control::PadModeMute);
    r.tap(Control::Pad2); // mute track 2
    r.frame();
    const auto pad2 = [&r]
    {
        surface::LampFrame f;
        r.gui.surface().router().lamps(f, {}, r.now);
        return f[Control::Pad2];
    };
    CHECK(r.gui.surface().router().options().mutedPadLevel == 0); // OFF by default: the muted pad is dark
    CHECK(pad2().mode == surface::LampMode::Off);
    auto& values = r.gui.shell().values();
    REQUIRE(values.spec("lamps.mutedBrightness") != nullptr);
    values.set("lamps.mutedBrightness", 0, 3); // MEDIUM
    r.now += 1000;                             // the settings are read every 250 ms
    r.frame();
    CHECK(r.gui.surface().router().options().mutedPadLevel == surface::mutedPadLevel(3));
    CHECK(pad2().mode == surface::LampMode::Level);
    CHECK(pad2().level == surface::mutedPadLevel(3));
    values.set("lamps.mutedBrightness", 0, 0);
    r.now += 1000;
    r.frame();
    CHECK(pad2().mode == surface::LampMode::Off);
}

TEST_CASE("surface in the app: SEQUENCE takes the step keys; HOME's step keys enter triggers")
{
    Rig r;
    r.tap(Control::Step3); // HOME: step entry on the selected track 1
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
    r.gui.shell().open("track.sequence");
    CHECK(r.screen() == "track.sequence");
    r.tap(Control::Step3); // the screen's step editor, not the surface's
    CHECK(r.bus.project().scenes[0].patterns[0].cells[0][2].trig == model::Trig::Full);
}

TEST_CASE("surface in the app: multi-step hold writes P-locks to every held step for lockable knobs only, and "
          "SequenceScreen tracks independent step presses",
          "[app][steps]")
{
    Rig r;
    r.frame();
    // Set triggers on steps 1, 5, 9 on HOME.
    r.tap(Control::Step1);
    r.tap(Control::Step5);
    r.tap(Control::Step9);
    const auto scope = r.gui.shell().state().trackScope();
    auto& values = r.gui.shell().values();
    const float baseVol = values.get("track.volume", scope);

    // Hold steps 1, 5, 9 simultaneously and turn Knob1 (track.volume, lockable).
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step5);
    r.ev(Kind::Press, Control::Step9);
    CHECK(r.gui.shell().state().stepHeldMask == ((1u << 0) | (1u << 4) | (1u << 8)));
    CHECK(r.gui.shell().knobLockable(0));
    r.ev(Kind::Turn, Control::Knob1, 2);
    for (const int step : {1, 5, 9})
    {
        float locked = 0.0f;
        REQUIRE(values.lockOf("track.volume", scope, step, locked));
        CHECK(locked > baseVol);
    }
    float unlocked = 0.0f;
    CHECK_FALSE(values.lockOf("track.volume", scope, 2, unlocked));
    r.ev(Kind::Release, Control::Step9, 0);
    r.ev(Kind::Release, Control::Step5, 0);
    r.ev(Kind::Release, Control::Step1, 0);
    CHECK(r.gui.shell().state().stepHeldMask == 0);
    for (const int stepIdx : {0, 4, 8})
        CHECK(r.bus.project().scenes[0].patterns[0].cells[0][static_cast<std::size_t>(stepIdx)].trig ==
              model::Trig::Full);

    // Open arranger where Knob5 (project.headphoneVolume) is non-lockable: writes zero P-locks.
    r.gui.shell().open("arranger");
    r.frame();
    REQUIRE_FALSE(r.gui.shell().knobLockable(4));
    const float baseHp = values.get("project.headphoneVolume", scope);
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step5);
    r.ev(Kind::Turn, Control::Knob5, 3);
    r.ev(Kind::Release, Control::Step5, 0);
    r.ev(Kind::Release, Control::Step1, 0);
    for (const int step : {1, 5})
    {
        float hpLock = 0.0f;
        CHECK_FALSE(values.lockOf("project.headphoneVolume", scope, step, hpLock));
    }
    CHECK(values.get("project.headphoneVolume", scope) == Catch::Approx(baseHp));

    // SequenceScreen: swept/overlapping step presses track independently via pressMask_ without losing earlier steps.
    r.gui.shell().open("track.sequence");
    r.frame();
    REQUIRE(r.screen() == "track.sequence");
    r.ev(Kind::Press, Control::Step1);
    r.ev(Kind::Press, Control::Step5);
    r.ev(Kind::Release, Control::Step1, 0);
    r.ev(Kind::Release, Control::Step5, 0);
    const float baseOff = values.get("seq.offset", scope);
    r.ev(Kind::Turn, Control::Knob1, 1);
    for (const int step : {1, 5})
    {
        float off = 0.0f;
        REQUIRE(values.lockOf("seq.offset", scope, step, off));
        CHECK(off != Catch::Approx(baseOff));
    }
    float step2Off = 0.0f;
    CHECK_FALSE(values.lockOf("seq.offset", scope, 2, step2Off));
}

TEST_CASE(
    "TWL-03 E2E Wire-to-Glass: ContextBar SCOPE, SceneView->TrackView, Mixer v2, TRACK silent select, Rack/FX/LaunchQ",
    "[app][twl03]")
{
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    app::GuiHost gui(bus, &engine, "");
    double now = 1000.0;

    const auto ev = [&](Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10.0;
    };
    const auto tap = [&](Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    };
    const auto touchRect = [&](const gui::RectF& r)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround((r.x + r.w / 2) / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround((r.y + r.h / 2) / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        gui.control(e, now);
        e.value = gui::touch::kUp;
        gui.control(e, now);
        now += 10.0;
    };
    const auto drainAudio = [&](int blocks = 2)
    {
        std::vector<std::vector<float>> outs(2, std::vector<float>(engine::kBlockFrames));
        std::array<float*, 2> ptrs{outs[0].data(), outs[1].data()};
        hal::AudioIO io;
        io.outputs = ptrs;
        io.frames = engine::kBlockFrames;
        for (int i = 0; i < blocks; ++i)
            engine.process(io);
    };
    const auto frame = [&]
    {
        gui::DrawList dl;
        const auto f = engine.feed();
        gui.surface().frame(now, &f);
        gui.shell().frame(dl, now);
        now += 20.0;
    };

    frame();
    REQUIRE(gui.shell().current().id == "home");
    REQUIRE(gui.shell().state().focusedScene == -1);

    // 1. PR-HF4: ContextBar [BUSES] opens device.matrix, [XY FX] opens xyfx screen, and
    //    pattern.cycleScope cycles GLB (0) -> SCN (1) -> TRK (2) -> GLB (0).
    touchRect(gui::layout::xyFxReserved);
    CHECK(gui.shell().current().id == "xyfx");
    touchRect(gui::layout::busesBtn);
    CHECK(gui.shell().current().id == "device.matrix");
    tap(Control::Back);
    REQUIRE(gui.shell().current().id == "xyfx");
    tap(Control::Back);
    REQUIRE(gui.shell().current().id == "home");

    REQUIRE(gui.router().command({"pattern.cycleScope"}));
    CHECK(gui.shell().state().patternScope == 1);
    CHECK(bus.project().settings.patternScope == model::PatternScope::Scene);
    REQUIRE(gui.router().command({"pattern.cycleScope"}));
    CHECK(gui.shell().state().patternScope == 2);
    CHECK(bus.project().settings.patternScope == model::PatternScope::Track);
    REQUIRE(gui.router().command({"pattern.cycleScope"}));
    CHECK(gui.shell().state().patternScope == 0);
    CHECK(bus.project().settings.patternScope == model::PatternScope::Global);

    // On SceneView State 0 -> Hold PATTERN + STEP switches Global (all scenes/tracks).
    ev(Kind::Press, Control::Pattern);
    tap(Control::Step2); // Pattern 1 globally
    ev(Kind::Release, Control::Pattern, 0);
    drainAudio(2);
    CHECK(engine.engine().switcher().activePatternFor(0, 0) == 1);
    CHECK(engine.engine().switcher().activePatternFor(1, 0) == 1);

    // On SceneView State 1 (focusedScene = 0 via HOLD SCENE + Pad1) -> Hold PATTERN + STEP switches Scene 0 only.
    ev(Kind::Press, Control::Scene);
    tap(Control::Pad1);
    ev(Kind::Release, Control::Scene, 0);

    REQUIRE(gui.shell().state().focusedScene == 0);
    ev(Kind::Press, Control::Pattern);
    tap(Control::Step4); // Pattern 3 for all 16 tracks of scene 0
    ev(Kind::Release, Control::Pattern, 0);
    drainAudio(2);
    for (int t = 0; t < base::kTracks; ++t)
        CHECK(engine.engine().switcher().activePatternFor(0, t) == 3);
    CHECK(engine.engine().switcher().activePatternFor(1, 0) == 1);

    // In TrackView (selectedTrack = 1 via HOLD TRACK + Pad1) -> Hold PATTERN + STEP switches Track (0, 0) only.
    ev(Kind::Press, Control::PadModeTrack);
    tap(Control::Pad1);
    ev(Kind::Release, Control::PadModeTrack, 0);
    REQUIRE(gui.shell().current().id == "track.menu");
    ev(Kind::Press, Control::Pattern);
    tap(Control::Step6); // Pattern 5 for (0, 0) only
    ev(Kind::Release, Control::Pattern, 0);
    drainAudio(2);
    CHECK(engine.engine().switcher().activePatternFor(0, 0) == 5);
    CHECK(engine.engine().switcher().activePatternFor(0, 1) == 3);
    tap(Control::Back);
    tap(Control::Back);
    REQUIRE(gui.shell().current().id == "home");
    REQUIRE(gui.shell().state().focusedScene == -1);

    // 2. SceneView v2 Pad UX: plain PAD silent focus, SHIFT+PAD audition, HOLD SCENE+PAD focus, HOLD TRACK+PAD ->
    // TrackView.
    drainAudio(1);
    tap(Control::Pad3);
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().selectedTrack == 3);
    CHECK(gui.shell().state().focusedScene == -1);
    drainAudio(1);
    for (const auto& n : engine.engine().router().blockEvents())
        CHECK(n.kind != engine::notes::NoteKind::On);

    // SHIFT + PAD6 auditions Track 6 in SceneView without leaving home.
    ev(Kind::Press, Control::Shift);
    drainAudio(1);
    tap(Control::Pad6);
    ev(Kind::Release, Control::Shift, 0);
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().selectedTrack == 6);
    drainAudio(1);
    {
        bool sawPad6 = false;
        for (const auto& n : engine.engine().router().blockEvents())
            if (n.kind == engine::notes::NoteKind::On && n.track == 5)
                sawPad6 = true;
        CHECK(sawPad6);
    }

    // HOLD SCENE + PAD3 focuses Scene 3 silently; HOLD TRACK + PAD5 opens TrackView (R03 > T05) silently.
    ev(Kind::Press, Control::Scene);
    tap(Control::Pad3);
    ev(Kind::Release, Control::Scene, 0);
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().focusedScene == 2);
    drainAudio(1);
    for (const auto& n : engine.engine().router().blockEvents())
        CHECK(n.kind != engine::notes::NoteKind::On);

    ev(Kind::Press, Control::PadModeTrack);
    tap(Control::Pad5);
    ev(Kind::Release, Control::PadModeTrack, 0);
    CHECK(gui.shell().current().id == "track.menu");
    CHECK(gui.shell().state().selectedTrack == 5);
    drainAudio(1);
    for (const auto& n : engine.engine().router().blockEvents())
        CHECK(n.kind != engine::notes::NoteKind::On);

    // Inside TrackView, pads play audio normally.
    tap(Control::Pad7);
    CHECK(gui.shell().state().selectedTrack == 7);
    drainAudio(1);
    bool sawPad7 = false;
    for (const auto& n : engine.engine().router().blockEvents())
        if (n.kind == engine::notes::NoteKind::On && n.track == 6)
            sawPad7 = true;
    CHECK(sawPad7);

    // BACK returns to SceneView State 1 (focusedScene preserved = 2), second BACK returns to State 0 (-1).
    tap(Control::Back);
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().focusedScene == 2);
    tap(Control::Back);
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().focusedScene == -1);

    // PadMode::Mute in SceneView mutes without navigating to TrackView (active scene is Scene 3 via HOLD SCENE + Pad3).
    ev(Kind::Press, Control::Scene);
    tap(Control::Pad3);
    ev(Kind::Release, Control::Scene, 0);
    tap(Control::PadModeMute);
    tap(Control::Pad4);
    CHECK(gui.shell().current().id == "home");
    CHECK(bus.project().scenes[2].tracks[3].mute);
    CHECK_FALSE(bus.project().scenes[0].tracks[3].mute);
    tap(Control::PadModeMute);

    // 3. HOME opens Mixer v2 (Layer 1 Racks) and toggles Layer 1 <-> Layer 2 (Tracks); Hold SCENE+PAD stays in Mixer.
    tap(Control::Home);
    CHECK(gui.shell().current().id == "mixer");
    CHECK(gui.shell().state().mixerLayer == 0);
    tap(Control::Home);
    CHECK(gui.shell().current().id == "mixer");
    CHECK(gui.shell().state().mixerLayer == 1);
    ev(Kind::Press, Control::Scene);
    tap(Control::Pad2);
    ev(Kind::Release, Control::Scene, 0);
    CHECK(gui.shell().current().id == "mixer");
    CHECK(gui.shell().state().focusedScene == 1);

    // 4. Hold TRACK + PAD 10 = Silent Track Select (0 audio triggers on engine).
    drainAudio(1);
    ev(Kind::Press, Control::PadModeTrack);
    tap(Control::Pad10);
    ev(Kind::Release, Control::PadModeTrack, 0);
    CHECK(gui.shell().state().selectedTrack == 10);
    drainAudio(1);
    for (const auto& n : engine.engine().router().blockEvents())
        CHECK(n.kind != engine::notes::NoteKind::On);

    // 5. Domain/App commands: rack.toggleMute, rack.toggleSolo, rack.setVolume (global Rack 1), fx.toggleBypass,
    // scene.launchQuantize.
    REQUIRE(gui.router().command({"rack.toggleMute", 1}));
    CHECK(bus.project().scenes[1].bus.mute);
    CHECK_FALSE(bus.project().scenes[0].bus.mute);
    REQUIRE(gui.router().command({"rack.toggleSolo", 1}));
    CHECK(bus.project().scenes[1].bus.solo);
    CHECK_FALSE(bus.project().scenes[0].bus.solo);
    REQUIRE(gui.router().command({"rack.setVolume", 1, 88}));
    CHECK(bus.project().scenes[1].bus.volume == 88);
    CHECK(bus.project().scenes[0].bus.volume == 100);
    REQUIRE(gui.router().command({"fx.toggleBypass", 0, 0, 2}));
    CHECK(bus.project().scenes[0].tracks[2].insertFx[0].bypass);
    REQUIRE(gui.router().command({"scene.launchQuantize", 2}));
    CHECK(bus.project().settings.patternQuantize == model::QuantizeUnit::Beat);
    CHECK(gui.shell().state().sceneLaunchQuantize == 2);
}

// PR-SSOT-LOOP-1 (single owner): HOME on the Mixer delegates the layer flip to the mixer.toggleLayer command —
// FrameArea's handler owns the mixerLayer write; SurfaceHost's direct write runs only as the fallback when no
// handler takes the command.
TEST_CASE("PR-SSOT-LOOP-1: HOME on the Mixer delegates mixerLayer to the mixer.toggleLayer command (single owner)",
          "[app][surface][ssot-loop-1]")
{
    Rig r;
    r.tap(Control::Home); // HOME from home opens the Mixer (Layer 1)
    REQUIRE(r.screen() == "mixer");
    REQUIRE(r.gui.shell().state().mixerLayer == 0);

    // A handler that takes the command owns the write: its own decision is what stays — the fallback's 0/1 write
    // must never run behind the handler's back.
    int took = 0;
    r.gui.router().addCommand("mixer.toggleLayer",
                              [&r, &took](const gui::UiCommand& c)
                              {
                                  ++took;
                                  r.gui.shell().state().mixerLayer =
                                      c.a != 0 ? 7 : 0; // the owner's own decision (a sentinel, not 0/1)
                                  return true;
                              });
    r.tap(Control::Home);
    CHECK(r.screen() == "mixer");
    CHECK(took == 1); // the delegation: one mixer.toggleLayer, carrying the computed next layer 1
    CHECK(r.gui.shell().state().mixerLayer == 7); // the handler's write won; the fallback write never ran

    // No handler taking the command: SurfaceHost's own fallback settles the layer (7 != 0 -> next 0).
    r.gui.router().addCommand("mixer.toggleLayer", [](const gui::UiCommand&) { return false; });
    r.tap(Control::Home);
    CHECK(r.gui.shell().state().mixerLayer == 0); // the fallback write, not a handler's
}

TEST_CASE("TWL-03 Bug 1: non-zero scene focus via Pad->Pad, Hold SCENE+Pad->Pad, and tile tap drives TrackView, "
          "st.scene (stopped), and track/rack commands",
          "[app][twl03][bug1]")
{
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    {
        auto proj = std::make_unique<model::Project>();
        proj->scenes[4].patterns[0].length = 12;
        proj->scenes[4].patterns[0].cells[2][0].trig = model::Trig::Full;
        proj->scenes[6].patterns[0].length = 20;
        proj->scenes[6].patterns[0].cells[4][1].trig = model::Trig::Full;
        proj->scenes[8].patterns[0].length = 24;
        proj->scenes[8].patterns[0].cells[1][2].trig = model::Trig::Full;
        bus.replaceProject(std::move(proj));
    }
    app::GuiHost gui(bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas");
    platform::shared::MemorySurface surface({1280, 768});
    double now = 1000.0;

    const auto ev = [&](Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10.0;
    };
    const auto tap = [&](Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    };
    const auto touchRect = [&](const gui::RectF& r)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround((r.x + r.w / 2) / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround((r.y + r.h / 2) / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        gui.control(e, now);
        e.value = gui::touch::kUp;
        gui.control(e, now);
        now += 10.0;
    };
    const auto drainAudio = [&](int blocks = 1)
    {
        std::vector<std::vector<float>> outs(2, std::vector<float>(engine::kBlockFrames));
        std::array<float*, 2> ptrs{outs[0].data(), outs[1].data()};
        hal::AudioIO io;
        io.outputs = ptrs;
        io.frames = engine::kBlockFrames;
        for (int i = 0; i < blocks; ++i)
            engine.process(io);
    };
    const auto frame = [&]
    {
        drainAudio(1);
        gui.frame(surface, now);
        now += 20.0;
    };

    frame();
    REQUIRE(gui.shell().current().id == "home");
    REQUIRE(gui.shell().state().focusedScene == -1);
    REQUIRE(gui.shell().state().scene == 1);

    // 1. Hold SCENE + Pad5 -> silent Pad3 -> Hold TRACK + Pad3: focuses Scene 5 (idx 4), opens TrackView (R05 > T03).
    ev(Kind::Press, Control::Scene);
    tap(Control::Pad5);
    ev(Kind::Release, Control::Scene, 0);
    frame();
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().focusedScene == 4);
    CHECK(gui.shell().state().scene == 5);
    CHECK(bus.project().settings.currentScene == 4);

    tap(Control::Pad3);
    frame();
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().selectedTrack == 3);

    ev(Kind::Press, Control::PadModeTrack);
    tap(Control::Pad3);
    ev(Kind::Release, Control::PadModeTrack, 0);
    frame();
    CHECK(gui.shell().current().id == "track.menu");
    CHECK(gui.shell().state().focusedScene == 4);
    CHECK(gui.shell().state().selectedTrack == 3);
    CHECK(gui.shell().state().trackScope() == ((4 << 4) | 2));
    {
        const auto* seq = static_cast<const gui::screens::SequenceView*>(gui.router().view("sequence"));
        REQUIRE(seq != nullptr);
        CHECK(seq->length == 12);
        CHECK(seq->cells[0].kind == gui::StepKind::Full);
        CHECK(seq->cells[1].kind == gui::StepKind::Empty);
    }
    REQUIRE(gui.router().command({"track.toggleMute", 2}));
    REQUIRE(gui.router().command({"rack.toggleMute", 4}));
    REQUIRE(gui.router().command({"rack.setVolume", 4, 77}));
    CHECK(bus.project().scenes[4].tracks[2].mute);
    CHECK(bus.project().scenes[4].bus.mute);
    CHECK(bus.project().scenes[4].bus.volume == 77);
    CHECK_FALSE(bus.project().scenes[0].tracks[2].mute);
    CHECK_FALSE(bus.project().scenes[0].bus.mute);
    CHECK(bus.project().scenes[0].bus.volume == 100);

    tap(Control::Back);
    tap(Control::Back);
    frame();
    REQUIRE(gui.shell().current().id == "home");
    REQUIRE(gui.shell().state().focusedScene == -1);

    // 2. Hold SCENE + Pad7 -> Pad5: focuses Scene 7 (idx 6), opens TrackView (R07 > T05), updates Shared::scene() &
    // commands.
    ev(Kind::Press, Control::Scene);
    tap(Control::Pad7);
    tap(Control::Pad5);
    ev(Kind::Release, Control::Scene, 0);
    frame();
    CHECK(gui.shell().current().id == "track.menu");
    CHECK(gui.shell().state().focusedScene == 6);
    CHECK(gui.shell().state().selectedTrack == 5);
    CHECK(gui.shell().state().scene == 7);
    CHECK(gui.shell().state().trackScope() == ((6 << 4) | 4));
    {
        const auto* seq = static_cast<const gui::screens::SequenceView*>(gui.router().view("sequence"));
        REQUIRE(seq != nullptr);
        CHECK(seq->length == 20);
        CHECK(seq->cells[1].kind == gui::StepKind::Full);
        CHECK(seq->cells[0].kind == gui::StepKind::Empty);
    }
    REQUIRE(gui.router().command({"track.toggleSolo", 4}));
    REQUIRE(gui.router().command({"rack.toggleSolo", 6}));
    CHECK(bus.project().scenes[6].tracks[4].solo);
    CHECK(bus.project().scenes[6].bus.solo);
    CHECK_FALSE(bus.project().scenes[0].tracks[4].solo);
    CHECK_FALSE(bus.project().scenes[0].bus.solo);

    tap(Control::Back);
    tap(Control::Back);
    frame();
    REQUIRE(gui.shell().current().id == "home");
    REQUIRE(gui.shell().state().focusedScene == -1);

    // 3. PR-D2 D-04 Dual 4x4: Tap Rack 9 tile (left 4x4) + tap Track 2 tile (right 4x4, select) + second tap (open):
    //    updates focusedScene, st.scene, and TrackView Shared::scene().
    const gui::RectF d2Rack9{28.0f, 292.0f, 124.0f, 112.0f};
    const gui::RectF d2Track2{756.0f, 532.0f, 160.0f, 112.0f};
    touchRect(d2Rack9);
    frame();
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().focusedScene == 8);
    CHECK(gui.shell().state().scene == 9);

    touchRect(d2Track2);
    frame();
    CHECK(gui.shell().current().id == "home");
    CHECK(gui.shell().state().selectedTrack == 2);

    touchRect(d2Track2);
    frame();
    CHECK(gui.shell().current().id == "track.menu");
    CHECK(gui.shell().state().focusedScene == 8);
    CHECK(gui.shell().state().selectedTrack == 2);
    CHECK(gui.shell().state().trackScope() == ((8 << 4) | 1));
    {
        const auto* seq = static_cast<const gui::screens::SequenceView*>(gui.router().view("sequence"));
        REQUIRE(seq != nullptr);
        CHECK(seq->length == 24);
        CHECK(seq->cells[2].kind == gui::StepKind::Full);
    }
    REQUIRE(gui.router().command({"track.toggleMute", 1}));
    CHECK(bus.project().scenes[8].tracks[1].mute);
    CHECK_FALSE(bus.project().scenes[0].tracks[1].mute);
}

TEST_CASE("TWL-03 Bug 1: focusing Scene 3 while playing shows Scene 3 tracks/patterns/devices without interrupting "
          "audio or changing playing st.scene",
          "[app][twl03][bug1][playing]")
{
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    {
        auto proj = std::make_unique<model::Project>();
        proj->settings.patternScope = model::PatternScope::Track;
        proj->settings.patternQuantize = model::QuantizeUnit::Off;
        proj->scenes[2].name = "FOCUS_S3";
        proj->scenes[2].tracks[0].type = model::TrackType::Plugin;
        proj->scenes[2].tracks[0].name = "S3_SYNTH";
        proj->scenes[2].tracks[0].plugin.id = "org.test.synth";
        proj->scenes[2].tracks[0].plugin.bypass = false;
        proj->scenes[2].tracks[0].insertFx[0].type = model::EffectType::Reverb;
        proj->scenes[2].tracks[0].insertFx[0].bypass = false;
        proj->scenes[2].trackPatterns[0] = 3; // P04
        proj->scenes[2].patterns[3].length = 12;
        proj->scenes[2].patterns[3].cells[0][1].trig = model::Trig::Full;
        proj->sendFx.type = model::EffectType::SendDelay;
        proj->sendFx.bypass = false;
        proj->scenes[2].bus.deviceChain[0].type = model::EffectType::Compressor;
        proj->scenes[2].bus.deviceChain[0].bypass = false;
        bus.replaceProject(std::move(proj));
    }
    app::GuiHost gui(bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas");
    platform::shared::MemorySurface surface({1280, 768});
    double now = 1000.0;

    const auto ev = [&](Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10.0;
    };
    const auto tap = [&](Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    };
    const auto drainAudio = [&](int blocks = 2)
    {
        std::vector<std::vector<float>> outs(2, std::vector<float>(engine::kBlockFrames));
        std::array<float*, 2> ptrs{outs[0].data(), outs[1].data()};
        hal::AudioIO io;
        io.outputs = ptrs;
        io.frames = engine::kBlockFrames;
        for (int i = 0; i < blocks; ++i)
            engine.process(io);
    };
    const auto frame = [&]
    {
        gui.frame(surface, now);
        now += 20.0;
    };

    // Start transport playing on Scene 1 (index 0).
    frame();
    tap(Control::Play);
    drainAudio(3);
    frame();
    REQUIRE(engine.feed().playing);
    REQUIRE(engine.feed().scene == 0);
    REQUIRE(gui.shell().state().playing);
    REQUIRE(gui.shell().state().scene == 1);
    REQUIRE(gui.shell().state().activeDeviceCount ==
            2); // project-global sendFx + always-running Rack 2 deviceChain on Scene 1

    // Focus Scene 3 (index 2) while playing via HOLD SCENE + Pad3: must NOT stop audio, must NOT queue scene launch,
    // must keep st.scene == 1.
    ev(Kind::Press, Control::Scene);
    tap(Control::Pad3);
    ev(Kind::Release, Control::Scene, 0);
    drainAudio(4);
    frame();
    CHECK(engine.feed().playing);
    CHECK(engine.feed().scene == 0);
    CHECK(engine.feed().pendingScene == -1);
    CHECK(gui.shell().state().playing);
    CHECK(gui.shell().state().scene == 1);
    CHECK(gui.shell().state().focusedScene == 2);

    // Right-hand TrackTiles, patterns, and devices reflect Scene 3.
    CHECK(gui.shell().state().tracks[0].typeBadge == "PLUG");
    CHECK(gui.shell().state().tracks[0].name == "S3_SYNTH");
    CHECK(gui.shell().state().tracks[0].activePattern == 4);
    CHECK(gui.shell().state().tracks[0].deviceCount == 2);
    CHECK(gui.shell().state().activeDeviceCount == 4);

    // Entering TrackView on Scene 3 while playing via HOLD TRACK + Pad1 keeps audio running on Scene 1 and TrackView on
    // Scene 3.
    ev(Kind::Press, Control::PadModeTrack);
    tap(Control::Pad1);
    ev(Kind::Release, Control::PadModeTrack, 0);
    drainAudio(2);
    frame();
    CHECK(gui.shell().current().id == "track.menu");
    CHECK(engine.feed().playing);
    CHECK(engine.feed().scene == 0);
    CHECK(gui.shell().state().scene == 1);
    CHECK(gui.shell().state().focusedScene == 2);
    CHECK(gui.shell().state().trackScope() == ((2 << 4) | 0));

    // Explicitly launching Scene 3 via Hold SCENE + Step3 switches the playing engine and top bar st.scene to 3.
    ev(Kind::Press, Control::Scene);
    tap(Control::Step3);
    ev(Kind::Release, Control::Scene, 0);
    drainAudio(4);
    frame();
    CHECK(engine.feed().playing);
    CHECK(engine.feed().scene == 2);
    CHECK(gui.shell().state().scene == 3);
}

TEST_CASE("surface in the app: USB STOP safeEject skips system/boot-stick volumes and ejects only user media",
          "[app][surface][usb][d1.5]")
{
    class FakeEjectPlatform final : public hal::Platform
    {
    public:
        explicit FakeEjectPlatform(std::unique_ptr<hal::Platform> base)
            : base_(std::move(base)), storage_(base_->storage())
        {
        }
        std::string_view id() const noexcept override { return base_->id(); }
        std::string describe() const override { return base_->describe(); }
        hal::Capabilities caps() const noexcept override
        {
            auto c = base_->caps();
            c.safeEject = true;
            return c;
        }
        const hal::BoardProfile& board() const noexcept override { return base_->board(); }
        hal::Clock& clock() noexcept override { return base_->clock(); }
        hal::AudioSystem& audio() noexcept override { return base_->audio(); }
        hal::MidiSystem& midi() noexcept override { return base_->midi(); }
        hal::Storage& storage() noexcept override { return storage_; }
        hal::Power& power() noexcept override { return base_->power(); }
        hal::Sensors& sensors() noexcept override { return base_->sensors(); }
        hal::SystemTuning& tuning() noexcept override { return base_->tuning(); }
        base::threads::ThreadMap& threadMap() noexcept override { return base_->threadMap(); }

        class Storage final : public hal::Storage
        {
        public:
            explicit Storage(hal::Storage& base) : base_(base) {}
            hal::StoragePaths paths() const override { return base_.paths(); }
            std::vector<hal::Volume> volumes() override { return vols; }
            void syncAll() noexcept override { ++syncs; }
            base::Result<void> eject(const std::string& id) override
            {
                ejectedIds.push_back(id);
                return {};
            }
            std::vector<hal::Volume> vols;
            std::vector<std::string> ejectedIds;
            int syncs = 0;

        private:
            hal::Storage& base_;
        };

        Storage& fakeStorage() noexcept { return storage_; }

    private:
        std::unique_ptr<hal::Platform> base_;
        Storage storage_;
    };

    auto created = hal::createPlatform({});
    REQUIRE(created.ok());
    FakeEjectPlatform plat(std::move(created.value()));

    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.platform = &plat;
    app::GuiHost gui(bus, nullptr, "", {}, ctx);
    double now = 1000.0;

    const auto holdUsbStop = [&]
    {
        hal::ControlEvent p;
        p.kind = Kind::Press;
        p.control = Control::UsbStop;
        p.value = 100;
        p.source = hal::kSourcePanel;
        gui.control(p, now);
        now += 2000.0; // >= kSafeEjectHoldMs
        gui.surface().frame(now, nullptr);
        p.kind = Kind::Release;
        p.value = 0;
        gui.control(p, now);
        now += 40.0;
    };
    const auto hasRenderedText = [&](std::string_view needle)
    {
        gui::DrawList dl;
        gui.shell().frame(dl, now += 16.0);
        for (const auto& cmd : dl.commands())
            if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
                return true;
        return false;
    };
    {
        gui::DrawList warmup;
        gui.shell().frame(warmup, now); // seed Shell clock before first toast
    }

    // Case 1: Only the boot stick (removable=true, system=true) is mounted -> never ejected, explicit toast.
    hal::Volume bootStick;
    bootStick.id = "media:/media/usb1";
    bootStick.label = "BOOT";
    bootStick.mountPoint = "/media/usb1";
    bootStick.removable = true;
    bootStick.system = true;
    plat.fakeStorage().vols = {bootStick};

    holdUsbStop();
    CHECK(plat.fakeStorage().syncs == 1);
    CHECK(plat.fakeStorage().ejectedIds.empty());
    CHECK(hasRenderedText("the boot stick stays mounted"));

    // Case 2: Boot stick + user USB stick -> user stick ejected, boot stick untouched, combined toast.
    hal::Volume userStick;
    userStick.id = "media:/media/usb2";
    userStick.label = "SAMPLES";
    userStick.mountPoint = "/media/usb2";
    userStick.removable = true;
    userStick.system = false;
    plat.fakeStorage().vols = {bootStick, userStick};

    holdUsbStop();
    CHECK(plat.fakeStorage().syncs == 2);
    REQUIRE(plat.fakeStorage().ejectedIds.size() == 1);
    CHECK(plat.fakeStorage().ejectedIds[0] == "media:/media/usb2");
    CHECK(hasRenderedText("the media can be removed, the boot stick stays"));
}

TEST_CASE(
    "SPEC-D2-17 / WF-D2-10: SEQUENCE FOLLOW tracks bar 2 on playing transport only when enabled and no step is held",
    "[app][prd2][spec-d2-17][wf-d2-10]")
{
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    {
        auto proj = model::newProject();
        proj->settings.tempo = 240.0;
        proj->scenes[0].patterns[0].length = 32; // 2 bars (steps 1..32)
        bus.replaceProject(std::move(proj));
    }
    engine.sync().installProject(bus.project());

    app::GuiHost gui(bus, &engine, "");
    platform::shared::MemorySurface surface({1280, 768});
    double now = 1000.0;

    const auto ev = [&](Kind k, Control c, int v = 100)
    {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        e.value = static_cast<std::int16_t>(v);
        e.source = hal::kSourceKeyboard;
        gui.control(e, now);
        now += 10.0;
    };
    const auto tap = [&](Control c)
    {
        ev(Kind::Press, c);
        ev(Kind::Release, c, 0);
    };
    const auto drainAudio = [&](int blocks)
    {
        std::vector<std::vector<float>> outs(2, std::vector<float>(engine::kBlockFrames));
        std::array<float*, 2> ptrs{outs[0].data(), outs[1].data()};
        hal::AudioIO io;
        io.outputs = ptrs;
        io.frames = engine::kBlockFrames;
        for (int i = 0; i < blocks; ++i)
            engine.process(io);
    };
    const auto frame = [&]
    {
        gui.frame(surface, now);
        now += 20.0;
    };

    frame();
    REQUIRE(gui.shell().state().shownBar == 0);
    REQUIRE_FALSE(gui.shell().state().sequenceFollow);

    // Start transport and advance into bar 2 (240 BPM = 4 beats/sec -> 900 blocks * 64 frames ~ 5.22 PPQ).
    tap(Control::Play);
    drainAudio(900);
    frame();
    REQUIRE(engine.feed().playing);
    REQUIRE(engine.feed().ppq >= 4.0);
    REQUIRE(engine.feed().ppq < 8.0);
    REQUIRE_FALSE(gui.shell().state().sequenceFollow);
    REQUIRE(gui.shell().state().shownBar == 0);

    // Enable playback.sequenceFollow via settings -> shownBar immediately tracks bar 2 (index 1).
    gui.shell().values().set("playback.sequenceFollow", 0, 1.0f);
    frame();
    REQUIRE(gui.shell().state().sequenceFollow);
    REQUIRE(gui.shell().state().shownBar == 1);

    // Guard: holding a STEP key suppresses auto-follow while P-locking.
    gui.shell().state().shownBar = 0;
    ev(Kind::Press, Control::Step1);
    frame();
    CHECK(gui.shell().state().shownBar == 0);
    ev(Kind::Release, Control::Step1, 0);
    frame();
    CHECK(gui.shell().state().shownBar == 1);

    // Direct UiSync boundary checks at exact ppq = 5.0 (bar 2) for all guard clauses in UiSync.cpp:228.
    engine::UiFeed feed{};
    feed.scene = 0;
    feed.pattern = 0;
    feed.playing = true;
    feed.ppq = 5.0;

    auto& st = gui.shell().state();
    st.focusedScene = -1;
    st.stepHeldMask = 0;
    st.sequenceFollow = false;
    st.shownBar = 0;
    app::fillUiState(st, bus.project(), &feed, nullptr, nullptr, bus.revision());
    REQUIRE(st.shownBar == 0);

    st.sequenceFollow = true;
    app::fillUiState(st, bus.project(), &feed, nullptr, nullptr, bus.revision());
    REQUIRE(st.shownBar == 1);

    feed.playing = false;
    st.shownBar = 0;
    app::fillUiState(st, bus.project(), &feed, nullptr, nullptr, bus.revision());
    CHECK(st.shownBar == 0);

    feed.playing = true;
    feed.ppq = -0.1;
    st.shownBar = 0;
    app::fillUiState(st, bus.project(), &feed, nullptr, nullptr, bus.revision());
    CHECK(st.shownBar == 0);

    feed.ppq = 5.0;
    st.focusedScene = 1; // viewScene != playingScene
    st.shownBar = 0;
    app::fillUiState(st, bus.project(), &feed, nullptr, nullptr, bus.revision());
    CHECK(st.shownBar == 0);
}

TEST_CASE("SSOT: heardPatternStep() parity (UiSync/SurfaceHost shared helper)", "[app][ssot]")
{
    // When heardPpq is valid (or patternStartPpq non-zero), use heard-relative step.
    CHECK(app::heardPatternStep(2.0, 1.0, 9.0) == Catch::Approx((2.0 - 1.0) * 4.0));
    // heardPpq==0 but patternStartPpq>0 is still a valid heard reference (start of pass).
    CHECK(app::heardPatternStep(0.0, 1.0, 9.0) == Catch::Approx((0.0 - 1.0) * 4.0));
    // Fallback to ppq when no heard reference is available.
    CHECK(app::heardPatternStep(0.0, 0.0, 3.25) == Catch::Approx(3.25 * 4.0));
    // heardPpq present, patternStartPpq zero (early in pass).
    CHECK(app::heardPatternStep(0.5, 0.0, 9.0) == Catch::Approx(0.5 * 4.0));
}

TEST_CASE(
    "SSOT: SurfaceHost::frame() passes feed->transportSeq to Performer::observe() and preserves XY FX strip active",
    "[app][surface][ssot]")
{
    Rig r;

    // Baseline feed: stopped, seq=10.
    engine::UiFeed f{};
    f.blocks = 100;
    f.transportSeq = 10;
    f.playing = false;
    f.scene = 0;
    f.pattern = 0;
    r.gui.surface().frame(r.now, &f);

    // Post a play via performer (sets pending, postedSeq=10).
    r.gui.surface().performer().play();
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Playing);

    // Feed has NOT advanced seq (same seq==10) but disagrees (stopped) - must NOT overwrite transport state.
    // Blocks advanced a lot, which would have triggered the old 32-block fallback; with seq tracking it must not.
    engine::UiFeed stale = f;
    stale.blocks = 200;
    stale.playing = false;
    stale.scene = 1;
    stale.pattern = 2;
    stale.transportSeq = 10; // same seq
    r.gui.surface().frame(r.now, &stale);
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Playing); // not prematurely overwritten

    // Feed advances seq -> immediate adoption (proves frame() passed transportSeq to observe()).
    engine::UiFeed advanced = stale;
    advanced.transportSeq = 11;
    advanced.playing = true;
    advanced.scene = 1;
    advanced.pattern = 2;
    r.gui.surface().frame(r.now, &advanced);
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Playing);
    CHECK(r.gui.surface().performer().currentScene() == 1);
    CHECK(r.gui.surface().performer().currentPattern() == 2);

    // Preserve setXyFxStripActive(): frame() must still apply XY strip active from screen/project state.
    // Exercise the xyfx-screen path (frame() calls setXyFxStripActive based on screen id / project flag).
    r.gui.shell().open("xyfx");
    CHECK(r.gui.shell().current().id == "xyfx");
    r.gui.surface().frame(r.now, &advanced); // xyfx screen active -> setXyFxStripActive(true) path
    r.gui.shell().open("home");
    r.gui.surface().frame(r.now, &advanced); // home screen -> setXyFxStripActive(false) path

    // TransportSeq adoption still works after XY-strip frames (no regression).
    r.gui.surface().performer().stop();
    engine::UiFeed stopped = advanced;
    stopped.transportSeq = 12;
    stopped.playing = false;
    r.gui.surface().frame(r.now, &stopped);
    CHECK(r.gui.surface().performer().transport() == domain::TransportState::Stopped);
}
TEST_CASE("SSOT: SurfaceHost AFS ACTIVE lamp follows feed->afsLooping, not afs.active UI value",
          "[app][surface][ssot][afs]")
{
    auto created = hal::createPlatform({});
    REQUIRE(created.ok());

    class FakePanel final : public hal::Panel
    {
    public:
        hal::PanelCaps caps() const noexcept override
        {
            hal::PanelCaps c;
            c.lamps = true;
            return c;
        }
        base::Result<void> start(hal::TriggerSink*) override { return {}; }
        void stop() override {}
        bool pop(hal::ControlEvent&) noexcept override { return false; }
        void setLamp(hal::Control c, hal::Rgb, std::uint8_t level) noexcept override
        {
            if (c == hal::Control::AfsActive)
                level_ = level;
        }
        void commitLamps() noexcept override {}
        std::uint8_t level_ = 255;
    };

    class FakeLampPlatform final : public hal::Platform
    {
    public:
        explicit FakeLampPlatform(std::unique_ptr<hal::Platform> base) : base_(std::move(base)) {}
        std::string_view id() const noexcept override { return base_->id(); }
        std::string describe() const override { return base_->describe(); }
        hal::Capabilities caps() const noexcept override { return base_->caps(); }
        const hal::BoardProfile& board() const noexcept override { return base_->board(); }
        hal::Clock& clock() noexcept override { return base_->clock(); }
        hal::AudioSystem& audio() noexcept override { return base_->audio(); }
        hal::MidiSystem& midi() noexcept override { return base_->midi(); }
        hal::Storage& storage() noexcept override { return base_->storage(); }
        hal::Power& power() noexcept override { return base_->power(); }
        hal::Sensors& sensors() noexcept override { return base_->sensors(); }
        hal::SystemTuning& tuning() noexcept override { return base_->tuning(); }
        base::threads::ThreadMap& threadMap() noexcept override { return base_->threadMap(); }
        hal::Panel* panel() noexcept override { return &panel_; }
        FakePanel& fakePanel() noexcept { return panel_; }

    private:
        std::unique_ptr<hal::Platform> base_;
        FakePanel panel_;
    };

    FakeLampPlatform plat(std::move(created.value()));
    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.platform = &plat;
    app::GuiHost gui(bus, nullptr, "", {}, ctx);
    auto& values = gui.shell().values();
    REQUIRE(values.spec("afs.active") != nullptr);
    values.set("afs.active", 0, 1.0f);

    double now = 1000.0;
    engine::UiFeed f0{};
    f0.afsLooping = false;
    gui.surface().frame(now, &f0);
    CHECK(plat.fakePanel().level_ == 0);

    now += 300.0;
    engine::UiFeed f1{};
    f1.afsLooping = true;
    gui.surface().frame(now, &f1);
    CHECK(plat.fakePanel().level_ != 0);

    now += 300.0;
    engine::UiFeed f2{};
    f2.afsLooping = false;
    gui.surface().frame(now, &f2);
    CHECK(plat.fakePanel().level_ == 0);
}
TEST_CASE("SSOT: SurfaceHost::frame() resets strip state on project generation change and preserves XY routing",
          "[app][surface][ssot]")
{
    app::EngineHost host{2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&host](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
    host.sync().installProject(bus.project());

    app::GuiHost gui(bus, &host, "");
    double now = 1000.0;
    auto& surf = gui.surface();

    auto runBlocksHost = [&](int blocks)
    {
        std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
        std::array<float*, engine::Engine::kOutputs> out{};
        std::vector<float> silence(engine::kBlockFrames);
        std::array<const float*, engine::Engine::kInputs> in{};
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
            }
        }
        host.collect();
        bus.flush();
    };

    surf.performer().toggleStripHold();
    surf.performer().setXyFxStripActive(true);
    surf.performer().strip(90, true);  // contact true
    surf.performer().strip(90, false); // release while HOLD active -> latch 90

    CHECK_FALSE(surf.performer().stripTouched());
    CHECK(surf.performer().stripPosition() == 90);

    bus.replaceProject(std::make_unique<model::Project>());

    gui.shell().open("xyfx");
    surf.frame(now, nullptr);
    CHECK_FALSE(surf.performer().stripTouched());
    CHECK(surf.performer().stripPosition() == -1);

    // Subsequent touch still routes to Xy (wiring preserved).
    surf.performer().strip(40, true);
    runBlocksHost(4);
    CHECK(host.engine().xyFx().x() == Catch::Approx(40.0f / 127.0f));
    surf.performer().strip(40, false);
    runBlocksHost(2);
}

TEST_CASE("PR-1 E2E: InputRouter -> SurfaceHost -> Shell BACK unwinds popup -> Mixer Layer 1 -> Mixer Layer 0 -> "
          "previous screen -> home",
          "[app][pr1][surface-back]")
{
    Rig r;
    r.frame();
    REQUIRE(r.screen() == "home");

    // Navigate: home -> track.menu -> mixer (Layer 0) -> SelectorPush to Layer 1 -> open a popup.
    REQUIRE(r.gui.shell().open("track.menu"));
    r.frame();
    REQUIRE(r.screen() == "track.menu");

    REQUIRE(r.gui.shell().open("mixer"));
    r.frame();
    REQUIRE(r.screen() == "mixer");
    REQUIRE(r.gui.shell().state().mixerLayer == 0);

    // Physical SelectorPush drills down from Mixer Layer 0 (RACKS) to Layer 1 (TRACKS).
    r.tap(Control::SelectorPush);
    r.frame();
    REQUIRE(r.screen() == "mixer");
    REQUIRE(r.gui.shell().state().mixerLayer == 1);

    // Push a popup on top of Mixer Layer 1.
    REQUIRE(r.gui.shell().open("utility.confirm.massStorage"));
    r.frame();
    REQUIRE(r.gui.shell().popupDepth() == 1);
    REQUIRE(r.screen() == "mixer");
    REQUIRE(r.gui.shell().state().mixerLayer == 1);

    // 1st physical BACK: closes the popup only; stays on mixer Layer 1.
    r.tap(Control::Back);
    r.frame();
    CHECK(r.gui.shell().popupDepth() == 0);
    CHECK(r.screen() == "mixer");
    CHECK(r.gui.shell().state().mixerLayer == 1);

    // 2nd physical BACK: drops Mixer Layer 1 -> Layer 0; stays on mixer.
    r.tap(Control::Back);
    r.frame();
    CHECK(r.screen() == "mixer");
    CHECK(r.gui.shell().state().mixerLayer == 0);

    // 3rd physical BACK: pops Navigator history from mixer -> track.menu.
    r.tap(Control::Back);
    r.frame();
    CHECK(r.screen() == "track.menu");

    // 4th physical BACK: pops Navigator history from track.menu -> home.
    r.tap(Control::Back);
    r.frame();
    CHECK(r.screen() == "home");
}

TEST_CASE("DD-P1-01: SurfaceHost::frame consumes MidiActivity (IN/OUT) and MidiParam with NaN and bounds rejection",
          "[app][surface][dd-p1-01]")
{
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    app::GuiHost gui(bus, &engine, "");
    std::vector<engine::EngineEvent> forwarded;
    gui.surface().engineEvent = [&forwarded](const engine::EngineEvent& ev) { forwarded.push_back(ev); };

    // Initial frame clears the startup changed_ flag.
    gui.surface().frame(100.0, nullptr);
    const double initialIn = gui.shell().state().midiInAtMs;
    const double initialOut = gui.shell().state().midiOutAtMs;

    // 1. MidiActivity step == 0 (IN) updates only midiInAtMs and forwards the event.
    {
        engine::EngineEvent ev{};
        ev.kind = engine::EngineEvent::Kind::MidiActivity;
        ev.step = 0;
        ev.track = 1;
        REQUIRE(engine.engine().events().pushEvent(ev));
        CHECK(gui.surface().frame(250.0, nullptr));
        CHECK(gui.shell().state().midiInAtMs == 250.0);
        CHECK(gui.shell().state().midiOutAtMs == initialOut);
        REQUIRE(forwarded.size() == 1);
        CHECK(forwarded[0].kind == engine::EngineEvent::Kind::MidiActivity);
        CHECK(forwarded[0].step == 0);
    }

    // 2. MidiActivity step == 1 (OUT) updates only midiOutAtMs and forwards the event.
    {
        engine::EngineEvent ev{};
        ev.kind = engine::EngineEvent::Kind::MidiActivity;
        ev.step = 1;
        ev.track = 2;
        REQUIRE(engine.engine().events().pushEvent(ev));
        CHECK(gui.surface().frame(420.0, nullptr));
        CHECK(gui.shell().state().midiInAtMs == 250.0);
        CHECK(gui.shell().state().midiOutAtMs == 420.0);
        REQUIRE(forwarded.size() == 2);
        CHECK(forwarded[1].kind == engine::EngineEvent::Kind::MidiActivity);
        CHECK(forwarded[1].step == 1);
    }

    // 3. MidiActivity with unknown direction leaves both timestamps intact.
    {
        engine::EngineEvent ev{};
        ev.kind = engine::EngineEvent::Kind::MidiActivity;
        ev.step = 2;
        ev.track = 0;
        REQUIRE(engine.engine().events().pushEvent(ev));
        gui.surface().frame(600.0, nullptr);
        CHECK(gui.shell().state().midiInAtMs == 250.0);
        CHECK(gui.shell().state().midiOutAtMs == 420.0);
        CHECK(gui.shell().state().midiInAtMs != initialIn);
    }

    // 4. Valid MidiParam (Track-scope TrackVolume) updates the model via CommandBus.
    const int volId = static_cast<int>(params::ParamId::TrackVolume);
    REQUIRE(bus.project().scenes[1].tracks[2].volume == 100);
    REQUIRE_FALSE(bus.canUndo());
    {
        engine::EngineEvent ev{};
        ev.kind = engine::EngineEvent::Kind::MidiParam;
        ev.value = static_cast<std::int16_t>(volId);
        ev.step = 1;
        ev.track = 2;
        ev.amount = 64.0f;
        REQUIRE(engine.engine().events().pushEvent(ev));
        CHECK(gui.surface().frame(700.0, nullptr));
        CHECK(bus.project().scenes[1].tracks[2].volume == 64);
        CHECK(bus.canUndo());
        REQUIRE(forwarded.back().kind == engine::EngineEvent::Kind::MidiParam);
    }

    // 5. Reject NaN / +Inf / -Inf, invalid ParamId, out-of-range scene/track, and duplicate value without corruption.
    const auto pushParam = [&](std::int16_t id, std::uint8_t scene, std::uint8_t track, float amount)
    {
        engine::EngineEvent ev{};
        ev.kind = engine::EngineEvent::Kind::MidiParam;
        ev.value = id;
        ev.step = scene;
        ev.track = track;
        ev.amount = amount;
        REQUIRE(engine.engine().events().pushEvent(ev));
    };
    pushParam(static_cast<std::int16_t>(volId), 1, 2, std::numeric_limits<float>::quiet_NaN());
    pushParam(static_cast<std::int16_t>(volId), 1, 2, std::numeric_limits<float>::signaling_NaN());
    pushParam(static_cast<std::int16_t>(volId), 1, 2, std::numeric_limits<float>::infinity());
    pushParam(static_cast<std::int16_t>(volId), 1, 2, -std::numeric_limits<float>::infinity());
    pushParam(-1, 1, 2, 10.0f);
    pushParam(static_cast<std::int16_t>(params::kParamCount), 1, 2, 10.0f);
    pushParam(static_cast<std::int16_t>(volId), static_cast<std::uint8_t>(base::kScenes), 2, 10.0f);
    pushParam(static_cast<std::int16_t>(volId), 1, static_cast<std::uint8_t>(base::kTracks), 10.0f);
    pushParam(static_cast<std::int16_t>(volId), 1, 2, 64.0f); // identical to current value
    gui.surface().frame(720.0, nullptr);
    CHECK(bus.project().scenes[1].tracks[2].volume == 64);
    CHECK(bus.project().scenes[0].tracks[0].volume == 100);
    CHECK(bus.project().scenes[1].tracks[0].volume == 100);
    // Only the single valid SetParam(64) command entered CommandBus undo history.
    REQUIRE(bus.undo());
    CHECK(bus.project().scenes[1].tracks[2].volume == 100);
    CHECK_FALSE(bus.canUndo());

    // 6. Non-Track scope parameter is ignored without pushing an undo entry.
    int nonTrackId = -1;
    for (const auto& sp : params::catalogue())
    {
        if (sp.scope != params::ParamScope::Track)
        {
            nonTrackId = static_cast<int>(sp.id);
            break;
        }
    }
    REQUIRE(nonTrackId >= 0);
    pushParam(static_cast<std::int16_t>(nonTrackId), 0, 0, 42.0f);
    gui.surface().frame(740.0, nullptr);
    CHECK_FALSE(bus.canUndo());

    // 7. Out-of-range finite amount clamps strictly within TrackVolume bounds [0, 127].
    pushParam(static_cast<std::int16_t>(volId), 1, 2, 250.0f);
    gui.surface().frame(760.0, nullptr);
    CHECK(bus.project().scenes[1].tracks[2].volume == 127);
    pushParam(static_cast<std::int16_t>(volId), 1, 2, -25.0f);
    gui.surface().frame(780.0, nullptr);
    CHECK(bus.project().scenes[1].tracks[2].volume == 0);
}
