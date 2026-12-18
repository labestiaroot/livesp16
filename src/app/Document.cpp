#include "app/Document.h"

#include "base/Log.h"
#include "base/os/Thread.h"
#include "base/threads/Spawn.h"
#include "model/Project.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"

#include <atomic>
#include <memory>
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
        else
            APP_LOG_WARN("doc", "autosave failed: %s", r.error().message.c_str());
    };
}

// A save between prepareSave() (UI thread) and finishSave() (UI thread); run() writes, on a worker or the caller.
struct Document::SaveJob
{
    std::unique_ptr<model::Project> snapshot;
    fs::path bundle, previous; // previous: the file before a SAVE AS / first SAVE (the document's again when it fails)
    store::SaveOptions options;
    edit::DirtyChunks chunks {}; // taken from the bus: marked again when the save fails
    std::uint64_t state = 0;     // the bus's state in the snapshot: the clean one once written
    store::Selection selection {};
    bool fresh = false, revertTarget = false;
    SaveDone done;
    base::Result<void> result;
    std::atomic<bool> finished {false};
    base::os::Thread thread;

    void run(store::Resume& resume)
    {
        result = store::saveBundle(*snapshot, bundle, options);
        if (result)
            (void) resume.markLoaded(bundle, selection);
        finished.store(true, std::memory_order_release);
    }
};

Document::~Document()
{
    if (job_)
        (void) finishSave(false); // the UI that asked is gone
}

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
    if (job_ && job_->finished.load(std::memory_order_acquire))
        (void) finishSave(true);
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
    waitForSave();
    bus_.replaceProject(nullptr);
    readOnly_ = false;
    selection_ = {};
    target({});
}

base::Result<void> Document::open(const fs::path& bundle)
{
    waitForSave();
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

base::Result<void> Document::prepareSave(const fs::path& bundle, bool as)
{
    waitForSave();
    if (readOnly_)
        return base::Result<void>::failure("This project is read-only (saved by a newer livesp16)");
    auto job = std::make_unique<SaveJob>();
    const bool hadBundle = ! bundle_.empty();
    const auto previous = bundle_;
    if (as)
        job->bundle = bundle;
    else
    {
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
        job->bundle = bundle_;
    }
    job->fresh = fresh(job->bundle);
    if (beforeSave_)
        if (auto r = beforeSave_(job->bundle); ! r) // for SAVE AS while bundle() is still the open file
        {
            dropFresh(job->fresh, job->bundle);
            if (! as && ! hadBundle)
                target(previous);
            return r; // the project would name what is not there: nothing written, still to save
        }
    if (as)
    {
        job->revertTarget = true;
        job->previous = previous;
        target(job->bundle);
    }
    else if (! hadBundle)
    {
        job->revertTarget = true;
        job->previous = previous;
    }
    bus_.flush();
    job->chunks = bus_.takeDirtyChunks();
    if (! as) // SAVE AS: every chunk, a new file
        job->options.dirty = {job->chunks.project, job->chunks.scenes};
    if (companions_)
        job->options.folders.push_back(companions_(bus_.project()));
    job->state = bus_.beginCheckpoint();
    job->snapshot = std::make_unique<model::Project>(bus_.project());
    job->selection = selection_;
    job_ = std::move(job);
    return {};
}

base::Result<void> Document::finishSave(bool notify)
{
    auto job = std::move(job_);
    if (job->thread.joinable())
        job->thread.join();
    if (job->result)
    {
        bus_.checkpointAt(job->state);
        autosave_.onSaved(bus_.dirty() ? bus_.dirtyChunks() : edit::DirtyChunks {}); // edits made meanwhile
    }
    else
    {
        bus_.markModified(job->chunks); // still to write
        if (job->revertTarget)
            target(job->previous);
        dropFresh(job->fresh, job->bundle);
    }
    if (notify && job->done)
        job->done(job->result);
    return job->result;
}

void Document::waitForSave()
{
    if (job_)
        (void) finishSave(true);
}

base::Result<void> Document::save()
{
    if (auto r = prepareSave({}, false); ! r)
        return r;
    job_->run(resume_);
    return finishSave(false);
}

base::Result<void> Document::saveAs(const fs::path& bundle)
{
    if (auto r = prepareSave(bundle, true); ! r)
        return r;
    job_->run(resume_);
    return finishSave(false);
}

void Document::saveInBackground(const fs::path& bundle, SaveDone done)
{
    if (auto r = prepareSave(bundle, ! bundle.empty()); ! r)
    {
        if (done)
            done(r);
        return;
    }
    job_->done = std::move(done);
    auto body = [raw = job_.get(), &resume = resume_] { raw->run(resume); };
    auto started = config_.threads != nullptr
                       ? base::threads::spawn(*config_.threads, base::threads::Role::Worker, body, "save")
                       : base::os::Thread::start({.name = "save"}, body);
    if (started)
        job_->thread = std::move(started.value());
    else
        job_->run(resume_); // no thread: written here, finished by the next frame()
}

base::Result<void> Document::create(const fs::path& bundle)
{
    newProject();
    return saveAs(bundle);
}

void Document::moved(const fs::path& bundle)
{
    waitForSave();
    target(bundle);
    (void) resume_.markLoaded(bundle_, selection_);
}

void Document::shutdown()
{
    if (job_)
        (void) finishSave(false); // leaving: no screen to tell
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
    if (job_)
        (void) finishSave(false); // a failed save stays unsaved: written below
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
