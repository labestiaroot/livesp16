// PROJECT / OPEN / DELETE (PRJ-001…061): the screens' ProjectSource over app::Document (the open document: open,
// save, save as, create) and domain::projects (the projects folder: list, rename, duplicate, delete into the trash).
// SAVE AS PACKAGE writes <name>.tpkg next to the bundles (domain/Packages); OPEN lists those packages too and imports
// one as a new project (its samples into Samples/[Imported]/<name>/), and the stock .prj / .tpkg files of the unit's
// stock disk (INTERNAL), the removable volumes (a stick from the stock firmware) and the projects folder: OPEN imports
// a .prj as a new project, its samples used where they are. A freesp16 v1 bundle (V1 badge) opens by importing its
// stock source again. SAVE TO USB saves the bundle into <stick>/livesp16-projects (the open file from then on), and OPEN
// lists the bundles there with the stick's badge. SAVE, SAVE AS and SAVE TO USB write in the background (Document::
// saveInBackground: their completion runs from a later frame); the other jobs finish at once, inside the call. OPEN and
// CREATE NEW are refused while the sampling session
// holds the project (AppContext::projectChangeBlocked: a live take not saved or unloaded, a take still recording).
// Without a document (tests, a tool) the "project" view is not registered and the screens show their unavailable
// state.
#include "app/Document.h"
#include "app/SampleHost.h"
#include "app/UiRouter.h"
#include "app/views/frame/FrameParts.h"
#include "domain/Packages.h"
#include "domain/Projects.h"
#include "gui/core/UiState.h"
#include "hal/Platform.h"
#include "gui/screens/project/ProjectSource.h"
#include "model/Project.h"
#include "services/interop/sp16/StockPackage.h"
#include "services/library/Locations.h"

#include "base/Limits.h"
#include "base/os/File.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <optional>
#include <system_error>

namespace app::frame
{
namespace
{
namespace fs = std::filesystem;
namespace pj = domain::projects;
namespace sp = services::interop::sp16;
using gui::screens::ProjectEntry;
using gui::screens::ProjectSort;
using gui::screens::SaveTarget;

constexpr const char* kUsbProjectsFolder = "livesp16-projects";       // SAVE TO USB, at the stick's root
constexpr const char* kLegacyUsbProjectsFolder = "freesp16-projects"; // read-only discovery of legacy USB bundles

std::int64_t nowSeconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

class DocumentProjects final : public gui::screens::ProjectSource
{
public:
    DocumentProjects(Document& doc, SampleHost* samples, AppContext& context)
        : doc_(doc), samples_(samples), context_(context)
    {
    }

    std::vector<ProjectEntry> list(ProjectSort sort) override
    {
        std::vector<ProjectEntry> out;
        const auto now = nowSeconds();
        for (auto& info : pj::list(doc_.projectsDir()))
        {
            ProjectEntry e;
            e.name = info.name;
            e.modified = pj::modifiedText(info.modifiedSeconds, now);
            e.modifiedKey = info.modifiedSeconds;
            e.scenes = info.scenesWithContent;
            e.path = info.path.string();
            if (info.v1)
            {
                e.v1 = true;
                e.location = "V1";
            }
            out.push_back(std::move(e));
        }
        for (auto& usb : onUsb(now)) // SAVE TO USB's bundles: they open (and save) where they are
            out.push_back(std::move(usb));
        for (auto& pkg : packages(now)) // SAVE AS PACKAGE files: OPEN imports one as a new project
            out.push_back(std::move(pkg));
        for (auto& stock : stockOnVolumes(now)) // the stock disk's and sticks' projects and packages (PRJ-060)
            out.push_back(std::move(stock));
        if (sort == ProjectSort::Modified)
            std::stable_sort(out.begin(), out.end(),
                             [](const auto& a, const auto& b) { return a.modifiedKey > b.modifiedKey; });
        if (sort == ProjectSort::Name)
            std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
        return out; // pj::list: newest first
    }
    const std::string& currentName() const override { return doc_.name(); }
    bool dirty() const override { return doc_.bus().dirty(); }
    bool hasFile() const override { return ! doc_.bundle().empty(); }
    bool exists(std::string_view name) override
    {
        std::error_code ec;
        return fs::exists(pj::bundleFor(doc_.projectsDir(), name), ec);
    }
    bool existsAt(SaveTarget target, std::string_view name) override
    {
        if (target != SaveTarget::SaveTo)
            return exists(name);
        const auto usb = usbTarget();
        std::error_code ec;
        return usb && fs::exists(pj::bundleFor(usb->folder, name), ec);
    }
    std::vector<std::string> usbTargets(std::string& why) override
    {
        const auto targets = usbVolumes();
        std::vector<std::string> out;
        for (const auto& t : targets)
            out.push_back(t.badge);
        if (out.empty())
            why = projectsOnUsb() ? "Projects are already saved on this USB stick. Insert another stick to save a copy."
                                  : "No USB stick: insert one to save to it";
        if (usbChoice_ >= static_cast<int>(out.size()))
            usbChoice_ = 0;
        return out;
    }
    void chooseUsbTarget(int index) override { usbChoice_ = std::max(0, index); }
    std::string validateName(std::string_view utf8) const override
    {
        const auto why = pj::validateName(utf8);
        return why ? std::string(*why) : std::string();
    }

