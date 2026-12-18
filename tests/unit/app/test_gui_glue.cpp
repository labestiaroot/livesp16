// The application's GUI glue: the UTILITY settings store (defaults, persistence, unknown keys), the ParamSource over the
// command bus (catalogue reads, undoable writes, the settings fallback) and the HOME summaries from the model.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"

#include "domain/Performer.h"
#include "domain/SceneOps.h"
#include "dsp/GainLaw.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Feeds.h"
#include "gui/core/Shell.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("glue-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("SettingsValues: defaults, clamping, persistence")
{
    const auto file = scratch("settings") / "settings.txt";
    {
        app::SettingsValues s(file);
        REQUIRE(s.spec("midi.portMode") != nullptr);
        CHECK(s.spec("no.such.key") == nullptr);
        CHECK(s.get("audio.bufferSize", 0) == 2.0f); // the table's default
        s.set("audio.bufferSize", 0, 1.0f);
        s.set("midi.portMode", 3, 1.0f);
        s.set("no.such.key", 0, 5.0f); // ignored
        CHECK(s.get("audio.bufferSize", 0) == 1.0f);
        CHECK(s.get("midi.portMode", 3) == 1.0f);
        CHECK(s.get("midi.portMode", 2) == 0.0f); // other scopes keep the default
        CHECK(s.size() == 2);
    }
    REQUIRE(fs::exists(file));
    {
        std::ofstream(file, std::ios::app) << "garbage line\nno.such.key 0 3\n";
        app::SettingsValues s(file); // the bad lines are skipped
        CHECK(s.get("audio.bufferSize", 0) == 1.0f);
        CHECK(s.get("midi.portMode", 3) == 1.0f);
        CHECK(s.size() == 2);
        s.set("audio.bufferSize", 0, 1e9f); // clamped into range
        CHECK(s.get("audio.bufferSize", 0) <= s.spec("audio.bufferSize")->maxValue);
    }
}

TEST_CASE("SettingsValues: audio.bufferSize scope 0 persistence and lookup")
{
    struct Choice
    {
        int index;
        int frames;
        const char* label;
    };
    constexpr std::array<Choice, 4> kChoices {{
        {0, 64, "64"},
        {1, 128, "128"},
        {2, 256, "256"},
        {3, 512, "512"},
    }};
    constexpr std::array<int, 4> kBufferFrames {64, 128, 256, 512};

    const auto dir = scratch("buffer-size");
    const auto file = dir / "settings.txt";
    app::SettingsValues utility(file);
    const auto* spec = utility.spec("audio.bufferSize");
    REQUIRE(spec != nullptr);
    CHECK(utility.get("audio.bufferSize", 0) == 2.0f);

    // Cycle 0 -> 1 -> 2 -> 3 from the default (2) so every value differs from its predecessor and writes to disk.
    for (const auto& c : kChoices)
    {
        utility.set("audio.bufferSize", 0, static_cast<float>(c.index));

        char buf[16] {};
        const int len = spec->formatValue(static_cast<float>(c.index), buf, sizeof(buf));
        REQUIRE(len > 0);
        CHECK(std::string(buf) == c.label);

        REQUIRE(fs::exists(file));
        CHECK_FALSE(fs::exists(fs::path(file.string() + ".tmp")));

        std::ifstream in(file);
        std::string line;
        bool foundLine = false;
        const std::string expectedLine = "audio.bufferSize 0 " + std::to_string(c.index);
        while (std::getline(in, line))
        {
            if (line == expectedLine)
                foundLine = true;
        }
        CHECK(foundLine);

        app::SettingsValues reloaded(file);
        const float choice = reloaded.get("audio.bufferSize", 0);
        CHECK(choice == static_cast<float>(c.index));
        const int idx = std::isfinite(choice) ? std::clamp(static_cast<int>(std::lround(choice)), 0, 3) : 2;
        CHECK(kBufferFrames[static_cast<std::size_t>(idx)] == c.frames);
    }

    // Regression proof: UTILITY persists audio.bufferSize at scope 0; querying scope 2 ignores it and returns default 2.
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource paramSource(bus, &pattern);
    paramSource.setFallback(&utility);
    paramSource.set("audio.bufferSize", 0, 1.0f); // 128 frames at scope 0

    app::SettingsValues reloaded(file);
    CHECK(reloaded.get("audio.bufferSize", 0) == 1.0f); // 128 frames
    CHECK(reloaded.get("audio.bufferSize", 2) == 2.0f); // wrong scope falls back to default (256 frames)
}

TEST_CASE("ModelParamSource: catalogue values through the bus, settings through the fallback")
{
    edit::CommandBus bus;
    int pattern = 0;
    app::ModelParamSource src(bus, &pattern);
    app::SettingsValues settings;
    src.setFallback(&settings);

    const std::uint16_t track3 = 2; // scene 1, track 3
    REQUIRE(src.spec("track.volume") != nullptr);
    const float before = src.get("track.volume", track3);
    src.set("track.volume", track3, 42.0f);
    CHECK(src.get("track.volume", track3) == 42.0f);
    CHECK(src.get("track.volume", 3) == before); // another track is unchanged
    CHECK(bus.dirty());
    bus.undo();
    CHECK(src.get("track.volume", track3) == before);

    REQUIRE(src.spec("audio.bufferSize") != nullptr); // not in the catalogue: the fallback answers
    src.set("audio.bufferSize", 0, 0.0f);
    CHECK(settings.get("audio.bufferSize", 0) == 0.0f);
    CHECK(src.get("audio.bufferSize", 0) == 0.0f);
}

