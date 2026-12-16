#include "services/store/Resume.h"

#include "base/os/File.h"
#include "base/os/Process.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Autosave.h"
#include "services/store/Cbor.h"

#include <algorithm>
#include <cstdio>
#include <random>
#include <system_error>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

namespace
{
constexpr const char* kResumeFormat = "freesp16-resume";

bool hasProject(const fs::path& bundle)
{
    std::error_code ec;
    return ! bundle.empty() && fs::is_regular_file(bundle / "manifest.cbor", ec);
}

std::string uniqueAsideSuffix()
{
    std::random_device random;
    char hex[9];
    std::snprintf(hex, sizeof hex, "%08x", static_cast<unsigned>(random()));
    return std::string(".aside-") + std::to_string(base::os::processId()) + "-" + hex;
}

void syncParentBestEffort(const fs::path& p)
{
    const fs::path parent = p.parent_path();
    if (parent.empty())
        return;
    std::error_code ec;
    if (fs::exists(parent, ec))
        static_cast<void>(base::os::syncDirectory(parent.string()));
}

// Atomic swap: never remove_all(destination) before rename succeeds. A conflicting destination is
// moved aside first; on success the aside is removed and both parents are synced, on rename failure
// the aside is restored when possible so no project is lost.
void replaceMove(const fs::path& from, const fs::path& to)
{
    std::error_code ec;
    if (! fs::exists(from, ec) || ec)
        return;
    if (from == to)
        return;
    const bool hadDest = fs::exists(to, ec) && ! ec;
    fs::path aside;
    if (hadDest)
    {
        aside = to.parent_path() / (to.filename().string() + uniqueAsideSuffix());
        fs::rename(to, aside, ec);
        if (ec)
            return; // destination kept: never delete it to make room
    }
    fs::rename(from, to, ec);
    if (ec)
    {
        if (hadDest && ! aside.empty())
        {
            std::error_code restoreEc;
            fs::rename(aside, to, restoreEc); // best effort: put the destination back
            if (restoreEc)
            {
                // Aside keeps the destination's bytes; drop the unmoved source so boot never sees both.
                std::error_code dropEc;
                fs::remove_all(from, dropEc);
            }
        }
        else
        {
            std::error_code dropEc;
            fs::remove_all(from, dropEc); // never leave it where the next start would find it again
        }
        syncParentBestEffort(to);
        syncParentBestEffort(from);
        return;
    }
    if (hadDest && ! aside.empty())
    {
        std::error_code dropEc;
        fs::remove_all(aside, dropEc);
    }
    syncParentBestEffort(to);
    syncParentBestEffort(from);
}

int bounded(const cbor::Value* v, int lo, int hi)
{
    return v != nullptr && v->isInt() ? static_cast<int>(std::clamp<std::int64_t>(v->asInt(), lo, hi)) : lo;
}
} // namespace

Resume::Resume(Config config) : config_(std::move(config)) {}

std::optional<Resume::Record> Resume::read() const
{
    auto bytes = base::os::readFile(resumeFile().string(), 64 * 1024);
    if (! bytes)
        return std::nullopt;
    auto v = cbor::decode(bytes.value(), {.depth = 8});
    if (! v || ! v.value().isMap())
        return std::nullopt;
    const auto& m = v.value();
    const auto* format = m.find(1);
    const auto* project = m.find(2);
    if (format == nullptr || ! format->isText() || format->asText() != kResumeFormat || project == nullptr ||
        ! project->isText() || project->asText().empty() || ! fs::path(project->asText()).is_absolute())
        return std::nullopt;
    Record r;
    r.project = fs::path(project->asText());
    if (const auto* s = m.find(3); s != nullptr && s->isMap())
    {
        r.selection.scene = bounded(s->find(1), 0, 15);
        r.selection.pattern = bounded(s->find(2), 0, 15);
        r.selection.track = bounded(s->find(3), 0, 15);
        if (const auto* screen = s->find(4); screen != nullptr && screen->isText())
            r.selection.screen = screen->asText().substr(0, 64);
    }
    r.earlyExits = bounded(m.find(4), 0, 1000);
    return r;
}

Result<void> Resume::write(const Record& r) const
{
    cbor::Value sel(cbor::Map {});
    sel.set(1, r.selection.scene);
    sel.set(2, r.selection.pattern);
    sel.set(3, r.selection.track);
    sel.set(4, r.selection.screen);
    cbor::Value root(cbor::Map {});
    root.set(1, kResumeFormat);
    root.set(2, r.project.string());
    root.set(3, std::move(sel));
    root.set(4, r.earlyExits);
    std::error_code ec;
    fs::create_directories(config_.systemDir, ec);
    if (ec)
        return Result<void>::failure("Could not save the resume state: cannot create " + config_.systemDir.string(),
                                     ec.message());
    const auto bytes = cbor::encode(root);
    return AtomicWriter::writeFileAtomically(resumeFile(), std::span<const std::byte>(bytes.data(), bytes.size()));
}

