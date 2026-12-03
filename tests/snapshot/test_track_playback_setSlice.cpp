// track.playback.setSlice against v1's frame (tests/snapshot/v1/track_playback_setSlice.dl): opened from HOME on track 1 with v1's default data.
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/setslice/SliceView.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

TEST_CASE("snapshot.track_playback_setSlice: v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback.setSlice", "track_playback_setSlice");
}

TEST_CASE("track.playback.setSlice: SHIFT + ADD SLICE routes slice.auto command", "[gui][setslice][c26]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::SampleViews sampleViews;
    gui::screens::SliceView sliceView;
    std::array<float, 16> mins {}, maxs {};
    mins.fill(-0.5f);
    maxs.fill(0.5f);
    const std::array<gui::WaveOverview::Level, 1> levels {{{mins.data(), maxs.data(), 16, 64.0}}};
    gui::WaveOverview ov;
    ov.levels = levels;
    ov.frames = 1024;
    sampleViews.tracks[0].overview = &ov;
    sampleViews.tracks[0].frames = 1024;
    const std::array<std::int64_t, 2> starts {0, 512};
    sliceView.gridCount = 2;
    sliceView.starts = starts;
    sliceView.canAdd = true;

    std::map<std::string, const void*, std::less<>> views;
    views["samples"] = &sampleViews;
    views["slices"] = &sliceView;
    std::vector<std::string> sent;

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.commands = [&sent](const gui::UiCommand& c) {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                       std::to_string(c.c));
        return true;
    };
    cfg.views = [&views](std::string_view n) -> const void* {
        const auto it = views.find(n);
        return it == views.end() ? nullptr : it->second;
    };

    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);
    auto shell = std::make_unique<gui::Shell>(std::move(cfg));
    snapshot::homeTracks(shell->state());
    gui::DrawList dl;
    double now = 10000;
    auto settle = [&]() {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    };
    settle();

    REQUIRE(shell->open("track.playback.setSlice"));
    settle();

    const auto r0 = gui::layout::railItem(0); // ADD SLICE
    const auto lx = static_cast<std::int16_t>(std::lround((r0.x + r0.w / 2) / gui::touch::kToCanvas));
    const auto ly = static_cast<std::int16_t>(std::lround((r0.y + r0.h / 2) / gui::touch::kToCanvas));
    shell->state().shift = true;
    shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, lx, ly}, ++now);
    shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kUp, 0, 0, lx, ly}, ++now);
    shell->state().shift = false;
    settle();

    CHECK(std::find(sent.begin(), sent.end(), "slice.auto 0 0 50") != sent.end());
    shell.reset();
}
