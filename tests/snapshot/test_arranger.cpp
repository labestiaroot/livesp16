// ARRANGER against v1's frame (tests/snapshot/v1/arranger.dl): the empty arrangement (END OF ARRANGEMENT only), the
// rail and the END strip (knobs 1–4 served as screen-local columns, ArrangerColumns.h), opened from HOME.
#include "gui/screens/arranger/ArrangerColumns.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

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
