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
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "hal/Platform.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <filesystem>
#include <span>

namespace fs = std::filesystem;

namespace
{
struct FakeStick
{
    fs::path path;
    std::string label;
    bool readOnly = false;
    bool system = false;
};

// The headless platform with configurable removable USB volumes.
class StickPlatform final : public hal::Platform
{
public:
    StickPlatform(std::unique_ptr<hal::Platform> base, std::vector<FakeStick> sticks)
        : base_(std::move(base)), storage_(base_->storage(), std::move(sticks))
    {
    }
    std::string_view id() const noexcept override { return base_->id(); }
    std::string describe() const override { return base_->describe(); }
    hal::Capabilities caps() const noexcept override { return base_->caps(); }
    const hal::BoardProfile& board() const noexcept override { return base_->board(); }
    hal::Clock& clock() noexcept override { return base_->clock(); }
    hal::AudioSystem& audio() noexcept override { return base_->audio(); }
    hal::MidiSystem& midi() noexcept override { return base_->midi(); }
    hal::Storage& storage() noexcept override { return storage_; }
    hal::Power& power() noexcept override { return base_->power(); }
    hal::Sensors& sensors() noexcept override { return base_->sensors(); }
    hal::SystemTuning& tuning() noexcept override { return base_->tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return base_->threadMap(); }

private:
    class Storage final : public hal::Storage
    {
    public:
        Storage(hal::Storage& base, std::vector<FakeStick> sticks) : base_(base), sticks_(std::move(sticks)) {}
        hal::StoragePaths paths() const override { return base_.paths(); }
        std::vector<hal::Volume> volumes() override
        {
            std::vector<hal::Volume> out;
            for (std::size_t i = 0; i < sticks_.size(); ++i)
            {
                hal::Volume v;
                v.id = "sd" + std::string(1, static_cast<char>('a' + i)) + "1";
                v.label = sticks_[i].label.empty() ? ("STICK " + std::to_string(i + 1)) : sticks_[i].label;
                v.mountPoint = sticks_[i].path.string();
                v.fileSystem = "vfat";
                v.removable = true;
                v.readOnly = sticks_[i].readOnly;
                v.system = sticks_[i].system;
                out.push_back(std::move(v));
            }
            return out;
        }

    private:
        hal::Storage& base_;
        std::vector<FakeStick> sticks_;
    };
    std::unique_ptr<hal::Platform> base_;
    Storage storage_;
};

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
    (void)doc.start(0);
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
    ok = false;
    src.save(gui::screens::SaveTarget::Save, "", {}, [&](bool k, std::string) { ok = k; });
    CHECK(doc.saving()); // written in the background: a frame / waitForSave finishes it
    doc.waitForSave();
    REQUIRE(ok);
    CHECK_FALSE(src.dirty());
    float shown = -1;
    ok = false;
    src.save(
        gui::screens::SaveTarget::SaveAs, "Groove_2", [&](float f) { shown = f; },
        [&](bool k, std::string) { ok = k; });
    doc.waitForSave();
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
    (void)doc.start(0);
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
    std::vector<std::string> missing{"x"};
    src.open(rows[0], {}, [&](bool k, std::string e, std::vector<std::string> m)
             { ok = k, text = std::move(e), missing = std::move(m); });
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
    (void)doc.start(0);
    app::AppContext context;
    context.bus = &doc.bus();
    context.document = &doc;
    app::UiRouter router;
    app::registerFrameArea(router, context);
    auto& src = *static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;

    CHECK(src.sceneExportName() == "R01");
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
    CHECK(text == "Imported Intro into R01");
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
    (void)doc.start(0);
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
    const auto writeText = [](const fs::path& p, std::string_view t)
    {
        fs::create_directories(p.parent_path());
        REQUIRE(base::os::writeFileSynced(p.string(), std::as_bytes(std::span(t.data(), t.size()))));
    };
    writeText(doc.projectsDir() / "Basic.sixteen" / "meta.json", R"({ "format": { "name": "sixteen-project" } })");
    writeText(doc.projectsDir() / "Basic.sixteen" / "project.json",
              R"({ "settings": {}, "origin": { "format": "sp16-prj", "file": "Basic.prj", "importer": 2 } })");
    const bool caseInsensitive = fs::exists(doc.projectsDir() / "BASIC.sixteen");
    writeText(doc.projectsDir() / "Mine.sixteen" / "project.json", R"({ "settings": {} })");

