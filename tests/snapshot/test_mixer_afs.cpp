// ANALOG FILTER (mixer.afs) against v1's frame (tests/snapshot/v1/mixer_afs.dl): the PROCESSOR page and the ANALOG
// FILTER strip. The catalogue has no afs.* rows yet: the values serve gui/screens/mixer/Afs.h's columns (v1's
// defaults), as the app's source must.
#include "gui/core/Touch.h"
#include "gui/screens/mixer/Afs.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace
{
snapshot::LocalColumn afs(std::string_view key)
{
    const auto* p = gui::screens::afsParam(key);
    return p != nullptr ? snapshot::LocalColumn{&p->column, p->defaultValue} : snapshot::LocalColumn{};
}
} // namespace

TEST_CASE("snapshot.mixer_afs: PR-B3B Two-Layer Direct Selector renders deterministically", "[snapshot][b3b]")
{
    snapshot::LocalFixture fx(&afs);
    REQUIRE(fx.shell->open("mixer.afs"));
    const auto& dl = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("PROCESSOR"));
    CHECK(has("EXTERNAL"));
    CHECK(has("OWNER"));
    CHECK(has("MASTER"));
    CHECK(has("BYPASSED"));
    CHECK(has("RACK"));
    CHECK(has("RACK > TRACK"));
    CHECK(has("R01"));
    CHECK(has("R16"));
    CHECK(has("T01"));
    CHECK(has("T16"));
    const auto img = snapshot::render(dl, 1280, 768);
    CHECK(snapshot::compare(img, snapshot::render(dl, 1280, 768), "mixer-afs-b3b-default").same());
}

TEST_CASE("WF-MR-09: AfsProcessorPage MOVE HERE modal arbitrates Cancel vs Move Here cleanly",
          "[snapshot][multirack][wf09]")
{
    snapshot::LocalFixture fx(&afs);
    fx.values.set("afs.active", 0, 1.0f);
    fx.values.set("afs.targetKind", 0, 1.0f); // Rack R01 currently owns Prophet-6 AFS
    fx.values.set("afs.targetRack", 0, 0.0f);
    fx.shell->state().focusedScene = 1;  // R02
    fx.shell->state().selectedTrack = 3; // T03 -> target R02>T03

    REQUIRE(fx.shell->open("mixer.afs"));
    const auto& dl = fx.settle();
    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("OWNER"));
    CHECK(has("R01"));
    CHECK(has("MOVE HERE"));
    const auto imgBefore = snapshot::render(dl, 1280, 768);
    CHECK(snapshot::compare(imgBefore, snapshot::render(dl, 1280, 768), "mixer-afs-owner-r01").same());

    const auto tapMoveHere = [&]
    {
        // kMoveHere = {752, 184, 240, 72}
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(872.0f / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(220.0f / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        fx.shell->dispatch(e, fx.base.now);
        e.value = gui::touch::kUp;
        fx.shell->dispatch(e, fx.base.now);
        fx.settle();
    };
    const auto pressControl = [&](hal::Control ctrl, int val = 1)
    {
        hal::ControlEvent e{};
        e.kind = ctrl == hal::Control::Selector ? hal::ControlEvent::Kind::Turn : hal::ControlEvent::Kind::Press;
        e.control = ctrl;
        e.value = static_cast<std::int16_t>(val);
        fx.shell->dispatch(e, fx.base.now);
        fx.settle();
    };

    // 1. Tap MOVE HERE -> opens confirmation modal; default button (Cancel) leaves R01 ownership undisturbed.
    tapMoveHere();
    REQUIRE(fx.shell->topPopup() != nullptr);
    const auto& modalDl = fx.settle();
    std::vector<std::string> mTexts;
    for (const auto& c : modalDl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            mTexts.emplace_back(modalDl.textOf(c));
    const auto hasM = [&](std::string_view t) { return std::find(mTexts.begin(), mTexts.end(), t) != mTexts.end(); };
    CHECK(hasM("Prophet-6 AFS in use"));
    CHECK(hasM("Cancel"));
    CHECK(hasM("Move Here"));

    pressControl(hal::Control::SelectorPush, 127); // Cancel
    CHECK(fx.shell->topPopup() == nullptr);
    CHECK(fx.values.get("afs.targetKind", 0) == 1.0f);
    CHECK(fx.values.get("afs.targetRack", 0) == 0.0f);

    // 2. Re-tap MOVE HERE, advance focus to Move Here button, confirm -> owner transfers to R02>T03.
    tapMoveHere();
    REQUIRE(fx.shell->topPopup() != nullptr);
    pressControl(hal::Control::Selector, 1);
    pressControl(hal::Control::SelectorPush, 127);
    CHECK(fx.shell->topPopup() == nullptr);
    CHECK(fx.values.get("afs.targetKind", 0) == 2.0f);
    CHECK(fx.values.get("afs.targetRack", 0) == 1.0f);
    CHECK(fx.values.get("afs.insertTrack", 0) == 3.0f);

    const auto& dlAfter = fx.settle();
    std::vector<std::string> textsAfter;
    for (const auto& c : dlAfter.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            textsAfter.emplace_back(dlAfter.textOf(c));
    CHECK(std::find(textsAfter.begin(), textsAfter.end(), "R02>T03") != textsAfter.end());
}
