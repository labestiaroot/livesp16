// DELETE PROJECT against v1's frame (tests/snapshot/v1/project_delete.dl): the empty project table, with no project source (the
// untitled project, no saved projects), opened from HOME.
#include "snapshot/Fixture.h"

#include <catch_amalgamated.hpp>

TEST_CASE("snapshot.project_delete: DELETE PROJECT is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::ShellFixture fx;
    REQUIRE(fx.shell->open("project.delete"));
    const auto d = fx.against("project_delete");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}
