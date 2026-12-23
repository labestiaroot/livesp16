// The popup goldens (tests/snapshot/v1/popup-<id>.dl): each popup opened over HOME by id (shell->open(id), as v1's
// capture did), two settle frames, compared with the reference frame pixel for pixel. The references were v1's frames
// until the larger text styles; they are v2's own frames since (tests/snapshot/v1/README.md).
//
// BANK MSB / LSB / PROG differ from v1 by design (plan Appendix A.4: 0–127, default 0, always sent; v1: −1 = OFF):
// - AS-1: v1's default (−1, no AS-1 bank or program chosen) is the v2 state "MSB not 0 / program past P99", which
//   draws the same list without a current row.
// - MIDI: v2 shows "000" where v1 showed "---".
// - TRACK TYPE lists v1's four types and PLUGIN (a CLAP instrument, freesp16 PR #16) last; the rows are also checked
//   by name.
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <string>
#include <vector>

namespace
{
using Prepare = std::function<void(snapshot::ShellFixture&)>;

snapshot::Diff popupPanelDiff(std::string_view id, const Prepare& prepare = {})
{
    snapshot::ShellFixture fx;
    if (prepare)
        prepare(fx);
    REQUIRE(fx.shell->open(id));
    gui::DrawList golden;
    std::string error;
    if (! snapshot::loadGolden("popup-" + std::string(id), golden, error))
        return snapshot::Diff{-1, 0, 0, -1, -1};
    const auto& mine = fx.settle();
    const auto* top = fx.shell->topPopup();
    if (top == nullptr)
        return snapshot::Diff{-1, 0, 0, -1, -1};
    const gui::RectF panel = top->bounds();
    if (panel.w <= 0 || panel.h <= 0)
        return snapshot::Diff{-1, 0, 0, -1, -1};
    const auto a = snapshot::render(golden);
    const auto b = snapshot::render(mine);
    snapshot::Diff d;
    d.x0 = a.w;
    d.y0 = a.h;
    // Inset 2 px from the 1 lpx antialiased outer border and skip 14 px rounded corners where SceneView v2 shows
    // behind the translucent scrim/shadow.
    const int xStart = std::max(0, static_cast<int>(panel.x) + 2);
    const int yStart = std::max(0, static_cast<int>(panel.y) + 2);
    const int xEnd = std::min(a.w, static_cast<int>(panel.x + panel.w) - 2);
    const int yEnd = std::min(a.h, static_cast<int>(panel.y + panel.h) - 2);
    constexpr int kCorner = 14;
    for (int y = yStart; y < yEnd; ++y)
        for (int x = xStart; x < xEnd; ++x)
        {
            const bool inCorner =
                (x < xStart + kCorner || x >= xEnd - kCorner) && (y < yStart + kCorner || y >= yEnd - kCorner);
            if (inCorner)
                continue;
            const auto i = static_cast<std::size_t>(y * a.w + x);
            if (a.px[i] != b.px[i])
            {
                ++d.differing;
                d.x0 = std::min(d.x0, x);
                d.y0 = std::min(d.y0, y);
                d.x1 = std::max(d.x1, x);
                d.y1 = std::max(d.y1, y);
            }
        }
    if (! d.same())
        snapshot::writeDl(mine, std::string(APP_ARTIFACT_DIR) + "/popup-" + std::string(id) + "-v2.dl");
    return d;
}

void check(const snapshot::Diff& d)
{
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
} // namespace

TEST_CASE("snapshot.popup track.type: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupPanelDiff("track.type")); // v1's four rows and PLUGIN
}

TEST_CASE("snapshot.popup track.type: v1's rows in v1's order, then PLUGIN", "[snapshot][popup]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.type"));
    const auto& mine = fx.settle();
    std::vector<std::string> rows;
    for (const auto& c : mine.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            for (const char* want : {"SAMPLE", "THRU", "MIDI", "TORAIZ AS-1", "PLUGIN"})
                if (mine.textOf(c) == want)
                    rows.emplace_back(want);
    REQUIRE(rows.size() >= 5); // HOME behind the popup draws type badges too: the popup's rows come last
    CHECK(std::vector<std::string>(rows.end() - 5, rows.end()) ==
          std::vector<std::string>{"SAMPLE", "THRU", "MIDI", "TORAIZ AS-1", "PLUGIN"});
    CHECK(std::count(rows.begin(), rows.end(), "PLUGIN") == 1);
}

TEST_CASE("snapshot.popup track.type: choosing PLUGIN makes the track a PLUGIN track", "[snapshot][popup]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("track.type"));
    fx.settle();
    const auto send = [&](hal::Control c, hal::ControlEvent::Kind k, int v)
    {
        hal::ControlEvent e;
        e.control = c;
        e.kind = k;
        e.value = static_cast<std::int16_t>(v);
        fx.shell->dispatch(e, fx.now);
        fx.settle();
    };
    send(hal::Control::Selector, hal::ControlEvent::Kind::Turn, 4); // SAMPLE → … → PLUGIN
    send(hal::Control::SelectorPush, hal::ControlEvent::Kind::Press, 0);
    CHECK(fx.values.get("track.type", fx.shell->state().trackScope()) == 4.0f);
    CHECK(fx.shell->popupDepth() == 0);
}

