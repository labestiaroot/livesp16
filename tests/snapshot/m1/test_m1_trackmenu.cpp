// TRACK MENU per track type against track-menu-sample / -thru / -midi .svg and the TRACK TYPE popup; focus model
// (open focus, two-tap, BACK returns to the module), step-hold lock badges; HOME → TRACK MENU → PLAYBACK → BACK walk.
#include "tests/snapshot/m1/DemoSample.h"
#include "tests/snapshot/m1/M1Fixture.h"
#include "ui/shell/Layout.h"
#include "ui/widgets/ListPopup.h"
#include "ui/widgets/ModuleCard.h"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <string_view>

using namespace snapshot;
using m1test::M1Fixture;
namespace L = ui::layout;

namespace
{
constexpr ui::RectF kPanel{16, 152, 1248, 456};
constexpr ui::RectF kCards{40, 264, 1200, 168};

struct MenuFixture : M1Fixture
{
    m1test::DemoSample beat{"beat"};
    explicit MenuFixture(int track)
    {
        ui::m1::SampleViews::instance().setProvider(
            [this](int t) { return t == 5 ? beat.view("Beat_120bpm_2bar") : ui::m1::SampleView{}; });
        shell->state().selectedTrack = track;
        REQUIRE(shell->open("track.menu"));
        settle();
    }
    ~MenuFixture() { ui::m1::SampleViews::instance().setProvider({}); }
    // Rotary to the given card slot (from the open focus).
    void focusCard(int slot)
    {
        const auto r = ui::ModuleCard::rect(slot);
        tap(r.x + 92, r.y + 76);
        settle();
    }
};
} // namespace

TEST_CASE("ui.m1.trackMenu: Sample track matches track-menu-sample.svg", "[snapshot][m1]")
{
    Session session;
    MenuFixture f(5);
    f.set("playback.loop", 5, 1);
    f.focusCard(0);
    CHECK(f.shell->stripTab() == "PLAYBACK");
    const auto ours = f.image();
    const auto& mock = m1test::m1mockup("track-menu-sample");
    CHECK(compare(ours, mock, L::canvas, "m1-track-menu-sample").match >= kGate);
    CHECK(compare(ours, mock, kPanel, "m1-track-menu-sample-panel").match >= kGate);
    CHECK(compare(ours, mock, kCards, "m1-track-menu-sample-cards").match >= kGate);
    CHECK(compare(ours, mock, {16, 152, 1248, 104}, "m1-track-menu-sample-header").match >= kGate);
}

TEST_CASE("ui.m1.trackMenu: Thru track matches track-menu-thru.svg", "[snapshot][m1]")
{
    Session session;
    MenuFixture f(11);
    f.focusCard(5);
    const auto ours = f.image();
    const auto& mock = m1test::m1mockup("track-menu-thru");
    CHECK(compare(ours, mock, kPanel, "m1-track-menu-thru-panel").match >= kGate);
}

TEST_CASE("ui.m1.trackMenu: MIDI track matches track-menu-midi.svg", "[snapshot][m1]")
{
    Session session;
    MenuFixture f(10);
    f.focusCard(0);
    const auto ours = f.image();
    const auto& mock = m1test::m1mockup("track-menu-midi");
    CHECK(compare(ours, mock, kPanel, "m1-track-menu-midi-panel").match >= kGate);
}

