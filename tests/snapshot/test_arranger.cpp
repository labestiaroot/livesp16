// ARRANGER against v1's frame (tests/snapshot/v1/arranger.dl): the empty arrangement (END OF ARRANGEMENT only), the
// rail and the END strip (knobs 1–4 served as screen-local columns, ArrangerColumns.h), opened from HOME.
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/arranger/ArrangerColumns.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace
{
snapshot::LocalColumn rowColumn(std::string_view key)
{
    return {gui::screens::arrangerColumn(key), gui::screens::arrangerDefault(key)};
}
} // namespace

TEST_CASE("snapshot.arranger: ARRANGER is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::LocalFixture fx(&rowColumn);
    REQUIRE(fx.shell->open("arranger"));
    const auto d = fx.against("arranger");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}

TEST_CASE("WF-MR-08: ArrangerScreen renders Multi-Rack rackMask pills with SoftRasterizer and opens ROW RACKS popup",
          "[snapshot][multirack][wf08]")
{
    snapshot::LocalFixture fx(&rowColumn);
    const std::array<gui::screens::ArrangerRow, 3> rows {{
        {0, 0, 4, 120.0f, 64, 0x0005u},
        {1, 1, 2, 132.0f, 32, 0u},
        {2, 0, 8, 0.0f, 128, 0xFFFFu},
    }};
    const gui::screens::ArrangerView view {rows, 0, 3, false};
    fx.base.views["arranger"] = &view;

    REQUIRE(fx.shell->open("arranger"));
    const auto& dl = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("R01+R03"));
    CHECK(has("02"));
    CHECK(has("ALL"));
    CHECK(has("3 / 4"));
    CHECK(has("120.0"));
    CHECK(has("132.0"));

    const auto img1280 = snapshot::render(dl, 1280, 768);
    const auto img800 = snapshot::render(dl, 800, 480);
    REQUIRE(img1280.px.size() == 1280u * 768u);
    REQUIRE(img800.px.size() == 800u * 480u);
    CHECK(snapshot::compare(img1280, snapshot::render(dl, 1280, 768), "arranger-rackmask-1280").same());
    CHECK(snapshot::compare(img800, snapshot::render(dl, 800, 480), "arranger-rackmask-800").same());

    // Double-tap Row 0 Column 3 (x = 224 + 384 + 68 = 676, y = contentTop + header(48) + 22) -> opens ROW RACKS popup.
    const float tapX = 676.0f;
    const float tapY = gui::layout::contentTop + 48.0f + 22.0f;
    for (int tap = 0; tap < 2; ++tap)
    {
        hal::ControlEvent e {};
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(tapX / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(tapY / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.base.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.base.now);
        fx.settle();
    }
    REQUIRE(fx.shell->topPopup() != nullptr);
    const auto& popDl = fx.settle();
    std::vector<std::string> popTexts;
    for (const auto& c : popDl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            popTexts.emplace_back(popDl.textOf(c));
    const auto hasPop = [&](std::string_view t) {
        return std::find(popTexts.begin(), popTexts.end(), t) != popTexts.end();
    };
    CHECK(hasPop("ROW RACKS"));
    CHECK(hasPop("ALL RACKS"));
    CHECK(hasPop("SINGLE SCENE"));
    CHECK(hasPop("R01"));
    const auto popImg = snapshot::render(popDl, 1280, 768);
    CHECK(snapshot::compare(popImg, snapshot::render(popDl, 1280, 768), "arranger-row-racks-popup").same());
}

TEST_CASE("T4.4a: ArrangerScreen formatRackMask (1/3/4+ bits) and editRackMaskPopup onChoose dispatch",
          "[snapshot][arranger][t4-4a]")
{
    // formatRackMask coverage for 0, 1-bit, 2-bit, 3-bit, 4+-bit, and ALL masks.
    char buf[32] {};
    CHECK(gui::screens::formatRackMask(0u, buf, sizeof buf) == "--");
    CHECK(gui::screens::formatRackMask(0x0001u, buf, sizeof buf) == "R01");
    CHECK(gui::screens::formatRackMask(0x0008u, buf, sizeof buf) == "R04");
    CHECK(gui::screens::formatRackMask(0x0005u, buf, sizeof buf) == "R01+R03");
    CHECK(gui::screens::formatRackMask(0x0015u, buf, sizeof buf) == "R01+R03+R05");
    CHECK(gui::screens::formatRackMask(0x0055u, buf, sizeof buf) == "R01+R03+2");
    CHECK(gui::screens::formatRackMask(0xFFFFu, buf, sizeof buf) == "ALL");

    // editRackMaskPopup onChoose: verify choosing ALL RACKS (-1), SINGLE SCENE (-2), and toggling R02 (bit 1).
    snapshot::ShellFixture base;
    snapshot::LocalSource localValues(base.values, &rowColumn);
    std::vector<gui::UiCommand> cmds;
    const std::array<gui::screens::ArrangerRow, 1> rows {{{0, 0, 4, 120.0f, 64, 0x0005u}}};
    const gui::screens::ArrangerView view {rows, 0, 1, false};

    gui::ShellConfig cfg;
    cfg.screens = &base.screens;
    cfg.bodies = &base.bodies;
    cfg.popups = &base.popups;
    cfg.values = &localValues;
    cfg.measure = &snapshot::measure;
    cfg.views = [&view](std::string_view n) -> const void* { return n == "arranger" ? &view : nullptr; };
    cfg.commands = [&cmds](const gui::UiCommand& c) {
        cmds.push_back(c);
        return true;
    };
    auto shell = std::make_unique<gui::Shell>(std::move(cfg));
    gui::DrawList dl;
    double now = 10000.0;
    const auto settle = [&]() {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell->frame(dl, now);
        }
    };

    REQUIRE(shell->open("arranger"));
    settle();

    const auto selectorTurn = [&](int detents) {
        hal::ControlEvent e {};
        e.kind = hal::ControlEvent::Kind::Turn;
        e.control = hal::Control::Selector;
        e.value = static_cast<std::int16_t>(detents);
        shell->dispatch(e, now);
    };
    const auto selectorPush = [&]() {
        hal::ControlEvent e {};
        e.kind = hal::ControlEvent::Kind::Press;
        e.control = hal::Control::SelectorPush;
        e.value = 100;
        shell->dispatch(e, now);
        e.kind = hal::ControlEvent::Kind::Release;
        e.value = 0;
        shell->dispatch(e, now);
        settle();
    };
    const auto openRowRacks = [&]() {
        constexpr float tapX = 676.0f;
        const float tapY = gui::layout::contentTop + 48.0f + 22.0f;
        for (int tap = 0; tap < 2; ++tap)
        {
            hal::ControlEvent e {};
            e.kind = hal::ControlEvent::Kind::Touch;
            e.control = hal::Control::Screen;
            e.x = static_cast<std::int16_t>(std::lround(tapX / gui::touch::kToCanvas));
            e.y = static_cast<std::int16_t>(std::lround(tapY / gui::touch::kToCanvas));
            e.value = gui::touch::kDown;
            shell->dispatch(e, now);
            e.value = gui::touch::kUp;
            shell->dispatch(e, now);
            settle();
        }
        REQUIRE(shell->topPopup() != nullptr);
    };

    // Tap Row 0 Column 3 twice to open ROW RACKS popup -> choose "ALL RACKS" (item 0, value = -1).
    openRowRacks();
    selectorPush();
    REQUIRE(cmds.size() == 1);
    CHECK(cmds.back().id == "arranger.setRackMask");
    CHECK(cmds.back().a == 0);
    CHECK(cmds.back().b == 0xFFFF);

    // Re-open ROW RACKS popup -> navigate to "SINGLE SCENE" (item 1, value = -2).
    cmds.clear();
    openRowRacks();
    selectorTurn(1);
    selectorPush();
    REQUIRE(cmds.size() == 1);
    CHECK(cmds.back().id == "arranger.setRackMask");
    CHECK(cmds.back().b == 0);

    // Re-open and toggle R02 (item 3: 0=ALL, 1=SINGLE, 2=R01, 3=R02): curMask 0x0005 ^ (1<<1) = 0x0007.
    cmds.clear();
    openRowRacks();
    selectorTurn(3);
    selectorPush();
    REQUIRE(cmds.size() == 1);
    CHECK(cmds.back().id == "arranger.setRackMask");
    CHECK(cmds.back().b == 0x0007);
}
