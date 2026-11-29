// domain::arrangement: the ARRANGER's row edits over the CommandBus — insert / append / edit / move / duplicate /
// delete / clear / paste, each one undo step restored exactly, knob turns of one field coalescing, refusals as null.
#include "domain/Arrangement.h"

#include "edit/CommandBus.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

using namespace domain::arrangement;

namespace
{
const std::vector<model::Section>& rows(const edit::CommandBus& bus) { return bus.project().arrangement.sections; }
bool run(edit::CommandBus& bus, std::unique_ptr<edit::Command> c)
{
    if (! c)
        return false;
    bus.execute(std::move(c));
    return true;
}
} // namespace

TEST_CASE("arrangement: insert, append, edit, undo / redo")
{
    edit::CommandBus bus;
    double clock = 0;
    bus.setClock([&] { return clock; });
    REQUIRE(run(bus, appendRow(bus.project(), rowOf(2, 3))));
    REQUIRE(run(bus, insertRow(bus.project(), 0, rowOf(1, 0))));
    REQUIRE(rows(bus).size() == 2);
    CHECK(rows(bus)[0].scene == 1);
    CHECK(rows(bus)[1].scene == 2);
    CHECK(rows(bus)[1].pattern == 3);
    CHECK(rows(bus)[1].repeats == 1);
    CHECK_FALSE(rows(bus)[1].bpm);
    CHECK_FALSE(insertRow(bus.project(), 3, rowOf(0, 0))); // past END OF ARRANGEMENT
    CHECK(insertRow(bus.project(), 2, rowOf(0, 0)));       // END itself = append

    clock = 5000;
    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Repeat, 4)));
    clock += 100;
    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Repeat, 5))); // coalesces with the turn before
    CHECK(rows(bus)[1].repeats == 5);
    CHECK_FALSE(editField(bus.project(), 1, RowField::Repeat, 5)); // no change
    CHECK(length16(bus.project(), rows(bus)[1]) == 5 * 16);
    REQUIRE(bus.undo()); // both turns at once
    CHECK(rows(bus)[1].repeats == 1);
    REQUIRE(bus.redo());
    CHECK(rows(bus)[1].repeats == 5);

    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Bpm, 133.37)));
    CHECK(rows(bus)[1].bpm == 133.4); // 0.1 steps
    REQUIRE(run(bus, editField(bus.project(), 1, RowField::Bpm, 0)));
    CHECK_FALSE(rows(bus)[1].bpm); // below 20 = "--"
    CHECK(rowValue(bus.project(), 1, RowField::Bpm) == 0);
    CHECK(withField(rowOf(0, 0), RowField::Repeat, 500).repeats == kMaxRepeats);
    CHECK(rowValue(bus.project(), 9, RowField::Repeat) == 1); // END OF ARRANGEMENT: the default
}

TEST_CASE("arrangement: move, duplicate, delete, clear, clipboard")
{
    edit::CommandBus bus;
    for (int s = 0; s < 4; ++s)
        REQUIRE(run(bus, appendRow(bus.project(), rowOf(s, 0))));
    const auto before = bus.project().arrangement;

    REQUIRE(run(bus, moveRow(bus.project(), 0, 2)));
    CHECK(rows(bus)[0].scene == 1);
    CHECK(rows(bus)[2].scene == 0);
    CHECK_FALSE(moveRow(bus.project(), 1, 1));
    CHECK_FALSE(moveRow(bus.project(), 0, 4));
    REQUIRE(bus.undo());
    CHECK(bus.project().arrangement == before);

    REQUIRE(run(bus, duplicateRow(bus.project(), 1)));
    REQUIRE(rows(bus).size() == 5);
    CHECK(rows(bus)[2].scene == 1);
    REQUIRE(run(bus, deleteRow(bus.project(), 0)));
    CHECK(rows(bus)[0].scene == 1);
    CHECK_FALSE(deleteRow(bus.project(), 4));
    REQUIRE(bus.undo());
    REQUIRE(bus.undo());
    CHECK(bus.project().arrangement == before);

    RowClipboard clip;
    CHECK_FALSE(clip.copy(bus.project(), 4)); // END OF ARRANGEMENT
    CHECK_FALSE(clip.pasteBefore(bus.project(), 0));
    REQUIRE(clip.copy(bus.project(), 3));
    REQUIRE(run(bus, clip.pasteBefore(bus.project(), 0)));
    CHECK(rows(bus)[0].scene == 3);
    CHECK(rows(bus).size() == 5);

    REQUIRE(run(bus, clear(bus.project())));
    CHECK(rows(bus).empty());
    CHECK_FALSE(clear(bus.project()));
    REQUIRE(bus.undo());
    CHECK(rows(bus).size() == 5);
    CHECK(clip.hasRow()); // the clipboard is not part of the document
}

TEST_CASE("arrangement: the row limit")
{
    edit::CommandBus bus;
    auto p = model::newProject();
    p->arrangement.sections.resize(static_cast<std::size_t>(kMaxRows));
    bus.replaceProject(std::move(p));
    CHECK_FALSE(appendRow(bus.project(), rowOf(0, 0)));
    CHECK_FALSE(insertRow(bus.project(), 0, rowOf(0, 0)));
    CHECK_FALSE(duplicateRow(bus.project(), 0));
    CHECK(deleteRow(bus.project(), 0));
}
