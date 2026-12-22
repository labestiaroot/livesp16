// BL-05: SWING has one unit at every boundary. The stock .prj writes the shown 0..75 %, the model stores it, the
// exporter writes it back unchanged, and sanitizeProject only clamps what a damaged file can hold.
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/store/Bundle.h"
#include "services/store/ModelCodec.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <memory>
#include <string>

namespace fs = std::filesystem;

using namespace services::interop::sp16;
using namespace services::store;

TEST_CASE("BL-05: swing 0..75 round-trips through .prj export/import", "[services][bl05][interop]")
{
    INTEROP_FIXTURE(g, "basic");
    const auto original = interop_test::bytesOf(g.prj);
    auto imported = importPrj(original);
    REQUIRE(imported);
    auto project = std::make_unique<model::Project>(*imported.value().project);

    for (const int swing : {0, 25, 50, 75})
    {
        INFO("swing " << swing);
        project->settings.swing = swing;
        auto exported = exportPrj(*project, original);
        REQUIRE(exported);
        auto again = importPrj(exported.value());
        REQUIRE(again);
        CHECK(again.value().project->settings.swing == swing);
    }
}

TEST_CASE("BL-05: sanitizeProject clamps swing to the shown 0..75", "[services][bl05][codec]")
{
    auto project = model::newProject();
    DecodeReport report;
    project->settings.swing = -1;
    sanitizeProject(*project, report);
    CHECK(project->settings.swing == 0);

    report = DecodeReport{};
    project->settings.swing = 99;
    sanitizeProject(*project, report);
    CHECK(project->settings.swing == 75);
    REQUIRE_FALSE(report.warnings.empty());
}

TEST_CASE("BL-05: swing 0..75 round-trips through .sixteen bundle save/open", "[services][bl05][store]")
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "bl05-swing";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);

    for (const int swing : {0, 25, 50, 75})
    {
        INFO("swing " << swing);
        auto project = model::newProject();
        project->settings.swing = swing;
        const auto bundle = dir / ("swing-" + std::to_string(swing) + ".sixteen");
        REQUIRE(saveBundle(*project, bundle).ok());

        auto opened = openBundle(bundle);
        REQUIRE(opened.ok());
        CHECK_FALSE(opened.value().readOnly);
        CHECK(opened.value().project->settings.swing == swing);
    }
}
