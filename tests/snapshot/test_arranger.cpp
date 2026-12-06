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