void Resume::quarantine()
{
    std::error_code ec;
    fs::create_directories(crashedDir(), ec);
    replaceMove(resumeFile(), crashedDir() / "resume.cbor");
    replaceMove(copyBundle(), crashedDir() / "resume.sixteen");
}

StartupDecision Resume::atStartup(bool resumeEnabled)
{
    std::lock_guard lock(mutex_);
    StartupDecision d;
    std::error_code ec;
    auto rec = read();
    if (fs::exists(guardDir(), ec))
    {
        quarantine();
        fs::remove_all(guardDir(), ec);
        syncParentBestEffort(guardDir());
        fs::remove(watchMarker(), ec);
        syncParentBestEffort(watchMarker());
        d.crashed = true;
        d.message = "The last project was not reopened: the program stopped while loading it. Its resume copy was "
                    "moved to System/crashed. A new project was started.";
        return d;
    }
    if (fs::exists(watchMarker(), ec))
    {
        fs::remove(watchMarker(), ec);
        syncParentBestEffort(watchMarker());
        if (rec)
        {
            ++rec->earlyExits;
            if (rec->earlyExits >= kMaxEarlyExits)
            {
                quarantine();
                d.crashed = true;
                d.message = "The last project was not reopened: the program stopped twice soon after opening it. "
                            "Its resume copy was moved to System/crashed. A new project was started.";
                return d;
            }
            (void) write(*rec);
        }
    }
    if (! resumeEnabled || ! rec)
        return d;
    d.selection = rec->selection;
    d.identity = rec->project;
    if (hasProject(rec->project))
        d.source = rec->project;
    else if (hasProject(copyBundle()))
    {
        d.source = copyBundle();
        d.message = "The last project was not found at " + rec->project.string() +
                    ": it was reopened from its resume copy. Save it to keep it.";
    }
    else
    {
        d.message = "The last project was not found at " + rec->project.string() + ".";
        return d;
    }
    d.kind = StartupDecision::Kind::Resume;
    d.newerAutosave = Autosave::newerThan(config_.autosaveDir, rec->project.stem().string(), rec->project);
    return d;
}

Result<void> Resume::beginLoad()
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    fs::create_directories(guardDir(), ec);
    if (ec)
        return Result<void>::failure("Could not create " + guardDir().string(), ec.message());
    (void) base::os::syncDirectory(config_.systemDir.string());
    return {};
}

void Resume::endLoad(bool ok)
{
    std::lock_guard lock(mutex_);
    if (ok)
        (void) AtomicWriter::writeFileAtomically(watchMarker(), std::string_view("resumed\n"));
    std::error_code ec;
    fs::remove_all(guardDir(), ec);
    syncParentBestEffort(guardDir());
}

void Resume::settle()
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    if (! fs::exists(watchMarker(), ec))
        return;
    fs::remove(watchMarker(), ec);
    syncParentBestEffort(watchMarker());
    if (auto rec = read(); rec && rec->earlyExits != 0)
    {
        rec->earlyExits = 0;
        (void) write(*rec);
    }
}

Result<void> Resume::markLoaded(const fs::path& bundle, const Selection& selection)
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    fs::create_directories(config_.systemDir, ec);
    if (ec)
        return Result<void>::failure("Could not save the resume state: cannot create " + config_.systemDir.string(),
                                     ec.message());
    const auto old = read();
    Result<void> copied;
    if (hasProject(bundle))
    {
        // The project's own files only: samples and plugin states stay where the project has them.
        AtomicWriter copy(copyBundle());
        copied = copy.carryOver(bundle,
                                [](const fs::path& rel)
                                {
                                    const auto name = rel.generic_string();
                                    return name.find('/') != std::string::npos || rel.extension() != ".cbor";
                                });
        if (copied)
            copied = copy.commit();
    }
    else if (! old || old->project != bundle)
        fs::remove_all(copyBundle(), ec); // another project's copy: never resume it under this name
    Record r;
    r.project = bundle;
    r.selection = selection;
    if (old && old->project == bundle)
        r.earlyExits = old->earlyExits;
    if (auto w = write(r); ! w)
        return w;
    return copied;
}

Result<void> Resume::updateSelection(const Selection& selection)
{
    std::lock_guard lock(mutex_);
    auto rec = read();
    if (! rec)
        return {};
    rec->selection = selection;
    return write(*rec);
}

void Resume::setAside()
{
    std::lock_guard lock(mutex_);
    quarantine();
    std::error_code ec;
    fs::remove(watchMarker(), ec);
    syncParentBestEffort(watchMarker());
}

void Resume::forget()
{
    std::lock_guard lock(mutex_);
    std::error_code ec;
    fs::remove(resumeFile(), ec);
    syncParentBestEffort(resumeFile());
    fs::remove_all(copyBundle(), ec);
    syncParentBestEffort(copyBundle());
    fs::remove(watchMarker(), ec);
    syncParentBestEffort(watchMarker());
}
} // namespace services::store
