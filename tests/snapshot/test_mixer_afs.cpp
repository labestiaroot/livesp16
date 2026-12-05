// ANALOG FILTER (mixer.afs) against v1's frame (tests/snapshot/v1/mixer_afs.dl): the PROCESSOR page and the ANALOG
// FILTER strip. The catalogue has no afs.* rows yet: the values serve gui/screens/mixer/Afs.h's columns (v1's
// defaults), as the app's source must.
#include "gui/screens/mixer/Afs.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

namespace
{
snapshot::LocalColumn afs(std::string_view key)
{
    const auto* p = gui::screens::afsParam(key);
    return p != nullptr ? snapshot::LocalColumn {&p->column, p->defaultValue} : snapshot::LocalColumn {};
}
} // namespace

TEST_CASE("snapshot.mixer_afs: ANALOG FILTER is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::LocalFixture fx(&afs);
    REQUIRE(fx.shell->open("mixer.afs"));
    const auto d = fx.against("mixer_afs");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}
