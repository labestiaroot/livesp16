// PROJECT / OPEN / DELETE through the router's "project" view over a real app::Document: create, save, save as,
// list, open, rename (the open project follows), duplicate, delete (not the open one), name validation.
#include "app/Document.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "edit/Commands.h"
#include "gui/screens/project/ProjectSource.h"
#include "model/Project.h"
#include "services/interop/sp16/Exporter.h"

#include "base/os/File.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <span>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("frame-project-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("Frame area: PROJECT source over the document")
{
    const auto dir = scratch("lifecycle");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    const auto* view = static_cast<const gui::screens::ProjectView*>(router.view("project"));
    REQUIRE(view != nullptr);
    REQUIRE(view->source != nullptr);
    auto& src = *view->source;

    CHECK(src.currentName() == "Untitled");
    CHECK_FALSE(src.hasFile());
    CHECK_FALSE(src.validateName("a:b").empty());
    CHECK(src.validateName("Groove").empty());

    bool ok = false;
    std::string error;
    src.create("Groove", [&](bool k, std::string e) { ok = k, error = std::move(e); });
    REQUIRE(ok);
    CHECK(src.currentName() == "Groove");
    CHECK(src.hasFile());
    CHECK(src.exists("Groove"));
    src.create("Groove", [&](bool k, std::string) { ok = k; });
    CHECK_FALSE(ok); // exists

    doc.bus().execute(std::make_unique<edit::SetParam>(params::ParamId::ProjectTempo, base::Scope::project(), 99.0));
    CHECK(src.dirty());
    src.save(gui::screens::SaveTarget::Save, "", {}, [&](bool k, std::string) { ok = k; });
    REQUIRE(ok);
    CHECK_FALSE(src.dirty());
    float shown = -1;
    src.save(gui::screens::SaveTarget::SaveAs, "Groove_2", [&](float f) { shown = f; }, [&](bool k, std::string) { ok = k; });
    REQUIRE(ok);
    CHECK(shown == 1.0f);
    CHECK(src.currentName() == "Groove_2");
    src.save(gui::screens::SaveTarget::SaveTo, "x", {}, [&](bool k, std::string) { ok = k; });
    CHECK_FALSE(ok);

    const auto rev = src.revision();
    auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 2);
    CHECK(rows[0].name == "Groove");
    CHECK(rows[1].name == "Groove_2");

    CHECK_FALSE(src.remove(rows[1], error)); // the open one
    REQUIRE(src.duplicate(rows[0], error));
    REQUIRE(src.rename(rows[1], "Final", error)); // the open project follows the rename
    CHECK(src.currentName() == "Final");
    CHECK(src.revision() != rev);
    rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 3);

    bool opened = false;
    std::vector<std::string> missing;
    src.open(rows[0], {}, [&](bool k, std::string, std::vector<std::string> m) { opened = k, missing = std::move(m); });
    REQUIRE(opened);
    CHECK(src.currentName() == rows[0].name);
    CHECK(doc.bus().project().settings.tempo == 99.0);
    CHECK(missing.empty());
    const auto copy = std::find_if(rows.begin(), rows.end(), [](const auto& e) { return e.name == "Groove COPY"; });
    REQUIRE(copy != rows.end());
    REQUIRE(src.remove(*copy, error));
    CHECK(src.list(gui::screens::ProjectSort::Modified).size() == 2);
}

TEST_CASE("Frame area: SAVE AS PACKAGE writes <name>.tpkg next to the projects")
{
    const auto dir = scratch("package");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    const auto* view = static_cast<const gui::screens::ProjectView*>(router.view("project"));
    REQUIRE(view != nullptr);
    auto& src = *view->source;
    bool ok = false;
    std::string text;
    src.savePackage("Live Set", [&](bool k, std::string t) { ok = k, text = std::move(t); });
    INFO(text);
    REQUIRE(ok);
    CHECK(text == "Saved Live Set.tpkg");
    CHECK(fs::is_regular_file(doc.projectsDir() / "Live Set.tpkg"));
    src.savePackage("a:b", [&](bool k, std::string) { ok = k; });
    CHECK_FALSE(ok);

    // OPEN lists the package as a reference entry and imports it as a new project.
    auto rows = src.list(gui::screens::ProjectSort::Name);
    REQUIRE(rows.size() == 1);
    CHECK(rows[0].name == "Live Set");
    CHECK(rows[0].foreign);
    CHECK(rows[0].location == "Live Set.tpkg");
    std::vector<std::string> missing {"x"};
    src.open(rows[0], {}, [&](bool k, std::string e, std::vector<std::string> m) { ok = k, text = std::move(e), missing = std::move(m); });
    INFO(text);
    REQUIRE(ok);
    CHECK(missing.empty());
    CHECK(src.currentName() == "Live Set");
    CHECK(fs::is_directory(doc.projectsDir() / "Live Set.sixteen"));
    src.open(rows[0], {}, [&](bool k, std::string, std::vector<std::string>) { ok = k; }); // again: a second copy
    REQUIRE(ok);
    CHECK(src.currentName() == "Live Set 2");
    CHECK(src.list(gui::screens::ProjectSort::Name).size() == 3); // two bundles and the package
}

