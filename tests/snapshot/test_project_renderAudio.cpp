// RENDER AUDIO against v1's frame (tests/snapshot/v1/project_renderAudio.dl): the target toggles (OUT1-2 MASTER on),
// RENDER MODE / REMAINDER / DESTINATION, the summary and RENDER, and the REPEATS / BIT DEPTH / NORMALIZE strip served
// as screen-local columns (RenderColumns.h), with no render host, opened from HOME.
#include "gui/screens/render/RenderColumns.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

namespace
{
snapshot::LocalColumn renderColumn(std::string_view key)
{
    return {gui::screens::renderColumn(key), gui::screens::renderDefault(key)};
}
} // namespace

TEST_CASE("snapshot.project_renderAudio: RENDER AUDIO is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::LocalFixture fx(&renderColumn);
    REQUIRE(fx.shell->open("project.renderAudio"));
    const auto d = fx.against("project_renderAudio");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}
