// The v1 goldens themselves: every file reads back and renders (the oracle is usable), and a golden rendered twice
// gives the same pixels (the harness is deterministic).
#include "snapshot/Snapshot.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <string>

TEST_CASE("snapshot.goldens: every v1 frame reads back and renders", "[snapshot]")
{
    const auto names = snapshot::goldenNames();
    REQUIRE(names.size() >= 40);
    for (const auto& n : names)
    {
        CAPTURE(n);
        gui::DrawList dl;
        std::string error;
        REQUIRE(snapshot::loadGolden(n, dl, error));
        CHECK(dl.commands().size() > 50);
        const auto a = snapshot::render(dl);
        REQUIRE(a.px.size() == 1280u * 768u);
        const auto b = snapshot::render(dl);
        CHECK(snapshot::compare(a, b, n).same());
        if (std::getenv("SNAPSHOT_DUMP") != nullptr) // a look at the oracle: artifacts/v1-<name>.ppm
            snapshot::writePpm(a, std::string(APP_ARTIFACT_DIR) + "/v1-" + n + ".ppm");
    }
}
