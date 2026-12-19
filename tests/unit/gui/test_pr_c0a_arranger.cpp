// PR-C0a: ArrangerScreen knobs 1..4 bind their own arrangement.row.* specs (no external ParamSource) and turning
// them through Shell::turnEncoder dispatches arranger.edit / arranger.append and marks the shell dirty.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/screens/Screens.h"
#include "gui/screens/arranger/ArrangerColumns.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

class SimpleParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr; // arrangement.row.* is deliberately unknown here: the screen owns those specs (UI-P1-01)
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(scope);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        vals_[{std::string(key), scope}] = v;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct ArrangerRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SimpleParamSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;
    std::vector<std::string> commands;
    std::vector<gui::screens::ArrangerRow> rows; // non-empty: the view the screen edits
    gui::screens::ArrangerView view {};

    explicit ArrangerRig(std::vector<gui::screens::ArrangerRow> withRows = {})
        : rows(std::move(withRows))
    {
        view.rows = rows;
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.commands = [this](const gui::UiCommand& c) {
            commands.emplace_back(c.id);
            return true;
        };
        cfg.views = [this](std::string_view name) -> const void* { return name == "arranger" ? &view : nullptr; };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    void frame()
    {
        now += 500.0;
        dl.clear();
        shell->frame(dl, now);
    }

    void turn(int knob1Based, int detents)
    {
        hal::ControlEvent ev {};
        ev.kind = Kind::Turn;
        ev.control = static_cast<hal::Control>(static_cast<int>(hal::Control::Knob1) + (knob1Based - 1));
        ev.value = detents;
        shell->dispatch(ev, now);
    }
};

// Every knob 1..4 must be bound (the StripOwner::stripSpec fix) and dispatch one of the arranger edit commands.
void checkKnobsDispatch(ArrangerRig& rig, std::string_view wantCommand)
{
    for (int k = 0; k < 4; ++k)
        REQUIRE(rig.shell->strip().model().columns[static_cast<std::size_t>(k)].spec != nullptr);

    for (int k = 1; k <= 4; ++k)
    {
        INFO("knob " << k);
        rig.commands.clear();
        rig.turn(k, 1);
        rig.frame();
        REQUIRE_FALSE(rig.commands.empty());
        bool saw = false;
        for (const auto& c : rig.commands)
            if (c == wantCommand)
                saw = true;
        CHECK(saw);
        CHECK(rig.shell->dirty(rig.now));
    }
}
} // namespace

TEST_CASE("PR-C0a: ArrangerScreen stripSpec serves valid arrangement.row.* specs with no external ParamSource",
          "[gui][pr-c0a][arranger][spec]")
{
    struct RowSpec
    {
        std::string_view key;
        std::string_view label;
        gui::ColumnSpec::Kind kind;
    };
    const RowSpec kRowColumns[] = {
        {"arrangement.row.scene", "SCENE", gui::ColumnSpec::Kind::Integer},
        {"arrangement.row.pattern", "PATTERN", gui::ColumnSpec::Kind::Integer},
        {"arrangement.row.repeat", "REPEAT", gui::ColumnSpec::Kind::Integer},
        {"arrangement.row.bpm", "BPM", gui::ColumnSpec::Kind::Continuous},
    };
    // A ParamSource without the arranger area never serves these keys: the specs come from the body alone.
    ArrangerRig rig; // no registerAreas, no LocalColumns fixture
    for (const auto& r : kRowColumns)
    {
        INFO(r.key);
        // The screen's own table (ArrangerColumns.h) — not the app's ParamSource catalogue.
        const auto* own = gui::screens::arrangerColumn(r.key);
        REQUIRE(own != nullptr);
        CHECK(own->label == r.label);
        CHECK(own->kind == r.kind);
        CHECK(own->minValue < own->maxValue);
        CHECK(own->format != nullptr);
        CHECK(rig.values.spec(r.key) == nullptr);
    }
    CHECK(gui::screens::arrangerColumn("arrangement.row.nope") == nullptr);
    CHECK(gui::screens::arrangerDefault("arrangement.row.repeat") == 1.0f);
    CHECK(gui::screens::arrangerDefault("arrangement.row.scene") == 0.0f);
}

// Runs before the append case when the whole binary runs in one process: the focused row is remembered in a
// process-wide static (ArrangerScreen.cpp), so this case must inherit focus 0 (fresh process per ctest entry).
TEST_CASE("PR-C0a: knobs 1..4 turn on a focused row dispatch arranger.edit and dirty the shell",
          "[gui][pr-c0a][arranger][edit]")
{
    std::vector<gui::screens::ArrangerRow> rows(2);
    rows[0] = {2, 3, 2, 0.0f, 32, 0};
    rows[1] = {4, 5, 1, 128.0f, 16, 0};
    ArrangerRig rig(std::move(rows));
    REQUIRE(rig.shell->open("arranger"));
    rig.frame();
    rig.frame();

    // Focus starts on row 0: every knob edits that row (stepped SCENE / PATTERN / REPEAT and BPM's law).
    checkKnobsDispatch(rig, "arranger.edit");
}

TEST_CASE("PR-C0a: knobs 1..4 turn at END OF ARRANGEMENT dispatch arranger.append and dirty the shell",
          "[gui][pr-c0a][arranger][append]")
{
    ArrangerRig rig; // empty arrangement: END OF ARRANGEMENT
    REQUIRE(rig.shell->open("arranger"));
    rig.frame();
    rig.frame();

    // Without the StripOwner::stripSpec fix the knobs stay unbound (spec == nullptr) and never dispatch.
    checkKnobsDispatch(rig, "arranger.append");
}
