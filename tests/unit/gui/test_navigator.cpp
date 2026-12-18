// PR-1 (PR-UX-MIXER-NAV): Navigator visited-history stack for BACK, orthogonal breadcrumb/path (ScreenSpec::parent),
// home() stack clearing, deduplication / anti-cycle, parent fallback on empty history, popup-first dismissal,
// and kMaxHistory overflow boundary fuzzing.
#include "gui/core/Navigator.h"
#include "gui/core/ScreenSpec.h"
#include "gui/screens/Screens.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace
{
class SpyPresenter final : public gui::PopupPresenter
{
public:
    bool present(std::string_view popupId) override
    {
        if (popupId == "test.popup" || popupId == "test.popup2")
        {
            stack.push_back(std::string(popupId));
            return true;
        }
        return false;
    }
    bool popupOpen() const override { return ! stack.empty(); }
    void dismissTop() override
    {
        ++dismissTopCalls;
        if (! stack.empty())
            stack.pop_back();
    }
    void dismissAll() override
    {
        ++dismissAllCalls;
        stack.clear();
    }

    std::vector<std::string> stack;
    int dismissTopCalls = 0;
    int dismissAllCalls = 0;
};

std::vector<std::string_view> toVec(std::span<const std::string_view> s)
{
    return {s.begin(), s.end()};
}
} // namespace

TEST_CASE("Navigator: multi-screen open and back() pops visited history screen by screen", "[gui][navigator][pr1]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);

    gui::Navigator nav(screens);
    REQUIRE(nav.open("home"));
    CHECK(nav.current().id == "home");
    CHECK(nav.history().empty());

    REQUIRE(nav.open("mixer"));
    CHECK(nav.current().id == "mixer");
    CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home"});

    REQUIRE(nav.open("track.menu"));
    CHECK(nav.current().id == "track.menu");
    CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home", "mixer"});

    REQUIRE(nav.open("utility"));
    CHECK(nav.current().id == "utility");
    CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home", "mixer", "track.menu"});

    // breadcrumb() and path() remain strictly orthogonal (ScreenSpec::parent chain, NOT visited history).
    CHECK(toVec(nav.path()) == std::vector<std::string_view> {"home", "utility"});
    CHECK(toVec(nav.breadcrumb()) == std::vector<std::string_view> {"HOME", "UTILITY"});

    // BACK pops visited history step by step: utility -> track.menu -> mixer -> home.
    nav.back();
    CHECK(nav.current().id == "track.menu");
    CHECK(nav.lastDirection() == -1);
    CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home", "mixer"});

    nav.back();
    CHECK(nav.current().id == "mixer");
    CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home"});

    nav.back();
    CHECK(nav.current().id == "home");
    CHECK(nav.history().empty());

    // Extra BACK on root is a safe no-op.
    const auto changesAtHome = nav.changes();
    nav.back();
    CHECK(nav.current().id == "home");
    CHECK(nav.changes() == changesAtHome);
}

TEST_CASE("Navigator: home() clears history stack and dismisses all popups", "[gui][navigator][pr1]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);

    gui::Navigator nav(screens);
    SpyPresenter presenter;
    nav.setPresenter(&presenter);

    REQUIRE(nav.open("home"));
    REQUIRE(nav.open("mixer"));
    REQUIRE(nav.open("track.menu"));
    REQUIRE(nav.open("test.popup"));
    REQUIRE(presenter.popupOpen());
    REQUIRE(nav.history().size() == 2);

    nav.home();
    CHECK(nav.current().id == "home");
    CHECK(nav.history().empty());
    CHECK_FALSE(presenter.popupOpen());
    CHECK(presenter.dismissAllCalls >= 1);
}