    void create(const std::string& name, std::function<void(bool, std::string)> done) override
    {
        if (auto why = validateName(name); ! why.empty())
            return done(false, why);
        if (exists(name))
            return done(false, "A project named " + name + " already exists");
        if (auto why = blocked(); ! why.empty())
            return done(false, why);
        const auto r = doc_.create(pj::bundleFor(doc_.projectsDir(), name));
        ++revision_;
        done(r.ok(), r ? std::string() : r.error().message);
    }

    void open(const ProjectEntry& entry, std::function<void(float)> progress,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        if (auto why = blocked(); ! why.empty())
            return done(false, why, {});
        if (entry.v1)
            return openV1(entry, std::move(progress), std::move(done));
        if (entry.foreign && pj::extensionIs(entry.path, sp::kPackageExtension))
            return openPackage(entry, std::move(progress), std::move(done));
        if (entry.foreign && pj::extensionIs(entry.path, ".prj"))
            return openStock(entry, std::move(progress), std::move(done));
        const fs::path path = entry.path.empty() ? pj::bundleFor(doc_.projectsDir(), entry.name) : fs::path(entry.path);
        std::error_code ec;
        if (! fs::is_directory(path, ec))
            return done(false, "Project not found: " + entry.name, {});
        if (progress)
            progress(0.0f);
        const auto r = doc_.open(path);
        if (progress)
            progress(1.0f);
        ++revision_;
        if (! r)
            return done(false, r.error().message, {});
        done(true, {}, missingSamples());
    }

    // In the background (Document::saveInBackground): the SAVING popup stays up and the UI keeps running until the
    // bundle is written; `done` runs from a later frame.
    void save(SaveTarget target, const std::string& name, std::function<void(float)> progress,
              std::function<void(bool, std::string)> done) override
    {
        if (doc_.saving())
            return done(false, "A save is already in progress");
        fs::path bundle; // empty: the current file
        if (target != SaveTarget::Save || ! hasFile())
        {
            if (auto why = validateName(name); ! why.empty())
                return done(false, why);
            fs::path folder = doc_.projectsDir();
            if (target == SaveTarget::SaveTo) // SAVE TO USB (PRJ-060): the bundle on the stick becomes the open file
            {
                const auto usb = usbTarget();
                if (! usb)
                {
                    std::string why;
                    (void) usbTargets(why);
                    return done(false, why);
                }
                if (usb->readOnly)
                    return done(false, "The USB stick is read-only");
                folder = usb->folder;
            }
            bundle = pj::bundleFor(folder, name); // an existing one: the screen asked to replace
        }
        if (progress)
            progress(0.0f);
        doc_.saveInBackground(bundle,
                              [this, progress = std::move(progress), done = std::move(done)](base::Result<void> r)
                              {
                                  if (progress)
                                      progress(1.0f);
                                  ++revision_;
                                  done(r.ok(), r ? std::string() : r.error().message);
                              });
    }