    auto rows = src.list(gui::screens::ProjectSort::Name);
    const auto row = [&rows](std::string_view name, bool v1)
    {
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
    const auto open = [&](const gui::screens::ProjectEntry& e)
    { src.open(e, {}, [&](bool k, std::string w, std::vector<std::string>) { ok = k, why = std::move(w); }); };
    open(prjRow); // the .PRJ extension in capitals is still a stock project, not "Project not found"
    INFO(why);
    REQUIRE(ok);
    CHECK(src.currentName() == (caseInsensitive ? "BASIC 2" : "BASIC"));
    CHECK(doc.bus().project().settings.tempo == 133);

    open(v1Row); // was "This is not a project (no manifest)": now its stock source is imported again
    INFO(why);
    REQUIRE(ok);
    CHECK(src.currentName() ==
          (caseInsensitive ? "Basic 3" : "Basic 2")); // the v1 bundle keeps its folder (v1 still opens it)
    CHECK(doc.bus().project().settings.tempo == 133);
    CHECK(fs::is_regular_file(doc.projectsDir() / "Basic.sixteen" / "project.json"));

    open(mine);
    CHECK_FALSE(ok);
    CHECK(why.find("freesp16 v1") != std::string::npos);
    CHECK(why.find("no manifest") == std::string::npos);
}

namespace
{
// Two sticks on two devices other than the projects': two tmpfs mounts (each its own volumeId).
std::vector<fs::path> otherDevices(const fs::path& projects)
{
    std::vector<fs::path> out;
    const auto pDev = base::os::volumeId(projects.string());
    if (! pDev)
        return out;
    std::vector<std::uint64_t> seen{pDev.value()};
    std::vector<fs::path> roots{fs::path(base::os::tempDirectory()), fs::path("/dev/shm")};
    if (const auto xdg = base::os::environment("XDG_RUNTIME_DIR"); xdg && ! xdg->empty())
        roots.emplace_back(*xdg);
    for (const auto& root : roots)
    {
        const auto dev = base::os::volumeId(root.string());
        if (! dev || std::find(seen.begin(), seen.end(), dev.value()) != seen.end())
            continue;
        std::error_code ec;
        const auto dir = root / ("livesp16-stick-" + std::to_string(base::os::processId()));
        fs::remove_all(dir, ec);
        if (! fs::create_directories(dir, ec))
            continue;
        seen.push_back(dev.value());
        out.push_back(dir);
    }
    return out;
}

struct UsbRig
{
    fs::path dir;
    std::unique_ptr<StickPlatform> platform;
    std::unique_ptr<app::Document> doc;
    app::AppContext context;
    app::UiRouter router;
    gui::screens::ProjectSource* src = nullptr;
    UsbRig(const std::string& name, std::vector<FakeStick> sticks) : dir(scratch(name))
    {
        auto created = hal::createPlatform({{"data_root", (dir / "root").string()}});
        REQUIRE(created.ok());
        platform = std::make_unique<StickPlatform>(std::move(created.value()), std::move(sticks));
        app::Document::Config dc;
        dc.dataDir = dir / "data";
        dc.autosave = false;
        doc = std::make_unique<app::Document>(dc);
        (void)doc->start(0);
        fs::create_directories(doc->projectsDir());
        context.bus = &doc->bus();
        context.document = doc.get();
        context.platform = platform.get();
        app::registerFrameArea(router, context);
        src = static_cast<const gui::screens::ProjectView*>(router.view("project"))->source;
    }
    bool save(const std::string& name, std::string& error)
    {
        bool ok = false;
        src->save(gui::screens::SaveTarget::SaveTo, name, {}, [&](bool k, std::string e) { ok = k, error = e; });
        doc->waitForSave();
        return ok;
    }
};
} // namespace

TEST_CASE("Frame area: SAVE TO USB saves into livesp16-projects, deduplicates by volumeId, and OPEN lists with badge",
          "[app][project][usb][d1.4]")
{
    const auto projects = scratch("save-to-usb-devices");
    auto sticks = otherDevices(projects);
    if (sticks.size() < 2)
        SKIP("needs two file systems other than the build folder's (tmpfs /tmp and /dev/shm)");
    const auto dupMount = sticks[0] / "bind-alias";
    fs::create_directories(dupMount);
    UsbRig rig("save-to-usb", {
                                  FakeStick{sticks[0], "STICK 1", false, false},
                                  FakeStick{dupMount, "STICK 1 DUP", false, false}, // same volumeId -> deduplicated
                                  FakeStick{sticks[1], "STICK 2", false, false},
                              });
    std::string why;
    const auto places = rig.src->usbTargets(why);
    REQUIRE(places.size() == 2);
    CHECK(places[0] == "STICK 1");
    CHECK(places[1] == "STICK 2");
    rig.src->chooseUsbTarget(1);
    std::string error;
    REQUIRE(rig.save("Live Set", error));
    const auto bundle = sticks[1] / "livesp16-projects" / "Live Set.sixteen";
    CHECK(fs::is_regular_file(bundle / "manifest.cbor"));
    CHECK_FALSE(fs::exists(sticks[0] / "livesp16-projects"));
    CHECK(rig.doc->bundle() == bundle); // the open file: SAVE writes there from now on
    CHECK(rig.src->existsAt(gui::screens::SaveTarget::SaveTo, "Live Set"));
    CHECK_FALSE(rig.src->existsAt(gui::screens::SaveTarget::SaveAs, "Live Set")); // not in the projects folder
    const auto rows = rig.src->list(gui::screens::ProjectSort::Name);
    const auto row = std::find_if(rows.begin(), rows.end(), [](const auto& e) { return e.name == "Live Set"; });
    REQUIRE(row != rows.end());
    CHECK(row->external);
    CHECK(row->location == "STICK 2");
    CHECK(fs::path(row->path) == bundle);
    for (const auto& s : sticks)
        fs::remove_all(s);
}

TEST_CASE("Frame area: SAVE TO USB refuses read-only, system/boot stick, projects' own stick, and no stick",
          "[app][project][usb][d1.4]")
{
    std::string error;
    SECTION("read-only")
    {
        auto sticks = otherDevices(scratch("save-to-usb-ro-devices"));
        if (sticks.empty())
            SKIP("needs a file system other than the build folder's");
        UsbRig rig("save-to-usb-ro", {FakeStick{sticks[0], "STICK 1", true, false}});
        CHECK_FALSE(rig.save("Live Set", error));
        CHECK(error == "The USB stick is read-only");
        CHECK_FALSE(fs::exists(sticks[0] / "livesp16-projects"));
        fs::remove_all(sticks[0]);
    }
    SECTION("system/boot-stick volume is excluded even on another device")
    {
        auto sticks = otherDevices(scratch("save-to-usb-sys-devices"));
        if (sticks.empty())
            SKIP("needs a file system other than the build folder's");
        UsbRig rig("save-to-usb-sys", {FakeStick{sticks[0], "BOOT", false, true}});
        std::string why;
        CHECK(rig.src->usbTargets(why).empty());
        CHECK(why == "Projects are already saved on this USB stick. Insert another stick to save a copy.");
        CHECK_FALSE(rig.save("Live Set", error));
        CHECK(error == why);
        fs::remove_all(sticks[0]);
    }
    SECTION("the projects' own stick: SAVE already writes there")
    {
        const auto dir = scratch("save-to-usb-same");
        UsbRig rig("save-to-usb-same", {FakeStick{dir, "DATA", false, false}}); // same volumeId as data folder
        std::string why;
        CHECK(rig.src->usbTargets(why).empty());
        CHECK(why == "Projects are already saved on this USB stick. Insert another stick to save a copy.");
        CHECK_FALSE(rig.save("Live Set", error));
        CHECK(error == why);
    }
    SECTION("no stick")
    {
        UsbRig rig("save-to-usb-none", {});
        CHECK_FALSE(rig.save("Live Set", error));
        CHECK(error == "No USB stick: insert one to save to it");
    }
}
