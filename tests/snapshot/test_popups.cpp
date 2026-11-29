// The popup goldens (tests/snapshot/v1/popup-<id>.dl): each popup opened over HOME by id (shell->open(id), as v1's
// capture did), two settle frames, compared with the reference frame pixel for pixel. The references were v1's frames
// until the larger text styles; they are v2's own frames since (tests/snapshot/v1/README.md).
//
// BANK MSB / LSB / PROG differ from v1 by design (plan Appendix A.4: 0–127, default 0, always sent; v1: −1 = OFF):
// - AS-1: v1's default (−1, no AS-1 bank or program chosen) is the v2 state "MSB not 0 / program past P99", which
//   draws the same list without a current row.
// - MIDI: v2 shows "000" where v1 showed "---".
// - TRACK TYPE lists v1's four types: PLUGIN (freesp16 PR #16) is not offered while it is not ready; the rows are also
//   checked by name.
#include "gui/popups/FxSelectView.h"
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <functional>
#include <string>
#include <vector>

namespace
{
using Prepare = std::function<void(snapshot::ShellFixture&)>;

snapshot::Diff popupDiff(std::string_view id, const Prepare& prepare = {})
{
    snapshot::ShellFixture fx;
    if (prepare)
        prepare(fx);
    REQUIRE(fx.shell->open(id));
    return fx.against("popup-" + std::string(id));
}

void check(const snapshot::Diff& d)
{
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.same());
}
} // namespace

TEST_CASE("snapshot.popup track.type: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("track.type")); // v1's four rows (PLUGIN is not offered while it is not ready)
}

TEST_CASE("snapshot.popup track.type: v1's rows in v1's order, no PLUGIN (not ready)", "[snapshot][popup]")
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
    REQUIRE(rows.size() >= 4); // HOME behind the popup draws type badges too: the popup's rows come last
    CHECK(std::vector<std::string>(rows.end() - 4, rows.end()) ==
          std::vector<std::string> {"SAMPLE", "THRU", "MIDI", "TORAIZ AS-1"});
    CHECK(std::find(rows.begin(), rows.end(), "PLUGIN") == rows.end());
}

TEST_CASE("snapshot.popup track.midiChannel: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("track.midiChannel"));
}

TEST_CASE("snapshot.popup as1.bankSelect: v1's frame pixel for pixel (no AS-1 bank chosen)", "[snapshot][popup]")
{
    check(popupDiff("as1.bankSelect", [](auto& fx) { fx.values.set("midi.bankMsb", fx.shell->state().trackScope(), 1); }));
}

TEST_CASE("snapshot.popup as1.progChange: v1's frame pixel for pixel (no AS-1 program chosen)", "[snapshot][popup]")
{
    check(popupDiff("as1.progChange", [](auto& fx) { fx.values.set("midi.program", fx.shell->state().trackScope(), 99); }));
}

TEST_CASE("snapshot.popup midi.bankSelect: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("midi.bankSelect")); // "000", not v1's "---" (plan Appendix A.4)
}

TEST_CASE("snapshot.popup midi.progChange: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("midi.progChange")); // "000", not v1's "---" (plan Appendix A.4)
}

TEST_CASE("snapshot.popup utility.touchStrip.pitchRange: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("utility.touchStrip.pitchRange"));
}

TEST_CASE("snapshot.popup bpmQuantize: v1's frame pixel for pixel", "[snapshot][popup]")
{
    check(popupDiff("bpmQuantize"));
}

TEST_CASE("snapshot.popup fx.select: v1's frame pixel for pixel", "[snapshot][popup]")
{
    // v1's insert list (the reference effects in SELECT FX order, UID-831); FX1 of track 1 holds NONE.
    using gui::popups::FxChoice;
    static constexpr FxChoice inserts[] = {
        {"NONE", "none"},         {"CHORUS", "chorus"},         {"FLANGER", "flanger"}, {"2 BAND EQ", "eq2"},
        {"MULTI MODE FILTER", "filter"}, {"DELAY", "delay"},    {"LO-FI", "lofi"},      {"COMPRESSOR", "compressor"},
        {"DISTORTION", "distortion"},    {"PHASER", "phaser"},  {"DUCKER", "ducker"},   {"REVERB", "reverb"},
        {"VINTAGE PITCH", "vpitch"}};
    static const gui::popups::FxSelectView view {inserts, {}, {}, {0, 0, 0, 0}};
    check(popupDiff("fx.select", [](auto& fx) { fx.views["fx.select"] = &view; }));
}
