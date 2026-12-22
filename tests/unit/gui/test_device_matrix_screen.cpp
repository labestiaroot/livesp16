// PR-D2 SPEC-D2-11 & SPEC-D2-12:
// DeviceMatrixScreen (BUSES): 4 FolderTabs (TRACKS, RACKS 1-16, GLOBAL BUSES, OUTPUTS O1 Patchbay),
// POD DeviceMatrixView with FixedText<24> (zero std::string), touch-drag scroll clamping without false tap,
// Pad/Selector row jump, O1 setOutput command, and ZERO dev/debug subtitle text across all 4 tabs.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <type_traits>
#include <vector>

namespace
{
using Kind = hal::ControlEvent::Kind;

class MatrixParamSource final : public gui::ParamSource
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

struct MatrixRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    MatrixParamSource values;
    gui::screens::DeviceMatrixView view{};
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 5000.0;

    MatrixRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);

        view.selectedRack = 0;
        view.activeChains = 3;
        view.maxChains = 64;
        view.totalActiveDevices = 5;
        view.tracks[0][0].occupied = true;
        view.tracks[0][0].name.set("STUDIO EQ");
        view.racks[0][0].occupied = true;
        view.racks[0][0].name.set("CHORUS");
        view.sendA[0].occupied = true;
        view.sendA[0].name.set("DELAY");
        view.master[0].occupied = true;
        view.master[0].name.set("LIMITER");
        view.trackOutputs[2].isThru = true;
        view.changes = 1;

        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.views = [this](std::string_view n) -> const void*
        { return n == "device.matrix" ? static_cast<const void*>(&view) : nullptr; };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        REQUIRE(shell->open("device.matrix"));
        frame();
    }

    void frame()
    {
        now += 500.0;
        dl.clear();
        shell->frame(dl, now);
    }

    void tap(float x, float y)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
        frame();
    }

    void drag(float x, float y0, float y1)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        auto setPt = [&](float cx, float cy)
        {
            e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
            e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        };
        setPt(x, y0);
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
        setPt(x, y1);
        e.value = gui::touch::kDrag;
        shell->dispatch(e, now);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
        frame();
    }

    std::vector<std::string> texts() const
    {
        std::vector<std::string> out;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text)
                out.emplace_back(dl.textOf(c));
        return out;
    }

    bool hasText(std::string_view t) const
    {
        const auto all = texts();
        return std::find(all.begin(), all.end(), t) != all.end();
    }
};
} // namespace

TEST_CASE("SPEC-D2-11: DeviceMatrixView is POD FixedText<24>, 4 tabs + O1 Outputs Patchbay work interactively",
          "[gui][prd2][spec-d2-11]")
{
    // Compile-time zero-heap POD contract: DeviceMatrixSlot & DeviceMatrixView hold FixedText<24>, no std::string.
    static_assert(std::is_trivially_copyable_v<gui::screens::DeviceMatrixSlot>);
    static_assert(std::is_trivially_copyable_v<gui::screens::DeviceMatrixView>);

    MatrixRig rig;
    // Tab 0 [TRACKS] active by default.
    CHECK(rig.shell->state().deviceMatrixTab == 0);
    CHECK(rig.hasText("TRACKS"));
    CHECK(rig.hasText("RACKS 1-16"));
    CHECK(rig.hasText("GLOBAL BUSES"));
    CHECK(rig.hasText("OUTPUTS"));
    CHECK(rig.hasText("STUDIO EQ"));

    // Vertical touch-drag scroll (>= 12 lpx) scrolls TRACKS list cleanly without firing device.matrix.open on TouchUp.
    rig.cmds.clear();
    rig.drag(300.0f, 450.0f, 250.0f);
    CHECK(rig.shell->state().deviceMatrixScroll > 0);
    CHECK(rig.cmds.empty());

    // Overscroll clamps cleanly to >= 0.
    rig.drag(300.0f, 250.0f, 900.0f);
    CHECK(rig.shell->state().deviceMatrixScroll == 0);

    // Hardware Pad 16 jumps to Track 16 and scrolls row 16 into view.
    rig.shell->dispatch({Kind::Press, hal::Control::Pad16, 100}, rig.now);
    rig.frame();
    CHECK(rig.shell->state().selectedTrack == 16);
    CHECK(rig.shell->state().deviceMatrixScroll > 0);

    // Switch through Tabs 1, 2, 3 via FolderTabs header taps (tabW=176, gap=4, y=128..172 -> cy=150).
    rig.tap(16.0f + 180.0f * 1.0f + 88.0f, 150.0f); // Tab 1: RACKS 1-16
    CHECK(rig.shell->state().deviceMatrixTab == 1);
    CHECK(rig.hasText("CHORUS"));

    rig.tap(16.0f + 180.0f * 2.0f + 88.0f, 150.0f); // Tab 2: GLOBAL BUSES
    CHECK(rig.shell->state().deviceMatrixTab == 2);
    CHECK(rig.hasText("DELAY"));
    CHECK(rig.hasText("LIMITER"));
    CHECK(rig.hasText("PROPHET-6 AFS"));

    rig.tap(16.0f + 180.0f * 3.0f + 88.0f, 150.0f); // Tab 3: OUTPUTS (O1 Patchbay)
    CHECK(rig.shell->state().deviceMatrixTab == 3);
    CHECK(rig.hasText("MST"));
    CHECK(rig.hasText("3-4"));
    CHECK(rig.hasText("5-6"));
    CHECK(rig.hasText("7-8"));
    CHECK_FALSE(rig.hasText("M8"));
    CHECK_FALSE(rig.hasText("U1-2"));

    // Tap O1 analog cell (Row 0 = Rack 1, Col 1 = 3-4 -> x=424+208*1+100=732, y=260+12=272) -> emits
    // device.matrix.setOutput.
    rig.cmds.clear();
    rig.tap(732.0f, 272.0f);
    const bool sawSetOut =
        std::any_of(rig.cmds.begin(), rig.cmds.end(), [](const gui::UiCommand& c)
                    { return c.id == "device.matrix.setOutput" && c.a == 0 && c.b == 0 && c.c == 2; });
    CHECK(sawSetOut);
}

TEST_CASE("SPEC-D2-12: Zero dev/debug subtitles or legacy T1-8/T9-16 bank text across all 4 BUSES tabs",
          "[gui][prd2][spec-d2-12]")
{
    MatrixRig rig;
    const std::array<std::string_view, 6> forbidden = {"TOUCH SCROLL", "1-TAP PATCHBAY", "16 RACKS \xC3\x97 4",
                                                       "16 RACKS x 4", "T1-8",           "T9-16"};

    for (int tab = 0; tab < 4; ++tab)
    {
        CAPTURE(tab);
        rig.shell->state().deviceMatrixTab = tab;
        rig.frame();
        const auto drawn = rig.texts();
        REQUIRE_FALSE(drawn.empty());
        for (const auto& t : drawn)
        {
            for (const auto bad : forbidden)
            {
                CAPTURE(t, bad);
                CHECK(t.find(bad) == std::string::npos);
            }
        }
    }
}