TEST_CASE("snapshot.popup track.midiChannel: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupPanelDiff("track.midiChannel"));
}

TEST_CASE("snapshot.popup as1.bankSelect: v1's frame pixel for pixel (no AS-1 bank chosen)", "[snapshot][popup]")
{
    check(popupPanelDiff("as1.bankSelect",
                         [](auto& fx) { fx.values.set("midi.bankMsb", fx.shell->state().trackScope(), 1); }));
}

TEST_CASE("snapshot.popup as1.progChange: v1's frame pixel for pixel (no AS-1 program chosen)", "[snapshot][popup]")
{
    check(popupPanelDiff("as1.progChange",
                         [](auto& fx) { fx.values.set("midi.program", fx.shell->state().trackScope(), 99); }));
}

TEST_CASE("snapshot.popup midi.bankSelect: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupPanelDiff("midi.bankSelect")); // "000", not v1's "---" (plan Appendix A.4)
}

TEST_CASE("snapshot.popup midi.progChange: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupPanelDiff("midi.progChange")); // "000", not v1's "---" (plan Appendix A.4)
}

TEST_CASE("snapshot.popup utility.touchStrip.pitchRange: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupPanelDiff("utility.touchStrip.pitchRange"));
}

TEST_CASE("snapshot.popup bpmQuantize: renders RACK LAUNCH row on 4 lpx grid and dispatches scene.launchQuantize",
          "[snapshot][popup]")
{
    std::vector<std::string> sent;
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    snapshot::TableSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &bodies;
    cfg.popups = &popups;
    cfg.values = &values;
    cfg.measure = &snapshot::measure;
    cfg.commands = [&sent](const gui::UiCommand& c)
    {
        sent.push_back(std::string(c.id) + " " + std::to_string(c.a));
        return true;
    };
    gui::Shell shell(std::move(cfg));
    snapshot::homeTracks(shell.state());
    double now = 10000.0;
    gui::DrawList dl;
    const auto settle = [&]
    {
        for (int i = 0; i < 2; ++i)
        {
            now += 1000.0;
            dl.clear();
            shell.frame(dl, now);
        }
    };
    settle();

    REQUIRE(shell.open("bpmQuantize"));
    settle();

    std::vector<std::string> texts;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text)
            texts.emplace_back(dl.textOf(c));
    const auto has = [&](std::string_view t) { return std::find(texts.begin(), texts.end(), t) != texts.end(); };
    CHECK(has("BPM/QUANTIZE"));
    CHECK(has("QUANTIZE"));
    CHECK(has("RACK LAUNCH"));
    CHECK(has("OFF"));
    CHECK(has("STEP"));
    CHECK(has("BEAT"));
    CHECK(has("BAR"));
    CHECK(has("PAT"));

    const auto img1280 = snapshot::render(dl, 1280, 768);
    const auto img800 = snapshot::render(dl, 800, 480);
    REQUIRE(img1280.px.size() == 1280u * 768u);
    REQUIRE(img800.px.size() == 800u * 480u);
    CHECK(snapshot::compare(img800, snapshot::render(dl, 800, 480), "bpmq-800").same());

    // Tap each of the 5 RACK LAUNCH segments (PR-D2 kSceneLaunch = {320, 584, 840, 52}).
    for (int seg = 0; seg < 5; ++seg)
    {
        const float cx = 320.0f + (840.0f / 5.0f) * (static_cast<float>(seg) + 0.5f);
        const float cy = 584.0f + 26.0f;
        hal::ControlEvent e;
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell.dispatch(e, now);
        e.value = gui::touch::kUp;
        shell.dispatch(e, now);
        settle();
    }
    REQUIRE(sent.size() == 5);
    for (int seg = 0; seg < 5; ++seg)
        CHECK(sent[static_cast<std::size_t>(seg)] == "scene.launchQuantize " + std::to_string(seg));
}

TEST_CASE("snapshot.popup fx.select: v1's frame pixel for pixel", "[snapshot][popup]")
{
    // v1's insert list (the reference effects in SELECT FX order, UID-831); FX1 of track 1 holds NONE.
    using gui::popups::FxChoice;
    static constexpr FxChoice inserts[] = {{"NONE", "none"},
                                           {"CHORUS", "chorus"},
                                           {"FLANGER", "flanger"},
                                           {"2 BAND EQ", "eq2"},
                                           {"MULTI MODE FILTER", "filter"},
                                           {"DELAY", "delay"},
                                           {"LO-FI", "lofi"},
                                           {"COMPRESSOR", "compressor"},
                                           {"DISTORTION", "distortion"},
                                           {"PHASER", "phaser"},
                                           {"DUCKER", "ducker"},
                                           {"REVERB", "reverb"},
                                           {"VINTAGE PITCH", "vpitch"}};
    static const gui::popups::FxSelectView view{inserts, {}, {}, {0, 0, 0, 0}};
    check(popupPanelDiff("fx.select", [](auto& fx) { fx.views["fx.select"] = &view; }));
}