TEST_CASE("ui.m1.trackMenu: TRACK TYPE opens the type list (track-menu-type-popup.svg)", "[snapshot][m1]")
{
    Session session;
    MenuFixture f(5);
    f.tap(932, 88); // TRACK TYPE in the context bar
    f.settle();
    REQUIRE(f.shell->popupDepth() == 1);
    auto* list = dynamic_cast<ui::ListPopup*>(f.shell->topPopup());
    REQUIRE(list != nullptr);

    const ui::RectF b = list->bounds();
    CHECK(b.x >= 0.0f);
    CHECK(b.y >= 0.0f);
    CHECK(b.x + b.w <= 1280.0f);
    CHECK(b.y + b.h <= 768.0f);
    CHECK(b.w == L::popupW);

    static constexpr std::array<std::string_view, 9> kExpectedModes = {
        "SAMPLE",           "THRU",   "MIDI", "TORAIZ AS-1", "NESTED RACK", "WARPED STEM", "LIVE LOOPER",
        "IN-PROCESS SYNTH", "PLUGIN",
    };
    REQUIRE(list->rowCount() == static_cast<int>(kExpectedModes.size()));
    CHECK(list->focusedItem() == 0);

    auto collectPopupTexts = [&](const ui::DrawList& dl)
    {
        const auto& cmds = dl.commands();
        std::size_t popupStart = 0;
        for (std::size_t i = 0; i < cmds.size(); ++i)
        {
            if (cmds[i].op == ui::DrawCmd::Op::Fill && cmds[i].rect.x <= 0.0f && cmds[i].rect.y <= 0.0f &&
                cmds[i].rect.w >= 1280.0f && cmds[i].rect.h >= 768.0f)
                popupStart = i + 1;
        }
        std::vector<std::pair<float, std::string_view>> items;
        for (std::size_t i = popupStart; i < cmds.size(); ++i)
        {
            const auto& cmd = cmds[i];
            if (cmd.op != ui::DrawCmd::Op::Text)
                continue;
            const auto& r = cmd.rect;
            if (r.x >= b.x && r.x < b.x + b.w && r.y >= b.y && r.y < b.y + b.h)
                items.emplace_back(r.y, dl.textOf(cmd));
        }
        return items;
    };

    const auto initialTexts = collectPopupTexts(f.dl);
    REQUIRE(! initialTexts.empty());
    CHECK(initialTexts.front().second == "TRACK TYPE");
    REQUIRE(initialTexts.size() == 1 + static_cast<std::size_t>(L::listVisibleRows));
    for (int i = 0; i < L::listVisibleRows; ++i)
    {
        CHECK(initialTexts[static_cast<std::size_t>(i + 1)].second == kExpectedModes[static_cast<std::size_t>(i)]);
        if (i > 0)
            CHECK(initialTexts[static_cast<std::size_t>(i + 1)].first -
                      initialTexts[static_cast<std::size_t>(i)].first >=
                  L::rowH - 1.0f);
    }

    f.turn(io::Control::Selector, 2); // focus MIDI
    f.settle();
    CHECK(list->focusedItem() == 2);

    f.turn(io::Control::Selector, 6); // scroll down to PLUGIN (row 8)
    const auto& scrolledDl = f.settle();
    CHECK(list->focusedItem() == 8);
    CHECK(list->firstVisibleRow() == 1);
    const auto scrolledTexts = collectPopupTexts(scrolledDl);
    REQUIRE(scrolledTexts.size() == 1 + static_cast<std::size_t>(L::listVisibleRows));
    CHECK(scrolledTexts.front().second == "TRACK TYPE");
    for (int i = 0; i < L::listVisibleRows; ++i)
        CHECK(scrolledTexts[static_cast<std::size_t>(i + 1)].second == kExpectedModes[static_cast<std::size_t>(i + 1)]);

    const auto rendered = f.image();
    CHECK(rendered.w == 1280);
    CHECK(rendered.h == 768);
}

TEST_CASE("ui.m1.trackMenu: open focus BROWSE, two-tap cards, BACK returns to the module, lock badges", "[m1]")
{
    MenuFixture f(5);
    CHECK(f.shell->stripTab() == "BROWSE"); // UI-222
    const auto amp = ui::ModuleCard::rect(1);
    f.tap(amp.x + 92, amp.y + 76); // first tap: focus + strip
    f.settle();
    CHECK(f.shell->router().current().id == "track.menu");
    CHECK(f.shell->stripTab() == "AMP ENVELOPE");
    f.tap(amp.x + 92, amp.y + 76); // second tap: open
    f.settle();
    CHECK(f.shell->router().current().id == "track.ampEnvelope");
    f.press(io::Control::Back);
    f.settle();
    CHECK(f.shell->router().current().id == "track.menu");
    CHECK(f.shell->stripTab() == "AMP ENVELOPE"); // focus kept on the module (UI-009)
    // a held step with a lock on ATTACK badges the AMP ENVELOPE card (UID-658)
    f.press(io::step(3));
    f.turn(io::knob(2), 5);
    bool badge = false;
    for (const auto& c : f.frame().commands())
        if (c.op == ui::DrawCmd::Op::Fill && c.rect.x == amp.x + 184 - 14 && c.rect.y == amp.y + 6 && c.rect.w == 8)
            badge = true;
    CHECK(badge);
    f.release(io::step(3));
}

TEST_CASE("ui.m1.walk: HOME -> TRACK MENU -> PLAYBACK -> BACK with the focus restored", "[m1]")
{
    MenuFixture f(5);
    f.press(io::Control::Back);
    f.settle();
    REQUIRE(f.shell->router().current().id == "home");
    f.press(io::Control::SelectorPush); // HOME push → TRACK MENU
    f.settle();
    REQUIRE(f.shell->router().current().id == "track.menu");
    f.turn(io::Control::Selector, 2); // BROWSE → SAMPLING/EDIT → PLAYBACK
    f.settle();
    CHECK(f.shell->stripTab() == "PLAYBACK");
    f.press(io::Control::SelectorPush);
    f.settle();
    REQUIRE(f.shell->router().current().id == "track.playback");
    f.press(io::Control::Back);
    f.settle();
    CHECK(f.shell->router().current().id == "track.menu");
    CHECK(f.shell->stripTab() == "PLAYBACK");
}
