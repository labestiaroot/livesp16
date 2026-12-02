#include "app/Document.h"

#include "base/Log.h"
#include "model/Project.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"

#include <system_error>

namespace app
{
namespace fs = std::filesystem;
namespace store = services::store;

namespace
{
// A standby's failed write: `what` for the screen, the cause for the log.
base::Result<void> standbyFailure(const char* what, const base::Error& e)
{
    return base::Result<void>::failure(what, e.detail.empty() ? e.message : e.message + ": " + e.detail);
}
// A save into a bundle that was not there before it, failed: what the before-save hook wrote into it (the plug-in
// states) goes too, so no folder is left that looks like a project.
bool fresh(const fs::path& bundle)
{
    std::error_code ec;
    return ! fs::exists(bundle, ec) && ! ec;
}
void dropFresh(bool wasFresh, const fs::path& bundle)
{
    std::error_code ec;
    if (wasFresh)
        fs::remove_all(bundle, ec);
}
} // namespace

Document::Document(Config config)
    : config_(std::move(config)), resume_({systemDir(), systemDir() / "autosave"}),
      autosave_(bus_, {.folder = systemDir() / "autosave",
                       .idleIntervalMs = config_.autosaveIdleMs,
                       .threads = config_.threads})
{
    autosave_.setEnabled(config_.autosave);
    autosave_.onWritten = [](const base::Result<void>& r)
    {
        if (r)
            APP_LOG_DEBUG("doc", "autosaved");
    };
}

Document::~Document() = default;

void Document::target(fs::path bundle)
{
    bundle_ = std::move(bundle);
    name_ = bundle_.empty() ? std::string("Untitled") : bundle_.stem().string();
    autosave_.setTarget(name_, bundle_);
}

std::vector<std::string> Document::start(double nowMs)
{
    std::vector<std::string> log;
    startedMs_ = nowMs;
    std::error_code ec;
    fs::create_directories(projectsDir(), ec);
    store::AtomicWriter::recoverLeftovers(projectsDir()); // a save the last session did not finish
    const auto d = resume_.atStartup(config_.resume);
    if (! d.message.empty())
        log.push_back(d.message);
    if (d.kind != store::StartupDecision::Kind::Resume)
    {
        newProject();
        settled_ = true;
        log.push_back("new project");
        return log;
    }
    if (auto r = resume_.beginLoad(); ! r)
        log.push_back(r.error().message);
    auto opened = store::openBundle(d.source);
    resume_.endLoad(opened.ok());
    if (! opened)
    {
        resume_.setAside();
        newProject();
        settled_ = true;
        log.push_back("the last project did not open (" + opened.error().message + "): new project");
        return log;
    }
    readOnly_ = opened.value().readOnly;
    bus_.replaceProject(std::move(opened.value().project));
    target(d.identity);
    selection_ = d.selection;
    log.push_back("resumed " + d.identity.string());
    for (const auto& w : opened.value().report.warnings)
        log.push_back(w);
    if (d.newerAutosave)
        if (auto copy = store::openBundle(*d.newerAutosave); copy.ok())
        {
            bus_.replaceProject(std::move(copy.value().project));
            bus_.markModified(edit::DirtyChunks::all());
            log.push_back("restored the unsaved changes of the last session (autosave)");
        }
    return log;
}

void Document::frame(double nowMs, bool playing)
{
    bus_.flush();
    autosave_.tick(nowMs, playing);
    if (! settled_ && nowMs - startedMs_ >= store::Resume::kSettleMs)
    {
        resume_.settle();
        settled_ = true;
    }
}

void Document::newProject()
{
    bus_.replaceProject(nullptr);
    readOnly_ = false;
    selection_ = {};
    target({});
}

base::Result<void> Document::open(const fs::path& bundle)
{
    auto opened = store::openBundle(bundle);
    if (! opened)
        return base::Result<void>::failure(opened.error().message, opened.error().detail);
    readOnly_ = opened.value().readOnly;
    bus_.replaceProject(std::move(opened.value().project));
    target(bundle);
    selection_ = {};
    (void) resume_.markLoaded(bundle_, selection_);
    return {};
}

base::Result<void> Document::save()
{
    if (readOnly_)
        return base::Result<void>::failure("This project is read-only (saved by a newer livesp16)");
    const bool hadBundle = ! bundle_.empty();
    const auto previous = bundle_;
    if (bundle_.empty())
    {
        std::error_code ec;
        auto path = projectsDir() / (name_ + ".sixteen");
        for (int n = 2;; ++n)
        {
            ec.clear();
            if (! fs::exists(path, ec))
                break;
            path = projectsDir() / (name_ + " " + std::to_string(n) + ".sixteen");
        }
        if (ec && ec != std::errc::no_such_file_or_directory)
            return base::Result<void>::failure("Could not inspect projects folder",
                                               projectsDir().string() + ": " + ec.message());
        target(path);
    }
    const bool first = fresh(bundle_);
    if (beforeSave_)
        if (auto r = beforeSave_(bundle_); ! r)
        {
            dropFresh(first, bundle_);
            if (! hadBundle)
                target(previous);
            return r; // the project would name what is not there: nothing written, still to save
        }
    bus_.flush();
    const auto chunks = bus_.takeDirtyChunks();
    store::SaveOptions options;
    options.dirty = {chunks.project, chunks.scenes};
    if (auto r = store::saveBundle(bus_.project(), bundle_, options); ! r)
    {
        bus_.markModified(chunks); // still to write
        dropFresh(first, bundle_);
        if (! hadBundle)
            target(previous);
        return r;
    }
    bus_.checkpoint();
    autosave_.onSaved();
    (void) resume_.markLoaded(bundle_, selection_);
    return {};
}

base::Result<void> Document::saveAs(const fs::path& bundle)
{
    if (readOnly_)
        return base::Result<void>::failure("This project is read-only (saved by a newer livesp16)");
    const bool first = fresh(bundle);
    if (beforeSave_)
        if (auto r = beforeSave_(bundle); ! r) // while bundle() is still the open file
        {
            dropFresh(first, bundle);
            return r;
        }
    const auto previous = bundle_;
    target(bundle);
    bus_.flush();
    const auto chunks = bus_.takeDirtyChunks();
    if (auto r = store::saveBundle(bus_.project(), bundle_); ! r) // every chunk: a new file
    {
        bus_.markModified(chunks);
        target(previous);
        dropFresh(first, bundle);
        return r;
    }
    bus_.checkpoint();
    autosave_.onSaved();
    (void) resume_.markLoaded(bundle_, selection_);
    return {};
}

base::Result<void> Document::create(const fs::path& bundle)
{
    newProject();
    return saveAs(bundle);
}

void Document::moved(const fs::path& bundle)
{
    target(bundle);
    (void) resume_.markLoaded(bundle_, selection_);
}

void Document::shutdown()
{
    if (bus_.dirty())
    {
        bus_.flush();
        if (auto r = autosave_.writeBlocking(); ! r)
            APP_LOG_ERROR("doc", "autosave at shutdown: %s", r.error().message.c_str());
        else
            APP_LOG_INFO("doc", "unsaved changes kept in %s", autosave_.file().string().c_str());
    }
    if (auto r = resume_.updateSelection(selection_); ! r)
        APP_LOG_WARN("doc", "resume state at shutdown: %s", r.error().message.c_str());
    resume_.settle(); // a clean exit is not an early one
}

base::Result<void> Document::prepareStandby()
{
    bus_.flush();
    if (bus_.dirty())
        if (auto r = autosave_.writeBlocking(); ! r)
            return standbyFailure("Could not write the unsaved changes", r.error());
    if (auto r = resume_.updateSelection(selection_); ! r)
        return standbyFailure("Could not write the resume state", r.error());
    resume_.settle();
    return {};
}

std::string Document::describe() const
{
    return name_ + (bundle_.empty() ? std::string(" (never saved)") : " at " + bundle_.string()) +
           (bus_.dirty() ? ", unsaved changes" : ", saved") + (readOnly_ ? ", read-only" : "") + ", undo " +
           std::to_string(bus_.history().undoDepth()) + "\n";
}
} // namespace app
