// PLAYBACK against v1's frame (tests/snapshot/v1/track_playback.dl): track 1 (Kick_01) with no sample overview — the
// empty editor, overview and zoom gauge, the rail and the PLAYBACK strip with v1's defaults.
#include "snapshot/Screens.h"

#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/widgets/SettingPopup.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

TEST_CASE("snapshot.track_playback: PLAYBACK is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::v1PlaybackDefaults(fx);
    snapshot::checkScreen(fx, "track.playback", "track_playback");
}

namespace
{
struct PlaybackUiFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::SampleViews sampleViews;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    PlaybackUiFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        views["samples"] = &sampleViews;
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &snapshot::measure;
        cfg.commands = [this](const gui::UiCommand& c) {
            sent.push_back(std::string(c.id) + " " + std::to_string(c.a) + " " + std::to_string(c.b) + " " +
                           std::to_string(c.c));
            return true;
        };
        cfg.views = [this](std::string_view n) -> const void* {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        snapshot::homeTracks(shell->state());
        settle();
    }
    ~PlaybackUiFixture() { shell.reset(); }
    PlaybackUiFixture(const PlaybackUiFixture&) = delete;
    PlaybackUiFixture& operator= (const PlaybackUiFixture&) = delete;

    void settle()
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000;
            dl.clear();
            shell->frame(dl, now);
        }
    }
    void tap(float x, float y)
    {
        const auto lx = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        const auto ly = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kDown, 0, 0, lx, ly},
                        ++now);
        shell->dispatch({hal::ControlEvent::Kind::Touch, hal::Control::Screen, gui::touch::kUp, 0, 0, lx, ly}, ++now);
        settle();
    }
    bool drewText(std::string_view t) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    }
    bool hasCmd(std::string_view s) const { return std::find(sent.begin(), sent.end(), s) != sent.end(); }
};
} // namespace

TEST_CASE("track.playback: edit pills are conditional on loaded sample, route sample.*, and SHIFT+rail opens sampleEdit",
          "[gui][playback][c26]")
{
    PlaybackUiFixture fx;
    REQUIRE(fx.shell->open("track.playback"));
    fx.settle();

    // PR-D2 Lote 4+: restored stock top edit bar (TRIM / NORM / FADE IN / FADE OUT / REV) at editBarRect(i)
    // = {192 + 216*i, 128, 208, 40} (cy=148) renders disabled when frames == 0 and ignores all taps.
    for (const std::string_view label : {"TRIM", "NORM", "FADE IN", "FADE OUT", "REV"})
        CHECK(fx.drewText(label));
    for (int i = 0; i < 5; ++i)
        fx.tap(192.0f + 216.0f * static_cast<float>(i) + 104.0f, 148.0f);
    CHECK(fx.sent.empty());

    // Attach a non-empty WaveOverview on track 1.
    std::array<float, 16> mins {}, maxs {};
    mins.fill(-0.5f);
    maxs.fill(0.5f);
    const std::array<gui::WaveOverview::Level, 1> levels {{{mins.data(), maxs.data(), 16, 64.0}}};
    gui::WaveOverview ov;
    ov.levels = levels;
    ov.frames = 1024;
    fx.sampleViews.tracks[0].overview = &ov;
    fx.sampleViews.tracks[0].frames = 1024;
    fx.settle();

    for (const std::string_view label : {"TRIM", "NORM", "FADE IN", "FADE OUT", "REV"})
        CHECK(fx.drewText(label));

    // Restored stock edit bar button centres (y = 148): TRIM (296), NORM (512), FADE IN (728), FADE OUT (944), REV (1160).
    fx.tap(296, 148);
    CHECK(fx.hasCmd("sample.trim 0 0 0"));
    fx.tap(512, 148);
    CHECK(fx.hasCmd("sample.normalize 0 0 0"));
    fx.tap(728, 148);
    CHECK(fx.hasCmd("sample.fadeIn 0 0 0"));
    fx.tap(944, 148);
    CHECK(fx.hasCmd("sample.fadeOut 0 0 0"));
    fx.tap(1160, 148);
    CHECK(fx.hasCmd("sample.reverse 0 0 0"));

    // SHIFT + rail item 2 (REVERSE) opens playback.sampleEdit popup.
    const auto r2 = gui::layout::railItem(2);
    fx.shell->state().shift = true;
    fx.tap(r2.x + r2.w / 2, r2.y + r2.h / 2);
    fx.shell->state().shift = false;
    fx.settle();
    REQUIRE(fx.shell->popupDepth() == 1);
    CHECK(dynamic_cast<gui::SettingPopup*>(fx.shell->topPopup()) != nullptr);
}
