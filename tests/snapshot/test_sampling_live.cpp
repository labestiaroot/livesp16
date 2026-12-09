// LIVE SAMPLING against its reference frame (tests/snapshot/v1/sampling_live.dl, v2's own): no sampler (no ring: the
// empty ring view, LAST TAKE with no take, UNLOAD / SAVE disabled), the compact rail with the SOURCE button (LINE IN)
// and the strip with the session defaults (TRACK 1 · LINE IN, 1 BAR, OFF, +0 ms, LIBRARY, MONITOR LEVEL 100). The
// SOURCE button's picker is checked in test_source_popup.cpp.
#include "snapshot/Screens.h"

#include "base/rt/CaptureHub.h"
#include "gui/core/Touch.h"
#include "gui/screens/sampling/SamplingView.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

TEST_CASE("snapshot.sampling_live: LIVE SAMPLING is its reference frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    snapshot::checkScreen(fx, "sampling.live", "sampling_live");
}

namespace
{
struct LiveUiFixture
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::SamplingView sampling;
    std::unique_ptr<base::capture::CaptureHub> hub = std::make_unique<base::capture::CaptureHub>();
    std::map<std::string, const void*, std::less<>> views;
    std::vector<std::string> sent;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000;

    LiveUiFixture()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        sampling.hub = hub.get();
        views["sampling"] = &sampling;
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
    ~LiveUiFixture() { shell.reset(); }
    LiveUiFixture(const LiveUiFixture&) = delete;
    LiveUiFixture& operator= (const LiveUiFixture&) = delete;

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

TEST_CASE("sampling.live: RETRO, OVERDUB, and UNDO xN pills render and route live commands", "[gui][sampling][c30]")
{
    LiveUiFixture fx;
    fx.sampling.liveTrack = 2;
    fx.sampling.liveRetro = true;
    fx.sampling.liveOverdub = true;
    fx.sampling.liveUndoCount = 3;
    fx.hub->status.liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Looping));

    REQUIRE(fx.shell->open("sampling.live"));
    fx.settle();

    CHECK(fx.drewText("RETRO"));
    CHECK(fx.drewText("OVERDUB"));
    CHECK(fx.drewText("UNDO x3"));

    // Tap UNDO x3 pill (PR-D2 RingView right=1212, right=1188, y=172..196 -> cy=184: [1092..1188]).
    fx.tap(1140, 184);
    CHECK(fx.hasCmd("live.undoLayer 0 0 0"));

    // Tap RETRO pill (leftmost: [908..984], cy=184) -> toggles retro off (0).
    fx.tap(946, 184);
    CHECK(fx.hasCmd("live.retro 0 0 0"));

    // Clear liveRetro so canOverdub() is true, then tap OVERDUB pill ([992..1084], cy=184) and press ExtUndo.
    fx.sampling.liveRetro = false;
    fx.settle();
    fx.tap(1038, 184);
    CHECK(fx.hasCmd("live.overdub -1 0 2"));

    fx.sent.clear();
    fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::ExtUndo, 100}, ++fx.now);
    fx.settle();
    CHECK(fx.hasCmd("live.undoLayer 0 0 0"));

    // Shift + Rec routes live.overdub when canOverdub() is true, and live.retro when no live take is active.
    fx.sent.clear();
    fx.shell->state().shift = true;
    fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::Rec, 100}, ++fx.now);
    fx.settle();
    CHECK(fx.hasCmd("live.overdub -1 0 2"));

    fx.sent.clear();
    fx.sampling.liveTrack = -1;
    fx.settle();
    fx.shell->dispatch({hal::ControlEvent::Kind::Press, hal::Control::Rec, 100}, ++fx.now);
    fx.shell->state().shift = false;
    fx.settle();
    CHECK(fx.hasCmd("live.retro 1 0 0"));
}
