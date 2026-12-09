// PR-D2 SPEC-D2-21 & SPEC-D2-22 (+ Sequence / Motion / RenderAudio Two-Layer / BpmQuantize):
// Playback OverviewStrip exact h=44 lpx, Left Rail exact w=160 lpx, restored top stock edit bar
// (TRIM/NORM/FADE IN/FADE OUT/REV) + ZoomGauge, Sequence/Motion zero touch BAR1..4 buttons + physical Bar1..4,
// RenderAudio FolderTabs [RACKS | TRACKS], and BpmQuantize QUANTIZE hero prominence.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/widgets/WaveformEditor.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

class PlaybackParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override { vals_[{std::string(key), scope}] = v; }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};
} // namespace

TEST_CASE("SPEC-D2-21 & SPEC-D2-22: Playback OverviewStrip h=44 lpx, Left Rail w=160 lpx, stock edit bar & ZoomGauge",
          "[gui][prd2][spec-d2-21][spec-d2-22]")
{
    REQUIRE(gui::WaveformEditor::kOverview.h == 44.0f);
    REQUIRE(L::overviewH == 44.0f);
    REQUIRE(L::railW == 160.0f);
    REQUIRE(L::bodyRects(gui::BodyTemplate::RailContent).rail.w == 160.0f);
    REQUIRE(L::onGrid(gui::WaveformEditor::kPlaybackEditor));
    REQUIRE(L::onGrid(gui::WaveformEditor::kPlaybackZoomRail));
    REQUIRE(L::onGrid(gui::WaveformEditor::kOverview));

    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    PlaybackParamSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::screens::SequenceView seqView;
    seqView.length = 64;
    gui::screens::MotionView motView;
    motView.length = 64;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.views = [&](std::string_view key) -> const void* {
        if (key == "sequence")
            return &seqView;
        if (key == "motion")
            return &motView;
        return nullptr;
    };
    gui::Shell shell(std::move(cfg));

    gui::DrawList dl;
    double now = 5000.0;
    auto frame = [&] {
        now += 500.0;
        dl.clear();
        shell.frame(dl, now);
    };
    auto hasText = [&](std::string_view t) {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    };

    REQUIRE(shell.open("track.playback"));
    frame();
    frame(); // settle initial open transition
    for (const std::string_view label : {"TRIM", "NORM", "FADE IN", "FADE OUT", "REV"})
        CHECK(hasText(label));
    // Verify OverviewStrip background fill drawn with exact h=44 lpx.
    bool sawOverview44 = false;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.x == gui::WaveformEditor::kOverview.x &&
            c.rect.y == gui::WaveformEditor::kOverview.y && c.rect.h == 44.0f)
            sawOverview44 = true;
    CHECK(sawOverview44);
    // Verify Left Rail buttons drawn with exact w=160 lpx at x=16.
    bool sawRail160 = false;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill && c.rect.x == 16.0f && c.rect.w == 160.0f && c.rect.y >= L::contentTop)
            sawRail160 = true;
    CHECK(sawRail160);
}

TEST_CASE("PR-D2 Sequence/Motion (zero touch BAR1..4, physical Bar1..4, FOLLOW), RenderAudio FolderTabs & BpmQuantize hero",
          "[gui][prd2][sequence][motion][render][bpm]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    PlaybackParamSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::screens::SequenceView seqView;
    seqView.length = 64;
    gui::screens::MotionView motView;
    motView.length = 64;
    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.views = [&](std::string_view key) -> const void* {
        if (key == "sequence")
            return &seqView;
        if (key == "motion")
            return &motView;
        return nullptr;
    };
    gui::Shell shell(std::move(cfg));

    gui::DrawList dl;
    double now = 5000.0;
    auto frame = [&] {
        now += 500.0;
        dl.clear();
        shell.frame(dl, now);
    };
    auto hasText = [&](std::string_view t) {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == t)
                return true;
        return false;
    };

    // 1. Sequence: zero touch BAR 1..BAR 4 buttons; passive BAR x/y readout + physical Bar3 switches bar; FOLLOW ON badge.
    values.set("pattern.length", shell.state().trackScope(), 64.0f);
    REQUIRE(shell.open("track.sequence"));
    shell.state().sequenceFollow = false;
    frame();
    CHECK_FALSE(hasText("BAR 1"));
    CHECK_FALSE(hasText("BAR 2"));
    CHECK_FALSE(hasText("BAR 3"));
    CHECK_FALSE(hasText("BAR 4"));
    CHECK(hasText("BAR 1/4"));
    CHECK_FALSE(hasText("FOLLOW ON"));

    shell.dispatch({Kind::Press, hal::Control::Bar3, 100}, now);
    frame();
    CHECK(shell.state().shownBar == 2);
    CHECK(hasText("BAR 3/4"));

    shell.state().sequenceFollow = true;
    frame();
    CHECK(hasText("FOLLOW ON"));

    // 2. Motion: compact 40 lpx top toolbar with passive BAR readout, physical Bar2 switches bar.
    REQUIRE(shell.open("track.motion"));
    frame();
    CHECK(hasText("BAR 3/4"));
    shell.dispatch({Kind::Press, hal::Control::Bar2, 100}, now);
    frame();
    CHECK(shell.state().shownBar == 1);
    CHECK(hasText("BAR 2/4"));

    // 3. RenderAudio: Two-Layer FolderTabs [RACKS | TRACKS] present.
    REQUIRE(shell.open("project.renderAudio"));
    frame();
    CHECK(hasText("RACKS"));
    CHECK(hasText("TRACKS"));

    // 4. BpmQuantize: QUANTIZE hero block + RECORD STEP GRID present.
    REQUIRE(shell.open("bpmQuantize"));
    frame();
    CHECK(hasText("QUANTIZE"));
    CHECK(hasText("RECORD STEP GRID"));
}
