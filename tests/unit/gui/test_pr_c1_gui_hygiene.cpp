// PR-C1 forensic QA (tests-only): the gui-core half of the GUI/Surface hygiene commit.
//   1. Navigator::Memory LRU eviction (BL-W8-02): filling past kMaxMemory drops the least-recently-used route,
//      never the newest one, and re-remembering a route refreshes it instead of growing the table.
//   2. ContextBar::Position (DD-P1-07): BAR:BEAT:STEP is a display region, never a clickable button: a touch on
//      slot D produces no pressed feedback and no navigation, while slot B does.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Navigator.h"
#include "gui/core/ScreenSpec.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/widgets/ContextBar.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
class SimpleParamSource final : public gui::ParamSource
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
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(scope);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override { vals_[{std::string(key), scope}] = v; }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct ShellRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    SimpleParamSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    ShellRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.values = &values;
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    void frame()
    {
        now += 500.0;
        dl.clear();
        shell->frame(dl, now);
    }
};

// Canvas lpx → the 800 × 480 touch point the event carries (gui/core/Touch.h).
hal::ControlEvent touchDownAt(float canvasX, float canvasY)
{
    hal::ControlEvent e;
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = gui::touch::kDown;
    e.x = static_cast<std::int16_t>(std::lround(canvasX / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(canvasY / gui::touch::kToCanvas));
    return e;
}
} // namespace

TEST_CASE("pr_c1: Navigator Memory is a bounded LRU: the oldest route is evicted, the newest is kept",
          "[pr_c1][gui][navigator][lru]")
{
    CHECK(gui::Navigator::kMaxMemory == 64);

    gui::ScreenRegistry screens;
    gui::ScreenSpec home {};
    home.id = "home";
    home.title = "HOME";
    screens.add(home);

    constexpr int kTotal = static_cast<int>(gui::Navigator::kMaxMemory) + 6; // 70 distinct routes
    std::vector<std::string> ids;
    ids.reserve(static_cast<std::size_t>(kTotal)); // the ScreenSpecs keep string_views into these
    for (int i = 0; i < kTotal; ++i)
    {
        ids.push_back("route." + std::to_string(i));
        gui::ScreenSpec s {};
        s.id = ids.back();
        s.title = ids.back();
        s.parent = "home";
        screens.add(s);
    }

    gui::Navigator nav(screens);
    REQUIRE(nav.current().id == "home");

    // Exactly kMaxMemory routes: nothing evicted yet.
    for (int i = 0; i < static_cast<int>(gui::Navigator::kMaxMemory); ++i)
    {
        REQUIRE(nav.open(ids[static_cast<std::size_t>(i)]));
        nav.rememberFocus(i * 10);
    }
    CHECK(nav.focusOf(ids[0]) == 0);
    CHECK(nav.focusOf(ids[63]) == 630);

    // The 65th route evicts the least-recently-used one (route 0) and keeps the newest.
    REQUIRE(nav.open(ids[64]));
    nav.rememberFocus(640);
    CHECK(nav.focusOf(ids[0]) == -1);
    CHECK(nav.focusOf(ids[1]) == 10);
    CHECK(nav.focusOf(ids[64]) == 640);

    // Re-remembering an existing route refreshes it to most-recently-used instead of inserting a duplicate.
    REQUIRE(nav.open(ids[1]));
    nav.rememberFocus(999);
    CHECK(nav.focusOf(ids[1]) == 999);

    // The next insert therefore evicts route 2, not the refreshed route 1.
    REQUIRE(nav.open(ids[65]));
    nav.rememberFocus(650);
    CHECK(nav.focusOf(ids[2]) == -1);
    CHECK(nav.focusOf(ids[1]) == 999);
    CHECK(nav.focusOf(ids[65]) == 650);
    for (int i = 3; i <= 64; ++i)
        CHECK(nav.focusOf(ids[static_cast<std::size_t>(i)]) == i * 10);

    // Repeated updates of the current screen never grow or evict anything.
    for (int k = 0; k < 200; ++k)
        nav.rememberFocus(1234);
    CHECK(nav.focusOf(ids[65]) == 1234);
    CHECK(nav.focusOf(ids[3]) == 30);

    REQUIRE(nav.open(ids[66]));
    nav.rememberFocus(660);
    CHECK(nav.focusOf(ids[3]) == -1);       // the next oldest went
    CHECK(nav.focusOf(ids[65]) == 1234);    // the refreshed newest survived
    CHECK(nav.focusOf(ids[66]) == 660);

    // No current screen: remembering is a safe no-op.
    gui::ScreenRegistry empty;
    gui::Navigator none(empty);
    CHECK_FALSE(none.hasCurrent());
    none.rememberFocus(7);
    CHECK(none.focusOf("home") == -1);
}

TEST_CASE("pr_c1: ContextBar Position is display-only: a slot-D touch never becomes a pressed button",
          "[pr_c1][gui][contextbar][position]")
{
    ShellRig rig;
    REQUIRE(rig.shell->open("home"));
    rig.frame();

    namespace L = gui::layout;
    const float dx = L::slotD.x + L::slotD.w / 2;
    const float dy = L::slotD.y + L::slotD.h / 2;
    CHECK(rig.shell->contextBar().hit(dx, dy) == gui::ContextBar::Position);

    rig.shell->dispatch(touchDownAt(dx, dy), rig.now);
    CHECK(rig.shell->contextBar().model().pressed == -1); // no dead-button feedback
    CHECK(rig.shell->navigator().current().id == "home");

    // Contrast: slot B is actionable and records its pressed item.
    const float bx = L::slotB.x + L::slotB.w / 2;
    const float by = L::slotB.y + L::slotB.h / 2;
    CHECK(rig.shell->contextBar().hit(bx, by) == gui::ContextBar::Bpm);
    rig.shell->dispatch(touchDownAt(bx, by), rig.now);
    CHECK(rig.shell->contextBar().model().pressed == gui::ContextBar::Bpm);
}