TEST_CASE("fillUiState: HOME summaries from the model")
{
    edit::CommandBus bus;
    gui::UiState st;
    app::fillUiState(st, bus.project(), nullptr);
    CHECK(st.tracks[0].typeBadge == "SMPL");
    CHECK(st.bpm.view() == "120.0");
    CHECK(st.scene == 1);
    CHECK(st.pattern == 1);
    CHECK_FALSE(st.playing);
}

TEST_CASE("fillUiState: a THRU track whose SOURCE the running devices lack is missing")
{
    edit::CommandBus bus;
    auto p = bus.project();
    auto& scene = p.scenes[0];
    scene.tracks[2].type = model::TrackType::Thru;
    scene.tracks[2].inputSource = 0; // LINE IN L/R
    scene.tracks[3].type = model::TrackType::Thru;
    scene.tracks[3].inputSource = gui::popups::usbPairCode(3); // USB 3/4
    gui::UiState st;
    app::fillUiState(st, p, nullptr); // nothing known: nothing marked
    CHECK_FALSE(st.tracks[2].missing);
    CHECK_FALSE(st.tracks[3].missing);

    gui::popups::InputSourcesView inputs;
    inputs.lineInputs = 2;
    inputs.interfaceName = "Scarlett 8i6 USB";
    inputs.state = gui::popups::InputSourcesView::State::NotConnected;
    app::fillUiState(st, p, nullptr, &inputs);
    CHECK_FALSE(st.tracks[2].missing);
    CHECK(st.tracks[3].missing);
    CHECK_FALSE(st.tracks[0].missing); // a SAMPLE track: its sample decides

    inputs.state = gui::popups::InputSourcesView::State::Running;
    inputs.usbInputs = 4;
    inputs.lineInputs = 0; // a desktop device without inputs
    app::fillUiState(st, p, nullptr, &inputs);
    CHECK(st.tracks[2].missing);
    CHECK_FALSE(st.tracks[3].missing);
}

TEST_CASE("SettingsValues: ui.showDsp exposes OFF / DSP / CPU / BOTH (0..3)")
{
    app::SettingsValues settings;
    const auto* spec = settings.spec("ui.showDsp");
    REQUIRE(spec != nullptr);
    CHECK(spec->minValue == 0.0f);
    CHECK(spec->maxValue == 3.0f);
    CHECK(settings.get("ui.showDsp", 0) == 0.0f);

    constexpr std::array<const char*, 4> kLabels {"OFF", "DSP", "CPU", "BOTH"};
    for (int i = 0; i < 4; ++i)
    {
        char buf[32] {};
        const int len = spec->formatValue(static_cast<float>(i), buf, sizeof(buf));
        REQUIRE(len > 0);
        CHECK(std::string_view(buf) == kLabels[static_cast<std::size_t>(i)]);
    }
}

TEST_CASE("GuiHost: state.cpu (FixedText<20>) and cpuHigh drive frame redraw via lastCpu_")
{
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({1280, 768});

    REQUIRE(gui.frame(surface, 1000.0));
    CHECK(gui.framesDrawn() == 1);
    CHECK_FALSE(gui.frame(surface, 1020.0)); // idle: nothing changed
    CHECK(gui.framesDrawn() == 1);

    gui.shell().state().cpu.format("DSP %d%%", 42);
    CHECK(gui.shell().state().cpu.view() == "DSP 42%");
    REQUIRE(gui.frame(surface, 1040.0)); // state.cpu changed vs lastCpu_
    CHECK(gui.framesDrawn() == 2);
    CHECK_FALSE(gui.frame(surface, 1060.0));

    gui.shell().state().cpuHigh = true; // >= 80% / XRUN alert with identical text
    REQUIRE(gui.frame(surface, 1080.0));
    CHECK(gui.framesDrawn() == 3);
    CHECK_FALSE(gui.frame(surface, 1100.0));

    gui.shell().state().cpu.format("DSP %d%% CPU %d%%", 85, 92);
    CHECK(gui.shell().state().cpu.view() == "DSP 85% CPU 92%"); // fits inside FixedText<20> without truncation
    REQUIRE(gui.frame(surface, 1120.0));
    CHECK(gui.framesDrawn() == 4);
}

TEST_CASE("CommandBus: revision starts >= 1 and increments on execute, undo, redo, replaceProject, and markModified",
          "[app][edit][cache]")
{
    edit::CommandBus bus;
    const std::uint64_t r0 = bus.revision();
    REQUIRE(r0 >= 1);

    const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 0};
    model::StepCell onCell;
    onCell.trig = model::Trig::Full;
    onCell.velocity = 100;
    REQUIRE(bus.execute(std::make_unique<edit::SetStepCell>(at, onCell, edit::Coalesce::No)));
    const std::uint64_t r1 = bus.revision();
    CHECK(r1 == r0 + 1);

    REQUIRE(bus.undo());
    const std::uint64_t r2 = bus.revision();
    CHECK(r2 == r1 + 1);

    REQUIRE(bus.redo());
    const std::uint64_t r3 = bus.revision();
    CHECK(r3 == r2 + 1);

    auto prev = bus.replaceProject(std::make_unique<model::Project>());
    REQUIRE(prev != nullptr);
    const std::uint64_t r4 = bus.revision();
    CHECK(r4 == r3 + 1);

    edit::DirtyChunks chunks;
    chunks.project = true;
    bus.markModified(chunks);
    const std::uint64_t r5 = bus.revision();
    CHECK(r5 == r4 + 1);
}