TEST_CASE("Navigator: deduplication, anti-cycle, and parent fallback when history is empty", "[gui][navigator][pr1]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);

    // 1. Consecutive duplicate open and A -> B -> A cycle produce zero duplicate/cyclic loops.
    {
        gui::Navigator nav(screens);
        REQUIRE(nav.open("home"));
        REQUIRE(nav.open("mixer"));
        REQUIRE(nav.open("mixer")); // consecutive duplicate
        CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home"});

        REQUIRE(nav.open("utility"));
        CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home", "mixer"});

        // Re-opening "mixer" erases prior "mixer" from history and pushes "utility" — no A<->B ping-pong cycle.
        REQUIRE(nav.open("mixer"));
        CHECK(nav.current().id == "mixer");
        CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home", "utility"});

        nav.back();
        CHECK(nav.current().id == "utility");
        nav.back();
        CHECK(nav.current().id == "home");
        CHECK(nav.history().empty());

        // Opening root ("home") explicitly also resets history.
        REQUIRE(nav.open("mixer"));
        REQUIRE(nav.open("utility"));
        REQUIRE_FALSE(nav.history().empty());
        REQUIRE(nav.open("home"));
        CHECK(nav.current().id == "home");
        CHECK(nav.history().empty());
    }

    // 2. Parent fallback when history is empty: registry without auto-selected "home" starts with current_ == nullptr,
    //    so opening a deep leaf leaves history empty and back() walks ScreenSpec::parent all the way to root.
    {
        gui::ScreenRegistry custom;
        gui::ScreenSpec r {};
        r.id = "root";
        r.title = "ROOT";
        custom.add(r);
        gui::ScreenSpec mid {};
        mid.id = "mid";
        mid.title = "MID";
        mid.parent = "root";
        custom.add(mid);
        gui::ScreenSpec leaf {};
        leaf.id = "leaf";
        leaf.title = "LEAF";
        leaf.parent = "mid";
        custom.add(leaf);

        gui::Navigator nav(custom);
        REQUIRE_FALSE(nav.hasCurrent());
        REQUIRE(nav.open("leaf"));
        CHECK(nav.current().id == "leaf");
        CHECK(nav.history().empty());
        CHECK(toVec(nav.path()) == std::vector<std::string_view> {"root", "mid", "leaf"});

        nav.back();
        CHECK(nav.current().id == "mid");
        nav.back();
        CHECK(nav.current().id == "root");
        nav.back();
        CHECK(nav.current().id == "root");
    }

    // 3. Unknown / empty screen IDs fail cleanly without altering current() or history().
    {
        gui::Navigator nav(screens);
        REQUIRE(nav.open("home"));
        REQUIRE(nav.open("mixer"));
        const auto histBefore = toVec(nav.history());
        CHECK_FALSE(nav.open(""));
        CHECK_FALSE(nav.open("no.such.screen"));
        CHECK(nav.current().id == "mixer");
        CHECK(toVec(nav.history()) == histBefore);
    }
}

TEST_CASE("Navigator: back() dismisses top popup before popping screen history", "[gui][navigator][pr1]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::screens::registerAll(screens, bodies);

    gui::Navigator nav(screens);
    SpyPresenter presenter;
    nav.setPresenter(&presenter);

    REQUIRE(nav.open("home"));
    REQUIRE(nav.open("mixer"));
    REQUIRE(nav.open("utility"));
    REQUIRE(nav.open("test.popup"));
    REQUIRE(nav.open("test.popup2"));
    REQUIRE(presenter.stack.size() == 2);
    REQUIRE(toVec(nav.history()) == std::vector<std::string_view> {"home", "mixer"});

    // First BACK closes test.popup2, screen stays utility and history stays intact.
    nav.back();
    CHECK(presenter.stack.size() == 1);
    CHECK(nav.current().id == "utility");
    CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home", "mixer"});

    // Second BACK closes test.popup, screen still stays utility.
    nav.back();
    CHECK_FALSE(presenter.popupOpen());
    CHECK(nav.current().id == "utility");
    CHECK(toVec(nav.history()) == std::vector<std::string_view> {"home", "mixer"});

    // Third BACK pops screen history to mixer, fourth BACK pops to home.
    nav.back();
    CHECK(nav.current().id == "mixer");
    nav.back();
    CHECK(nav.current().id == "home");
    CHECK(nav.history().empty());
}

TEST_CASE("Navigator: kMaxHistory overflow drops oldest entries safely without crashing", "[gui][navigator][pr1][fuzz]")
{
    gui::ScreenRegistry screens;
    gui::ScreenSpec root {};
    root.id = "home";
    root.title = "HOME";
    screens.add(root);

    constexpr std::size_t kTotal = gui::Navigator::kMaxHistory + 12;
    std::vector<std::string> ids;
    ids.reserve(kTotal);
    for (std::size_t i = 0; i < kTotal; ++i)
        ids.push_back("s" + std::to_string(i));
    for (std::size_t i = 0; i < kTotal; ++i)
    {
        gui::ScreenSpec sp {};
        sp.id = ids[i];
        sp.title = ids[i];
        sp.parent = "home";
        screens.add(sp);
    }

    gui::Navigator nav(screens);
    REQUIRE(nav.open("home"));
    for (std::size_t i = 0; i < kTotal; ++i)
        REQUIRE(nav.open(ids[i]));

    CHECK(nav.current().id == ids.back());
    CHECK(nav.history().size() == gui::Navigator::kMaxHistory);
    // Most recent history entry is the screen opened immediately before ids.back().
    CHECK(nav.history().back() == ids[kTotal - 2]);

    // Back traverses the full bounded history cleanly and falls back to parent "home".
    for (std::size_t step = 0; step < gui::Navigator::kMaxHistory; ++step)
        nav.back();
    CHECK(nav.history().empty());
    nav.back();
    CHECK(nav.current().id == "home");
}