TEST_CASE("Frame area: EXPORT SCENE writes Scenes/<name>.scn, IMPORT SCENE lists it and replaces the current scene")
{
    const auto dir = scratch("scenes");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    CHECK(src.sceneExportName() == "SCENE 1");
    CHECK(src.scenePacks().empty());
    bool ok = false;
    std::string text;
    src.exportScene("Intro", [&](bool k, std::string t) { ok = k, text = std::move(t); });
    INFO(text);
    REQUIRE(ok);
    CHECK(text == "Saved Intro.scn");
    CHECK(fs::is_regular_file(dir / "Scenes" / "Intro.scn"));
    const auto packs = src.scenePacks();
    REQUIRE(packs.size() == 1);
    CHECK(packs[0].name == "Intro");

    src.importScene(packs[0], [&](bool k, std::string t) { ok = k, text = std::move(t); });
    REQUIRE(ok);
    CHECK(text == "Imported Intro into SCENE 1");
    CHECK(doc.bus().project().scenes[0].name == "Intro");
    CHECK(doc.bus().canUndo());
    CHECK(fs::is_regular_file(dir / "Samples" / "[Imported]" / "Intro" / "uid.spid"));
}

TEST_CASE("Frame area: OPEN lists stock .prj files in the projects folder and re-imports a freesp16 v1 project")
{
    namespace sp = services::interop::sp16;
    const auto dir = scratch("stock");
    app::Document::Config dc;
    dc.dataDir = dir;
    dc.autosave = false;
    app::Document doc(dc);
    (void) doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    // A stock project copied into the projects folder, its name in capitals (a FAT stick's 8.3 name).
    auto stock = model::newProject();
    stock->settings.tempo = 133;
    const auto prj = sp::exportPrj(*stock, {});
    REQUIRE(prj);
    REQUIRE(base::os::writeFileSynced((doc.projectsDir() / "BASIC.PRJ").string(), prj.value()));
    // A v1 bundle that was imported from it (v1's NativeCodec: meta.json, project.json with "origin"), and one made in
    // v1.
    const auto writeText = [](const fs::path& p, std::string_view t) {
        fs::create_directories(p.parent_path());
        REQUIRE(base::os::writeFileSynced(p.string(), std::as_bytes(std::span(t.data(), t.size()))));
    };
    writeText(doc.projectsDir() / "Basic.sixteen" / "meta.json", R"({ "format": { "name": "sixteen-project" } })");
    writeText(doc.projectsDir() / "Basic.sixteen" / "project.json",
              R"({ "settings": {}, "origin": { "format": "sp16-prj", "file": "Basic.prj", "importer": 2 } })");
    const bool caseInsensitive = fs::exists(doc.projectsDir() / "BASIC.sixteen");
    writeText(doc.projectsDir() / "Mine.sixteen" / "project.json", R"({ "settings": {} })");

    auto rows = src.list(gui::screens::ProjectSort::Name);
    const auto row = [&rows](std::string_view name, bool v1) {
        const auto it =
            std::find_if(rows.begin(), rows.end(), [&](const auto& e) { return e.name == name && e.v1 == v1; });
        REQUIRE(it != rows.end());
        return *it;
    };
    REQUIRE(rows.size() == 3);
    const auto prjRow = row("BASIC", false);
    CHECK(prjRow.foreign);
    CHECK(prjRow.location == "BASIC.PRJ");
    const auto v1Row = row("Basic", true);
    CHECK(v1Row.location == "V1");
    CHECK_FALSE(v1Row.foreign);
    const auto mine = row("Mine", true);

    bool ok = false;
    std::string why;
    const auto open = [&](const gui::screens::ProjectEntry& e) {
        src.open(e, {}, [&](bool k, std::string w, std::vector<std::string>) { ok = k, why = std::move(w); });
    };
    open(prjRow); // the .PRJ extension in capitals is still a stock project, not "Project not found"
    INFO(why);
    REQUIRE(ok);
    CHECK(src.currentName() == (caseInsensitive ? "BASIC 2" : "BASIC"));
    CHECK(doc.bus().project().settings.tempo == 133);

    open(v1Row); // was "This is not a project (no manifest)": now its stock source is imported again
    INFO(why);
    REQUIRE(ok);
    CHECK(src.currentName() == (caseInsensitive ? "Basic 3" : "Basic 2")); // the v1 bundle keeps its folder (v1 still opens it)
    CHECK(doc.bus().project().settings.tempo == 133);
    CHECK(fs::is_regular_file(doc.projectsDir() / "Basic.sixteen" / "project.json"));

    open(mine);
    CHECK_FALSE(ok);
    CHECK(why.find("freesp16 v1") != std::string::npos);
    CHECK(why.find("no manifest") == std::string::npos);
}