TEST_CASE("fillUiState: UiSyncCache caches static track/rack fields, updates live feed fields, and invalidates on "
          "revision/scene changes while preserving loading state",
          "[app][uisync][cache]")
{
    edit::CommandBus bus;
    {
        auto proj = std::make_unique<model::Project>();
        proj->scenes[0].name = "INTRO";
        proj->scenes[0].tracks[0].mute = true;
        proj->scenes[0].tracks[1].type = model::TrackType::Thru;
        proj->scenes[0].tracks[1].inputSource = 0;
        proj->scenes[0].bus.name = "DRUMS";
        // Leave scene 2 (index 1) empty of content (no name, Sample tracks, no steps)
        // while distinguishing track 1 (solo) for scene-switch cache invalidation check.
        proj->scenes[1].tracks[0].solo = true;
        bus.replaceProject(std::move(proj));
    }

    gui::popups::InputSourcesView inputs;
    inputs.lineInputs = 2;
    inputs.state = gui::popups::InputSourcesView::State::Running;

    engine::UiFeed feed {};
    feed.scene = 0;
    feed.pattern = 0;
    feed.bpm = 120.0f;
    feed.playing = false;
    feed.ppq = 0.0;
    feed.peak[0][0] = 0.0f;
    feed.peak[0][1] = 0.0f;

    gui::UiState st;
    app::UiSyncCache cache;
    REQUIRE_FALSE(cache.valid);

    // 1. First call: computes static track/rack summaries + domain::scenes::hasContent()
    app::fillUiState(st, bus.project(), &feed, &inputs, &cache, bus.revision());
    REQUIRE(cache.valid);
    CHECK(cache.projectRevision == bus.revision());
    CHECK(cache.scene == 0);
    CHECK(cache.inputs == &inputs);
    CHECK(st.scene == 1);
    CHECK(st.tracks[0].typeBadge == "SMPL");
    CHECK(st.tracks[0].muted);
    CHECK(st.tracks[0].rackBus == 0);
    CHECK_FALSE(st.tracks[0].hasContent);
    CHECK(st.tracks[1].typeBadge == "THRU");
    CHECK_FALSE(st.tracks[1].missing);
    CHECK(st.racks[0].name.view() == "DRUMS");
    CHECK(st.racks[0].assignedTrackCount == 1);
    CHECK(st.racks[0].hasContent); // assigned track + rack name
    CHECK(st.racks[1].name.view().empty());
    CHECK_FALSE(domain::scenes::hasContent(bus.project(), 1));
    CHECK_FALSE(st.racks[1].hasContent);
    CHECK(st.racks[0].levelDb == Catch::Approx(-120.0f));
    CHECK(st.bpm.view() == "120.0");
    CHECK(st.position.view() == "001:01:01");
    CHECK_FALSE(st.playing);

    // 2. Second call with unchanged (projectRevision, scene, inputs): hits cache for static fields,
    //    while still updating dynamic feed fields (bpm, playing, position, rack.levelDb).
    feed.bpm = 132.5f;
    feed.playing = true;
    feed.ppq = 1.25; // bar 1, beat 2, step 2 -> 001:02:02
    feed.rackPeak[0][0] = 0.5f;
    feed.rackGrDb[0] = -3.2f;
    feed.activeRacksMask = 0x0005u;
    feed.playingRacksMask = 0x0001u;
    {
        // Mutate a copy WITHOUT bumping projectRevision to prove static rack fields came from cache hit.
        model::Project staleProbe = bus.project();
        staleProbe.scenes[0].bus.name = "SHOULD_NOT_APPEAR_ON_CACHE_HIT";
        app::fillUiState(st, staleProbe, &feed, &inputs, &cache, bus.revision());
    }
    CHECK(st.racks[0].name.view() == "DRUMS");
    CHECK(st.bpm.view() == "132.5");
    CHECK(st.playing);
    CHECK(st.position.view() == "001:02:02");
    CHECK(st.racks[0].levelDb == Catch::Approx(20.0f * std::log10(0.5f)).margin(0.01f));
    CHECK(st.racks[0].peakDb == Catch::Approx(20.0f * std::log10(0.5f)).margin(0.01f));
    CHECK(st.racks[0].grDb == Catch::Approx(-3.2f).margin(0.01f));
    CHECK(st.activeRacksMask == 0x0005u);
    CHECK(st.playingRacksMask == 0x0001u);

    // 3. Keeps s.loading >= 0 -> s.hasContent == true accurate even on cache hit.
    st.tracks[0].loading = 0.25f;
    app::fillUiState(st, bus.project(), &feed, &inputs, &cache, bus.revision());
    CHECK(st.tracks[0].hasContent);
    st.tracks[0].loading = -1.0f;
    app::fillUiState(st, bus.project(), &feed, &inputs, &cache, bus.revision());
    CHECK_FALSE(st.tracks[0].hasContent);

    // 4. Toggling a step in scene 2 (0-based index 1) bumps bus.revision() and invalidates cache immediately.
    const edit::StepAt scene2Step0 {base::SceneIndex {1}, base::PatternIndex {0}, base::TrackIndex {0}, 0};
    model::StepCell trig;
    trig.trig = model::Trig::Full;
    trig.velocity = 110;
    REQUIRE(bus.execute(std::make_unique<edit::SetStepCell>(scene2Step0, trig, edit::Coalesce::No)));
    REQUIRE(domain::scenes::hasContent(bus.project(), 1));
    app::fillUiState(st, bus.project(), &feed, &inputs, &cache, bus.revision());
    CHECK(cache.projectRevision == bus.revision());
    CHECK(st.racks[1].hasContent);

    // Undoing bumps bus.revision() again and clears scene 2 rack content immediately.
    REQUIRE(bus.undo());
    REQUIRE_FALSE(domain::scenes::hasContent(bus.project(), 1));
    app::fillUiState(st, bus.project(), &feed, &inputs, &cache, bus.revision());
    CHECK_FALSE(st.racks[1].hasContent);

    // 5. Switching scene invalidates static fields even at the same projectRevision.
    const std::uint64_t revBeforeSwitch = bus.revision();
    feed.scene = 1;
    app::fillUiState(st, bus.project(), &feed, &inputs, &cache, revBeforeSwitch);
    CHECK(cache.scene == 1);
    CHECK(st.scene == 2);
    CHECK(st.tracks[0].soloed);
    CHECK_FALSE(st.tracks[0].muted);
    CHECK(st.tracks[1].typeBadge == "SMPL");
}

