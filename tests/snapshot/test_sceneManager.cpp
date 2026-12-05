// SCENE MANAGER against v1's frame (tests/snapshot/v1/sceneManager.dl): the PATTERN tab with the 16 scene and 16
// pattern keys of an empty project, the focus info, COPY / PASTE / DELETE, SCENE BPM, FILE and the `SCENE 01` strip
// (NAME served as a screen-local column, SceneManagerColumns.h), opened from HOME.
#include "gui/screens/scenemanager/SceneManagerColumns.h"
#include "snapshot/LocalColumns.h"

#include <catch_amalgamated.hpp>

namespace
{
snapshot::LocalColumn sceneColumn(std::string_view key)
{
    return {gui::screens::sceneManagerColumn(key), 0.0f};
}
} // namespace

TEST_CASE("snapshot.sceneManager: SCENE MANAGER is v1's frame pixel for pixel", "[snapshot]")
{
    snapshot::LocalFixture fx(&sceneColumn);
    REQUIRE(fx.shell->open("sceneManager"));
    const auto d = fx.against("sceneManager");
    INFO("differing " << d.differing << " in [" << d.x0 << "," << d.y0 << " – " << d.x1 << "," << d.y1 << "]");
    CHECK(d.sameBelowContextBar());
}
