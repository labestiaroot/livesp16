// The application's GUI glue: the UTILITY settings store (defaults, persistence, unknown keys), the ParamSource over the
// command bus (catalogue reads, undoable writes, the settings fallback) and the HOME summaries from the model.
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/SettingsValues.h"
#include "app/UiSync.h"

#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "model/Project.h"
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