    void savePackage(const std::string& name, std::function<void(bool, std::string)> done) override
    {
        const auto roots = sampleRoots();
        const auto r = domain::packages::savePackage(
            doc_.bus().project(), name, doc_.projectsDir(),
            [&roots](const model::SampleRef& ref) { return services::library::resolveSamplePath(ref.path, roots); });
        if (! r)
            return done(false, r.error().message);
        std::string text = "Saved " + r.value().file.filename().string();
        if (r.value().missing > 0)
            text += " (" + std::to_string(r.value().missing) + " missing sample" + (r.value().missing > 1 ? "s" : "") +
                    " left out)";
        done(true, text);
    }

    std::string sceneExportName() const override
    {
        const auto& p = doc_.bus().project();
        const int s = currentScene();
        const auto& name = p.scenes[static_cast<std::size_t>(s)].name;
        if (! name.empty())
            return name;
        char buf[24]{};
        std::snprintf(buf, sizeof buf, "R%02d", s + 1);
        return std::string(buf);
    }
    void exportScene(const std::string& name, std::function<void(bool, std::string)> done) override
    {
        const auto roots = sampleRoots();
        const auto r = domain::packages::exportScene(
            doc_.bus().project(), currentScene(), name, scenesDir(),
            [&roots](const model::SampleRef& ref) { return services::library::resolveSamplePath(ref.path, roots); });
        if (! r)
            return done(false, r.error().message);
        std::string text = "Saved " + r.value().file.filename().string();
        if (r.value().missing > 0)
            text += " (" + std::to_string(r.value().missing) + " missing sample" + (r.value().missing > 1 ? "s" : "") +
                    " left out)";
        done(true, text);
    }
    std::vector<ProjectEntry> scenePacks() override
    {
        auto out = filesIn(scenesDir(), sp::kScenePackExtension, nowSeconds());
        for (auto& e : out)
            e.scenes = 1;
        std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.modifiedKey > b.modifiedKey; });
        return out;
    }
    void importScene(const ProjectEntry& entry, std::function<void(bool, std::string)> done) override
    {
        auto im = sp::importScenePackageFile(entry.path, dataRoot());
        if (! im)
            return done(false, im.error().message);
        const int scene = currentScene();
        char rackTag[24]{};
        std::snprintf(rackTag, sizeof rackTag, "R%02d", scene + 1);
        if (! domain::packages::importScene(doc_.bus(), scene, *im.value().project))
            return done(true, std::string(rackTag) + " already holds " + entry.name);
        done(true, "Imported " + im.value().folder + " into " + std::string(rackTag));
    }