TEST_CASE("fillUiState: focusedScene overrides displayed tracks and DeviceChain count while keeping playing st.scene and invalidating UiSyncCache",
          "[app][uisync][cache][bug1]")
{
    edit::CommandBus bus;
    {
        auto proj = std::make_unique<model::Project>();
        proj->settings.patternScope = model::PatternScope::Track;
        proj->scenes[0].name = "PLAYING_S1";
        proj->scenes[0].tracks[0].mute = true;

        // Scene 3 (index 2): distinct THRU for focusedScene switch verification.
        proj->scenes[2].tracks[0].type = model::TrackType::Thru;
        proj->scenes[2].tracks[0].name = "F3_THRU";

        // Project-global Send/Master chains (3 active) + Rack 0 & Rack 2 chains (2 active).
        proj->sendChainSlot(0).type = model::EffectType::SendDelay; // +1
        proj->sendChainSlot(0).bypass = false;
        proj->sendChainSlot(1).type = model::EffectType::Chorus;    // +1
        proj->sendChainSlot(1).bypass = false;
        proj->masterChainSlot(0).type = model::EffectType::Compressor; // +1
        proj->masterChainSlot(0).bypass = false;
        proj->masterChainSlot(1).type = model::EffectType::Phaser;     // bypassed -> +0
        proj->masterChainSlot(1).bypass = true;
        proj->scenes[0].bus.chainSlot(0).type = model::EffectType::ParametricEq2; // +1
        proj->scenes[0].bus.chainSlot(0).bypass = false;
        proj->scenes[2].bus.chainSlot(0).type = model::EffectType::LoFi;          // +1
        proj->scenes[2].bus.chainSlot(0).bypass = false;

        // Scene 4 (index 3): full 16-track state + 3 active track devices (total 8 active).
        auto& s3 = proj->scenes[3];
        s3.name = "FOCUS_S4";
        s3.tracks[0].type = model::TrackType::Plugin;
        s3.tracks[0].name = "F4_PLUG";
        s3.tracks[0].plugin.id = "org.test.p";
        s3.tracks[0].plugin.bypass = false;                                  // +1
        s3.tracks[0].insertFx[0].type = model::EffectType::Reverb;           // +1
        s3.tracks[0].insertFx[0].bypass = false;
        s3.tracks[0].insertFx[1].type = model::EffectType::Distortion;       // bypassed -> +0
        s3.tracks[0].insertFx[1].bypass = true;
        s3.tracks[0].extraInsertFx[0].type = model::EffectType::Compressor;  // +1
        s3.tracks[0].extraInsertFx[0].bypass = false;

        s3.tracks[1].type = model::TrackType::Midi;
        s3.tracks[1].name = "F4_MIDI";
        s3.tracks[1].solo = true;

        for (int t = 0; t < base::kTracks; ++t)
            s3.trackPatterns[static_cast<std::size_t>(t)] = static_cast<std::uint8_t>(t);
        s3.tracks[15].type = model::TrackType::As1;
        s3.tracks[15].name = "F4_T16";

        bus.replaceProject(std::move(proj));
    }

    engine::UiFeed feed {};
    feed.scene = 0;
    feed.pattern = 0;
    feed.bpm = 120.0f;
    feed.playing = true;

    gui::UiState st;
    app::UiSyncCache cache;
    const std::uint64_t rev = bus.revision();

    // Global (focusedScene == -1): displays playing Scene 1 (index 0).
    st.focusedScene = -1;
    app::fillUiState(st, bus.project(), &feed, nullptr, &cache, rev);
    REQUIRE(cache.valid);
    CHECK(cache.scene == 0);
    CHECK(st.scene == 1);
    CHECK(st.tracks[0].typeBadge == "SMPL");
    CHECK(st.tracks[0].muted);
    CHECK(st.activeDeviceCount == 5);

    // Focus Scene 4 (index 3) while feed.scene == 0: st.scene stays 1, tracks[0..15] & activeDeviceCount reflect scenes[3].
    st.focusedScene = 3;
    app::fillUiState(st, bus.project(), &feed, nullptr, &cache, rev);
    CHECK(cache.scene == 3);
    CHECK(st.scene == 1);
    CHECK(st.tracks[0].typeBadge == "PLUG");
    CHECK(st.tracks[0].name == "F4_PLUG");
    CHECK(st.tracks[0].muted); // track 1 is soloed in scenes[3], muting all non-solo tracks
    CHECK(st.tracks[0].deviceCount == 3);
    CHECK(st.tracks[1].typeBadge == "MIDI");
    CHECK(st.tracks[1].name == "F4_MIDI");
    CHECK(st.tracks[1].soloed);
    CHECK(st.tracks[15].typeBadge == "AS-1");
    CHECK(st.tracks[15].name == "F4_T16");
    for (int t = 0; t < base::kTracks; ++t)
    {
        const auto ti = static_cast<std::size_t>(t);
        CHECK(st.tracks[ti].activePattern == t + 1);
        if (t != 1)
        {
            CHECK(st.tracks[ti].muted); // track 1 is soloed in scenes[3], muting all non-solo tracks
            CHECK_FALSE(st.tracks[ti].soloed);
        }
    }
    CHECK(st.racks[0].deviceCount == 1);
    CHECK(st.racks[2].deviceCount == 1);
    CHECK(st.racks[3].deviceCount == 3);
    CHECK(st.activeDeviceCount == 8);

    // Unchanged focusedScene hits UiSyncCache.
    {
        model::Project staleProbe = bus.project();
        staleProbe.scenes[3].tracks[0].name = "CACHE_SHOULD_HOLD";
        app::fillUiState(st, staleProbe, &feed, nullptr, &cache, rev);
    }
    CHECK(st.tracks[0].name == "F4_PLUG");

    // Changing focusedScene to 2 (Scene 3) invalidates UiSyncCache at the same projectRevision and feed.scene == 0.
    st.focusedScene = 2;
    app::fillUiState(st, bus.project(), &feed, nullptr, &cache, rev);
    CHECK(cache.scene == 2);
    CHECK(st.scene == 1);
    CHECK(st.tracks[0].typeBadge == "THRU");
    CHECK(st.tracks[0].name == "F3_THRU");
    CHECK(st.tracks[0].activePattern == 1);
    CHECK(st.activeDeviceCount == 5);

    // Clearing focusedScene (-1) invalidates UiSyncCache back to playing feed.scene (0).
    st.focusedScene = -1;
    app::fillUiState(st, bus.project(), &feed, nullptr, &cache, rev);
    CHECK(cache.scene == 0);
    CHECK(st.scene == 1);
    CHECK(st.tracks[0].typeBadge == "SMPL");
    CHECK(st.tracks[0].muted);
    CHECK(st.activeDeviceCount == 5);
}

TEST_CASE("GuiHost: reaches idle() == true with live silent EngineHost on home and Meter screens", "[app][gui][idle]")
{
    app::EngineHost engine(2, 0, 44100.0);
    std::vector<float> outL(engine::kBlockFrames, 0.0f);
    std::vector<float> outR(engine::kBlockFrames, 0.0f);
    std::array<float*, 2> outPtrs {outL.data(), outR.data()};
    hal::AudioIO io;
    io.outputs = outPtrs;
    io.frames = engine::kBlockFrames;
    for (int i = 0; i < 16; ++i)
        engine.process(io);

    edit::CommandBus bus;
    app::GuiHost gui {bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({1280, 768});

    const auto tap = [&](hal::Control c, double& t) {
        hal::ControlEvent ev {};
        ev.kind = hal::ControlEvent::Kind::Press;
        ev.control = c;
        ev.value = 127;
        ev.source = hal::kSourceKeyboard;
        gui.control(ev, t);
        t += 10.0;
        ev.kind = hal::ControlEvent::Kind::Release;
        ev.value = 0;
        gui.control(ev, t);
        t += 10.0;
    };

    double nowMs = 1000.0;
    REQUIRE(gui.frame(surface, nowMs)); // initial draw on "home" (SceneView)
    CHECK_FALSE(gui.idle());

    // Advance past screen enter transition (tk::motionSlowMs + 20 = 260 ms) with live silent feed.
    nowMs = 1300.0;
    CHECK_FALSE(gui.frame(surface, nowMs));
    CHECK(gui.idle());
    const auto homeDrawn = gui.framesDrawn();
    CHECK_FALSE(gui.frame(surface, 1320.0));
    CHECK(gui.idle());
    CHECK(gui.framesDrawn() == homeDrawn);

    // Navigate via SHIFT + ExtUtility to "trackSetting" (BodyTemplate::ContentMeter, .meter = "master")
    nowMs = 2000.0;
    {
        hal::ControlEvent shiftDown {};
        shiftDown.kind = hal::ControlEvent::Kind::Press;
        shiftDown.control = hal::Control::Shift;
        shiftDown.value = 127;
        shiftDown.source = hal::kSourceKeyboard;
        gui.control(shiftDown, nowMs);
        nowMs += 10.0;
        tap(hal::Control::ExtUtility, nowMs);
        shiftDown.kind = hal::ControlEvent::Kind::Release;
        shiftDown.value = 0;
        gui.control(shiftDown, nowMs);
        nowMs += 10.0;
    }
    REQUIRE(gui.frame(surface, nowMs));
    CHECK(gui.shell().current().id == "trackSetting");
    CHECK_FALSE(gui.idle());

    nowMs += 300.0;
    CHECK_FALSE(gui.frame(surface, nowMs));
    CHECK(gui.idle());
    const auto meterDrawn = gui.framesDrawn();
    CHECK_FALSE(gui.frame(surface, nowMs + 20.0));
    CHECK(gui.idle());
    CHECK(gui.framesDrawn() == meterDrawn);

    // Navigate via ExtMixer to "mixer" (ChannelStrip + Meter::drawBusPair) and verify silent live feed reaches idle()
    nowMs = 3000.0;
    tap(hal::Control::ExtMixer, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    CHECK(gui.shell().current().id == "mixer");
    CHECK_FALSE(gui.idle());

    nowMs += 300.0;
    CHECK_FALSE(gui.frame(surface, nowMs));
    CHECK(gui.idle());
}

TEST_CASE("BUG2: fillUiState scales RackBus levelDb/peakDb by GainLaw::gain(volume) and drops to -120 dB on mute or volume 0",
          "[app][uisync][bug2]")
{
    auto proj = model::newProject();
    proj->scenes[0].bus.volume = 50; // GainLaw::gain(50) = 0.25 (-12.04 dB)
    proj->scenes[0].bus.mute = false;
    proj->scenes[2].bus.volume = 100;
    proj->scenes[2].bus.mute = true; // muted -> -120.0f
    proj->scenes[3].bus.volume = 0;  // volume 0 -> -120.0f
    proj->scenes[3].bus.mute = false;

    engine::UiFeed feed {};
    feed.scene = 0;
    feed.pattern = 0;
    feed.playing = true;
    const float postFader0 = 0.8f * dsp::GainLaw::gain(50);
    feed.rackPeak[0][0] = postFader0;
    feed.rackGrDb[0] = -2.5f;
    feed.rackPeak[2][0] = 0.9f;
    feed.rackGrDb[2] = -6.0f;
    feed.rackPeak[3][0] = 0.9f;
    feed.rackGrDb[3] = -4.0f;

    gui::UiState st;
    app::fillUiState(st, *proj, &feed, nullptr, nullptr, 1);

    const float expected0 = 20.0f * std::log10(postFader0);
    CHECK(st.racks[0].levelDb == Catch::Approx(expected0).margin(0.01f));
    CHECK(st.racks[0].peakDb == Catch::Approx(expected0).margin(0.01f));
    CHECK(st.racks[0].grDb == Catch::Approx(-2.5f).margin(0.01f));
    CHECK(st.racks[2].levelDb == Catch::Approx(-120.0f));
    CHECK(st.racks[2].peakDb == Catch::Approx(-120.0f));
    CHECK(st.racks[2].grDb == Catch::Approx(0.0f));
    CHECK(st.racks[3].levelDb == Catch::Approx(-120.0f));
    CHECK(st.racks[3].peakDb == Catch::Approx(-120.0f));
    CHECK(st.racks[3].grDb == Catch::Approx(0.0f));

    gui::EngineFeeds feeds;
    app::supplyFeeds(feeds, feed);
    feeds.poll(100.0, &st);
    CHECK(feeds.rack(1).db[0] == Catch::Approx(expected0).margin(0.01f));
    CHECK(feeds.rackGrDb(1) == Catch::Approx(-2.5f).margin(0.01f));

    // Focus/play Rack 2 (muted) and Rack 3 (volume 0): both stay -120 dB despite hot rackPeak.
    feed.scene = 2;
    app::fillUiState(st, *proj, &feed, nullptr, nullptr, 1);
    CHECK(st.racks[2].levelDb == Catch::Approx(-120.0f));
    CHECK(st.racks[2].peakDb == Catch::Approx(-120.0f));
    CHECK(st.racks[2].grDb == Catch::Approx(0.0f));

    feed.scene = 3;
    app::fillUiState(st, *proj, &feed, nullptr, nullptr, 1);
    CHECK(st.racks[3].levelDb == Catch::Approx(-120.0f));
    CHECK(st.racks[3].peakDb == Catch::Approx(-120.0f));
    CHECK(st.racks[3].grDb == Catch::Approx(0.0f));
}

TEST_CASE("WF-MR-03: EngineFeeds::rack/rackGrDb via supplyFeeds and MixerScreen Layer 1/2 idle vs hot Rack meters",
          "[app][multirack][wf03]")
{
    app::EngineHost engine(2, 0, 44100.0);
    std::vector<float> outL(engine::kBlockFrames, 0.0f);
    std::vector<float> outR(engine::kBlockFrames, 0.0f);
    std::array<float*, 2> outPtrs {outL.data(), outR.data()};
    hal::AudioIO io;
    io.outputs = outPtrs;
    io.frames = engine::kBlockFrames;
    for (int i = 0; i < 8; ++i)
        engine.process(io);

    edit::CommandBus bus;
    {
        auto p = model::newProject();
        p->scenes[1].bus.mute = true; // Rack 2 muted
        bus.replaceProject(std::move(p));
    }

    // 1. Direct supplyFeeds -> EngineFeeds::rack(r) and rackGrDb(r) propagation.
    engine::UiFeed hotFeed {};
    hotFeed.rackPeak[0][0] = 0.5f;
    hotFeed.rackPeak[0][1] = 0.25f;
    hotFeed.rackGrDb[0] = -4.5f;
    hotFeed.rackPeak[1][0] = 0.9f;
    hotFeed.rackGrDb[1] = -8.0f;

    gui::EngineFeeds feeds;
    gui::UiState st;
    app::fillUiState(st, bus.project(), &hotFeed, nullptr, nullptr, bus.revision());
    app::supplyFeeds(feeds, hotFeed);
    feeds.poll(100.0, &st);
    CHECK(feeds.rack(1).db[0] == Catch::Approx(20.0f * std::log10(0.5f)).margin(0.01f));
    CHECK(feeds.rack(1).db[1] == Catch::Approx(20.0f * std::log10(0.25f)).margin(0.01f));
    CHECK(feeds.rackGrDb(1) == Catch::Approx(-4.5f).margin(0.01f));
    // Muted Rack 2 stays -120 dB and 0 dB GR in UiState even when engine feed has residual energy.
    CHECK(st.racks[1].levelDb == Catch::Approx(-120.0f));
    CHECK(st.racks[1].grDb == Catch::Approx(0.0f));

    // 2. Real GuiHost + MixerScreen in Layer 1 (Racks) and Layer 2 (Tracks): silent feed settles to idle().
    app::GuiHost gui {bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({1280, 768});
    double nowMs = 1000.0;
    REQUIRE(gui.frame(surface, nowMs));
    gui.shell().state().mixerLayer = 0;
    hal::ControlEvent openMixer {};
    openMixer.kind = hal::ControlEvent::Kind::Press;
    openMixer.control = hal::Control::ExtMixer;
    openMixer.value = 127;
    openMixer.source = hal::kSourceKeyboard;
    gui.control(openMixer, nowMs);
    nowMs += 10.0;
    openMixer.kind = hal::ControlEvent::Kind::Release;
    openMixer.value = 0;
    gui.control(openMixer, nowMs);
    nowMs += 10.0;
    REQUIRE(gui.frame(surface, nowMs));
    REQUIRE(gui.shell().current().id == "mixer");
    REQUIRE(gui.shell().state().mixerLayer == 0);

    nowMs += 350.0;
    CHECK_FALSE(gui.frame(surface, nowMs));
    CHECK(gui.idle());
    const auto drawnL1 = gui.framesDrawn();
    CHECK_FALSE(gui.frame(surface, nowMs + 20.0));
    CHECK(gui.framesDrawn() == drawnL1);

    // Toggle to Layer 2 (Tracks) via physical MIXER/HOME key (openMixerOrToggleLayer): also settles to idle().
    openMixer.control = hal::Control::Home;
    openMixer.kind = hal::ControlEvent::Kind::Press;
    openMixer.value = 127;
    gui.control(openMixer, nowMs);
    nowMs += 10.0;
    openMixer.kind = hal::ControlEvent::Kind::Release;
    openMixer.value = 0;
    gui.control(openMixer, nowMs);
    nowMs += 10.0;
    REQUIRE(gui.shell().state().mixerLayer == 1);
    CHECK(gui.frame(surface, nowMs));
    nowMs += 350.0;
    CHECK_FALSE(gui.frame(surface, nowMs));
    CHECK(gui.idle());
}


TEST_CASE("SSOT: Feeds::poll + UiSync silence muted/zero-volume racks despite residual feed peak", "[app][gui][feeds][ssot]")
{
    auto proj = model::newProject();
    proj->scenes[0].bus.volume = 0;   // zero volume -> silence
    proj->scenes[0].bus.mute = false;
    proj->scenes[1].bus.volume = 100;
    proj->scenes[1].bus.mute = true;  // muted -> silence

    engine::UiFeed feed {};
    feed.scene = 0;
    feed.pattern = 0;
    feed.playing = true;
    // residual non-zero peaks / GR that must be silenced
    feed.rackPeak[0][0] = 0.9f;
    feed.rackPeak[0][1] = 0.8f;
    feed.rackGrDb[0] = -3.0f;
    feed.rackPeak[1][0] = 0.7f;
    feed.rackPeak[1][1] = 0.6f;
    feed.rackGrDb[1] = -5.0f;

    gui::UiState st;
    app::fillUiState(st, *proj, &feed, nullptr, nullptr, 1);

    // UiSync silences rack peak (-120 dB) and GR (0.0 dB) for muted / zero-volume racks.
    CHECK(st.racks[0].levelDb == Catch::Approx(-120.0f));
    CHECK(st.racks[0].peakDb == Catch::Approx(-120.0f));
    CHECK(st.racks[0].grDb == Catch::Approx(0.0f));
    CHECK(st.racks[1].levelDb == Catch::Approx(-120.0f));
    CHECK(st.racks[1].peakDb == Catch::Approx(-120.0f));
    CHECK(st.racks[1].grDb == Catch::Approx(0.0f));

    // Feeds::poll silences too, even with residual non-zero feed peak.
    gui::EngineFeeds feeds;
    app::supplyFeeds(feeds, feed);
    feeds.poll(100.0, &st);
    CHECK(feeds.rack(1).db[0] == Catch::Approx(-120.0f).margin(0.01f));
    CHECK(feeds.rack(1).db[1] == Catch::Approx(-120.0f).margin(0.01f));
    CHECK(feeds.rack(1).peakDb[0] == Catch::Approx(-120.0f).margin(0.01f));
    CHECK(feeds.rackGrDb(1) == Catch::Approx(0.0f).margin(0.01f));
    CHECK(feeds.rack(2).db[0] == Catch::Approx(-120.0f).margin(0.01f));
    CHECK(feeds.rackGrDb(2) == Catch::Approx(0.0f).margin(0.01f));
    CHECK(feeds.rackPeakHoldDb(1) == Catch::Approx(-120.0f).margin(0.01f));
    CHECK(feeds.rackPeakHoldDb(2) == Catch::Approx(-120.0f).margin(0.01f));
}
TEST_CASE("fillUiState: dirty projects strictly from CommandBus across edit -> checkpoint -> undo", "[app][uisync][dirty]")
{
    edit::CommandBus bus;
    gui::UiState st;

    app::fillUiState(st, bus.project(), nullptr, nullptr, nullptr, bus.revision(), &bus);
    CHECK_FALSE(st.dirty);
    CHECK_FALSE(bus.dirty());

    const edit::StepAt at {base::SceneIndex {0}, base::PatternIndex {0}, base::TrackIndex {0}, 0};
    model::StepCell cell;
    cell.trig = model::Trig::Full;
    cell.velocity = 100;
    REQUIRE(bus.execute(std::make_unique<edit::SetStepCell>(at, cell, edit::Coalesce::No)));
    app::fillUiState(st, bus.project(), nullptr, nullptr, nullptr, bus.revision(), &bus);
    CHECK(st.dirty);
    CHECK(bus.dirty());

    bus.checkpoint();
    app::fillUiState(st, bus.project(), nullptr, nullptr, nullptr, bus.revision(), &bus);
    CHECK_FALSE(st.dirty);
    CHECK_FALSE(bus.dirty());

    REQUIRE(bus.undo());
    app::fillUiState(st, bus.project(), nullptr, nullptr, nullptr, bus.revision(), &bus);
    CHECK(st.dirty);
    CHECK(bus.dirty());
}

TEST_CASE("fillUiState: tracks[i].muted matches domain::effectiveTrackMuted during Solo transitions", "[app][uisync][solo]")
{
    model::Project p;
    p.scenes[0].tracks[0].mute = true;
    p.scenes[0].tracks[1].solo = true; // anySolo true

    gui::UiState st;
    app::fillUiState(st, p, nullptr);
    // anySolo true: muted track stays muted, soloed track audible, all others muted by solo.
    CHECK(st.tracks[0].muted);
    CHECK_FALSE(st.tracks[1].muted);
    CHECK(st.tracks[2].muted);
    CHECK(st.tracks[3].muted);
    CHECK(st.tracks[4].muted);
    CHECK(st.tracks[5].muted);
    CHECK(st.tracks[6].muted);
    CHECK(st.tracks[7].muted);
    CHECK(st.tracks[8].muted);
    CHECK(st.tracks[9].muted);
    CHECK(st.tracks[10].muted);
    CHECK(st.tracks[11].muted);
    CHECK(st.tracks[12].muted);
    CHECK(st.tracks[13].muted);
    CHECK(st.tracks[14].muted);
    CHECK(st.tracks[15].muted);

    // Solo transition: clear the solo -> anySolo false.
    p.scenes[0].tracks[1].solo = false;
    app::fillUiState(st, p, nullptr);
    CHECK(st.tracks[0].muted);
    CHECK_FALSE(st.tracks[1].muted);
    CHECK_FALSE(st.tracks[2].muted);
    CHECK_FALSE(st.tracks[3].muted);
    CHECK_FALSE(st.tracks[4].muted);
    CHECK_FALSE(st.tracks[5].muted);
    CHECK_FALSE(st.tracks[6].muted);
    CHECK_FALSE(st.tracks[7].muted);
    CHECK_FALSE(st.tracks[8].muted);
    CHECK_FALSE(st.tracks[9].muted);
    CHECK_FALSE(st.tracks[10].muted);
    CHECK_FALSE(st.tracks[11].muted);
    CHECK_FALSE(st.tracks[12].muted);
    CHECK_FALSE(st.tracks[13].muted);
    CHECK_FALSE(st.tracks[14].muted);
    CHECK_FALSE(st.tracks[15].muted);
}

TEST_CASE("PR-1: UiFeed (sleepingRacksMask, busSleepMask) -> UiSync -> UiState -> StatusRow SLP badge",
          "[app][uisync][pr1][idle-sleep]")
{
    edit::CommandBus bus;
    app::GuiHost gui {bus, nullptr, ""};
    const auto hasSlpText = [](const gui::DrawList& dl) {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "SLP")
                return true;
        return false;
    };

    // 1. Default (null feed): sleeping masks 0, StatusRow does NOT render "SLP".
    {
        auto& st = gui.shell().state();
        app::fillUiState(st, bus.project(), nullptr);
        CHECK(st.sleepingRacksMask == 0u);
        CHECK(st.busSleepMask == 0u);
        gui::DrawList dl;
        gui.shell().frame(dl, 1000.0);
        CHECK_FALSE(hasSlpText(dl));
    }

    // 2. Partial rack sleep (only 1 of 2 active racks sleeping, master awake): "SLP" stays hidden.
    {
        engine::UiFeed feed {};
        feed.activeRacksMask = 0x0003u;
        feed.sleepingRacksMask = 0x0001u;
        feed.busSleepMask = 0x06u; // sendA + sendB sleeping, master (bit 0) awake
        auto& st = gui.shell().state();
        app::fillUiState(st, bus.project(), &feed);
        CHECK(st.activeRacksMask == 0x0003u);
        CHECK(st.sleepingRacksMask == 0x0001u);
        CHECK(st.busSleepMask == 0x06u);
        gui::DrawList dl;
        gui.shell().frame(dl, 1100.0);
        CHECK_FALSE(hasSlpText(dl));
    }

    // 3. Master bus sleeping (busSleepMask bit 0 set): StatusRow renders "SLP".
    {
        engine::UiFeed feed {};
        feed.activeRacksMask = 0x0003u;
        feed.sleepingRacksMask = 0x0000u;
        feed.busSleepMask = 0x01u;
        auto& st = gui.shell().state();
        app::fillUiState(st, bus.project(), &feed);
        CHECK(st.busSleepMask == 0x01u);
        gui::DrawList dl;
        gui.shell().frame(dl, 1200.0);
        CHECK(hasSlpText(dl));
    }

    // 4. All active racks sleeping (even with busSleepMask == 0): StatusRow renders "SLP".
    {
        engine::UiFeed feed {};
        feed.activeRacksMask = 0x0005u;
        feed.sleepingRacksMask = 0x0005u;
        feed.busSleepMask = 0x00u;
        auto& st = gui.shell().state();
        app::fillUiState(st, bus.project(), &feed);
        CHECK(st.sleepingRacksMask == 0x0005u);
        gui::DrawList dl;
        gui.shell().frame(dl, 1300.0);
        CHECK(hasSlpText(dl));
    }
}