    bool remove(const ProjectEntry& entry, std::string& error) override
    {
        const fs::path path = pathOf(entry);
        if (! doc_.bundle().empty() && path == doc_.bundle())
            return fail(error, "The open project cannot be deleted");
        const auto r = pj::remove(path, doc_.systemDir() / "trash");
        ++revision_;
        return r ? true : fail(error, r.error().message);
    }
    bool rename(const ProjectEntry& entry, const std::string& name, std::string& error) override
    {
        const fs::path path = pathOf(entry);
        const auto r = pj::rename(path, name);
        if (! r)
            return fail(error, r.error().message);
        if (! doc_.bundle().empty() && path == doc_.bundle())
            doc_.moved(r.value());
        ++revision_;
        return true;
    }
    bool duplicate(const ProjectEntry& entry, std::string& error) override
    {
        const auto r = pj::duplicate(pathOf(entry));
        ++revision_;
        return r ? true : fail(error, r.error().message);
    }
    std::uint32_t revision() const override { return revision_; }

private:
    // The .tpkg files in the projects folder (manual A p.74: packages are listed with the projects), and the stock .prj
    // files copied there.
    std::vector<ProjectEntry> packages(std::int64_t now) const
    {
        auto out = filesIn(doc_.projectsDir(), sp::kPackageExtension, now);
        for (auto& prj : filesIn(doc_.projectsDir(), ".prj", now))
            out.push_back(std::move(prj));
        return out;
    }
    // <data>: $Lib, where Samples/ is (the stock disk layout: Samples/[Imported]/… for packages and scene files).
    fs::path dataRoot() const
    {
        const auto roots = sampleRoots();
        return roots.library.empty() ? doc_.projectsDir().parent_path() : roots.library;
    }
    fs::path scenesDir() const { return doc_.projectsDir().parent_path() / "Scenes"; } // the unit's Scenes folder
    services::library::SampleRoots sampleRoots() const
    {
        services::library::SampleRoots roots;
        if (samples_ != nullptr)
            roots = samples_->tracks().roots();
        roots.bundle = doc_.bundle();
        return roots;
    }
    // The files `folder` holds with `extension` as reference entries (never written by the screens).
    static std::vector<ProjectEntry> filesIn(const fs::path& folder, std::string_view extension, std::int64_t now)
    {
        std::vector<ProjectEntry> out;
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; ! ec && it != end; it.increment(ec))
        {
            const auto& p = it->path();
            if (! pj::extensionIs(p, extension) || ! it->is_regular_file(ec) || p.filename().string()[0] == '.')
                continue;
            ProjectEntry e;
            e.name = p.stem().string();
            const auto when = fs::last_write_time(p, ec);
            e.modifiedKey = ec ? 0
                               : std::chrono::duration_cast<std::chrono::seconds>(
                                     std::chrono::file_clock::to_sys(when).time_since_epoch())
                                     .count();
            e.modified = pj::modifiedText(e.modifiedKey, now);
            e.path = p.string();
            e.foreign = true; // imported as a new project, never written
            e.location = p.filename().string();
            out.push_back(std::move(e));
        }
        return out;
    }

    // The volumes that can hold stock projects: the unit's stock disk (INTERNAL, the eMMC the stock firmware saves to:
    // PIONEER DJ SAMPLER/Projects) and the removable volumes.
    std::vector<hal::Volume> stockVolumes() const
    {
        std::vector<hal::Volume> out;
        if (context_.platform == nullptr)
            return out;
        for (auto& v : context_.platform->storage().volumes())
            if ((v.removable || v.id == "internal") && ! v.mountPoint.empty())
                out.push_back(std::move(v));
        return out;
    }

    // The stock files on the stock disk and the removable volumes, as reference entries with the volume's badge.
    std::vector<ProjectEntry> stockOnVolumes(std::int64_t now) const
    {
        std::vector<ProjectEntry> out;
        for (const auto& v : stockVolumes())
        {
            for (const auto& f : pj::stockFiles(v.mountPoint))
            {
                ProjectEntry e;
                e.name = f.name;
                e.modifiedKey = f.modifiedSeconds;
                e.modified = pj::modifiedText(f.modifiedSeconds, now);
                e.path = f.path.string();
                e.foreign = true;
                e.external = v.removable;
                e.location = v.label.empty() ? std::string(v.removable ? "USB" : "INTERNAL") : v.label;
                out.push_back(std::move(e));
            }
        }
        return out;
    }

    // SAVE TO USB's places: <stick>/livesp16-projects on each removable volume (beside the boot menu's data;
    // not PIONEER DJ SAMPLER/Projects, where the stock firmware keeps its .prj files). A volume the projects folder is
    // on (or a system/boot-stick volume) is left out (SAVE already writes there), and a volume mounted twice counts once.
    struct UsbProjects
    {
        fs::path mountPoint;
        fs::path folder;
        std::string badge;
        bool readOnly = false;
    };
    static std::optional<std::uint64_t> deviceOf(const fs::path& p)
    {
        auto id = base::os::volumeId(p.string());
        return id ? std::optional<std::uint64_t>(id.value()) : std::nullopt;
    }
    std::optional<std::uint64_t> projectsDevice() const
    {
        if (const auto d = deviceOf(doc_.projectsDir()))
            return d;
        return deviceOf(doc_.projectsDir().parent_path());
    }
    std::vector<hal::Volume> removableVolumes() const
    {
        std::vector<hal::Volume> out;
        if (context_.platform == nullptr)
            return out;
        for (auto& v : context_.platform->storage().volumes())
            if (v.removable && ! v.mountPoint.empty())
                out.push_back(std::move(v));
        return out;
    }
    bool projectsOnUsb() const
    {
        const auto projects = projectsDevice();
        for (const auto& v : removableVolumes())
            if (v.system || (projects && deviceOf(v.mountPoint) == projects))
                return true;
        return false;
    }
    std::vector<UsbProjects> usbVolumes() const
    {
        std::vector<UsbProjects> out;
        std::vector<std::uint64_t> seen;
        if (const auto projects = projectsDevice())
            seen.push_back(*projects);
        for (const auto& v : removableVolumes())
        {
            if (v.system)
            {
                if (const auto dev = deviceOf(v.mountPoint))
                    seen.push_back(*dev);
                continue;
            }
            if (const auto dev = deviceOf(v.mountPoint))
            {
                if (std::find(seen.begin(), seen.end(), *dev) != seen.end())
                    continue;
                seen.push_back(*dev);
            }
            out.push_back({fs::path(v.mountPoint), fs::path(v.mountPoint) / kUsbProjectsFolder,
                           v.label.empty() ? "USB" : v.label, v.readOnly});
        }
        return out;
    }
    std::optional<UsbProjects> usbTarget() const // the one chosen (chooseUsbTarget), else the first
    {
        const auto all = usbVolumes();
        if (all.empty())
            return std::nullopt;
        return all[static_cast<std::size_t>(usbChoice_) < all.size() ? static_cast<std::size_t>(usbChoice_) : 0];
    }
    // The bundles SAVE TO USB wrote (plus legacy freesp16-projects bundles), with their volume's badge.
    std::vector<ProjectEntry> onUsb(std::int64_t now) const
    {
        std::vector<ProjectEntry> out;
        for (const auto& usb : usbVolumes())
        {
            const fs::path folders[] = {usb.folder, usb.mountPoint / kLegacyUsbProjectsFolder};
            for (const auto& folder : folders)
                for (auto& info : pj::list(folder))
                {
                    ProjectEntry e;
                    e.name = info.name;
                    e.modified = pj::modifiedText(info.modifiedSeconds, now);
                    e.modifiedKey = info.modifiedSeconds;
                    e.scenes = info.scenesWithContent;
                    e.path = info.path.string();
                    e.external = true;
                    e.v1 = info.v1.has_value();
                    e.location = info.v1 ? std::string("V1") : usb.badge;
                    out.push_back(std::move(e));
                }
        }
        return out;
    }

    // A free bundle name for an import: "<name>", "<name> 2", …
    fs::path newBundle(const std::string& base) const
    {
        std::string name = base;
        std::error_code ec;
        for (int n = 2; fs::exists(pj::bundleFor(doc_.projectsDir(), name), ec); ++n)
            name = base + " " + std::to_string(n);
        return pj::bundleFor(doc_.projectsDir(), name);
    }

    // OPEN of a stock .prj: imported into a new bundle (its samples used where they are, on the stick), then opened.
    void openStock(const ProjectEntry& entry, std::function<void(float)> progress,
                   std::function<void(bool, std::string, std::vector<std::string>)> done)
    {
        if (progress)
            progress(0.0f);
        const auto bundle = newBundle(entry.name);
        auto im = sp::importPrjFile(entry.path, bundle);
        if (im)
            if (const auto r = doc_.open(bundle); ! r)
                im = r.error();
        if (progress)
            progress(1.0f);
        ++revision_;
        if (! im)
            return done(false, im.error().message, {});
        done(true, {}, missingSamples());
    }

    // OPEN of a freesp16 v1 bundle: v2 cannot read v1's format, so the stock project it was imported from (by name and
    // content, on the stock disk, a stick or in the projects folder) is imported again as a new project.
    void openV1(const ProjectEntry& entry, std::function<void(float)> progress,
                std::function<void(bool, std::string, std::vector<std::string>)> done)
    {
        const auto v1 = pj::v1Bundle(entry.path);
        if (! v1 || v1->file.empty())
            return done(false,
                        entry.name + " was saved by freesp16 v1, which this version cannot open. In v1, export it as "
                                     "a stock project (PROJECT EXPORT .PRJ) and open that.",
                        {});
        std::vector<pj::StockFile> files;
        for (const auto& v : stockVolumes())
            for (auto& f : pj::stockFiles(v.mountPoint))
                files.push_back(std::move(f));
        for (const auto& prj : filesIn(doc_.projectsDir(), ".prj", 0))
            files.push_back({prj.name, prj.path, 0, false});
        const auto source = pj::stockSourceOf(*v1, files);
        if (! source)
            return done(false,
                        entry.name + " was saved by freesp16 v1, which this version cannot open, and its stock "
                                     "project " + v1->file + " is not on INTERNAL or a USB stick.",
                        {});
        auto stock = entry;
        stock.path = source->string();
        stock.v1 = false;
        stock.foreign = true;
        openStock(stock, std::move(progress), std::move(done));
    }

    // OPEN of a package: its samples to <data>/Samples/[Imported]/<name>/, its project into a new bundle
    // ("<name>", "<name> 2", … when taken), which then opens.
    void openPackage(const ProjectEntry& entry, std::function<void(float)> progress,
                     std::function<void(bool, std::string, std::vector<std::string>)> done)
    {
        if (progress)
            progress(0.0f);
        const fs::path disk = dataRoot();
        const auto bundle = newBundle(entry.name);
        auto im = sp::openPackageFile(entry.path, disk, bundle);
        if (! im)
        {
            if (progress)
                progress(1.0f);
            return done(false, im.error().message, {});
        }
        const auto r = doc_.open(bundle);
        if (progress)
            progress(1.0f);
        ++revision_;
        if (! r)
            return done(false, r.error().message, {});
        done(true, {}, missingSamples());
    }

    fs::path pathOf(const ProjectEntry& e) const
    {
        return e.path.empty() ? pj::bundleFor(doc_.projectsDir(), e.name) : fs::path(e.path);
    }
    static bool fail(std::string& error, std::string why)
    {
        error = std::move(why);
        return false;
    }
    // PRJ-040/041: the pool entries whose file is not where the project says (their tracks stay silent).
    std::vector<std::string> missingSamples() const
    {
        services::library::SampleRoots roots;
        if (samples_ != nullptr)
            roots = samples_->tracks().roots();
        roots.bundle = doc_.bundle();
        std::vector<std::string> missing;
        for (const auto& ref : doc_.bus().project().samples)
        {
            const auto file = services::library::resolveSamplePath(ref.path, roots);
            std::error_code ec;
            if (! file || ! fs::is_regular_file(*file, ec))
                missing.push_back(ref.name.empty() ? ref.path : ref.name);
        }
        return missing;
    }

    // Why the open project may not be replaced now ("" = it may; AppContext::projectChangeBlocked).
    std::string blocked() const
    {
        return context_.projectChangeBlocked ? context_.projectChangeBlocked() : std::string();
    }
    // The scene the screens show (focusedScene when focused, else the context bar's), else the project's stored one.
    int currentScene() const
    {
        if (const auto* st = context_.state())
            return st->focusedScene >= 0 ? (st->focusedScene & (base::kScenes - 1))
                                         : ((st->scene - 1) & (base::kScenes - 1));
        return std::clamp(doc_.bus().project().settings.currentScene, 0, base::kScenes - 1);
    }

    Document& doc_;
    SampleHost* samples_;
    AppContext& context_;
    std::uint32_t revision_ = 1;
    int usbChoice_ = 0; // SAVE TO USB: which of usbVolumes()
};

struct ProjectState
{
    std::unique_ptr<DocumentProjects> source;
    gui::screens::ProjectView view;
};
} // namespace

void registerProjectViews(UiRouter& router, AppContext& context)
{
    if (context.document == nullptr)
        return;
    auto state = std::make_shared<ProjectState>();
    state->source = std::make_unique<DocumentProjects>(*context.document, context.samples, context);
    state->view.source = state->source.get();
    router.addView(params::RouteId::Project, [state] { return static_cast<const void*>(&state->view); });
}
} // namespace app::frame
