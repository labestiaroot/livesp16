#include "services/store/Autosave.h"

#include "base/Log.h"
#include "base/os/File.h"
#include "base/os/Thread.h"
#include "base/threads/Spawn.h"
#include "model/Project.h"
#include "services/store/Bundle.h"
#include "services/store/Cbor.h"

#include <atomic>
#include <limits>
#include <system_error>

namespace services::store
{
namespace fs = std::filesystem;
using base::Result;

struct Autosave::Job
{
    std::unique_ptr<model::Project> snapshot;
    fs::path file;
    SaveOptions options;
    edit::DirtyChunks taken;
    bool full = false;
    Result<void> result;
    std::atomic<bool> done {false};
    base::os::Thread thread;

    void run()
    {
        result = saveBundle(*snapshot, file, options);
        done.store(true, std::memory_order_release);
    }
};

Autosave::Autosave(edit::CommandBus& bus, Config config) : bus_(bus), config_(std::move(config))
{
    changes_ = bus_.subscribe(
        [this](const edit::ChangeSet& c)
        {
            if (c.touches(edit::Structure::Project))
                full_ = true;
            pending_.merge(c.dirty());
        });
}

Autosave::~Autosave()
{
    if (job_)
        job_->thread.join();
}

fs::path Autosave::fileFor(const fs::path& folder, const std::string& name)
{
    std::string safe;
    for (const char c : name)
        safe += c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20 ? '_' : c;
    if (safe.empty() || safe == "." || safe == "..")
        safe = "untitled";
    return folder / (safe + ".sixteen");
}

std::uint32_t Autosave::stampOf(const fs::path& bundle)
{
    if (bundle.empty())
        return 0;
    auto bytes = base::os::readFile((bundle / "manifest.cbor").string(), 1 << 20);
    return bytes ? crc32c(bytes.value()) : 0;
}

std::optional<Autosave::Header> Autosave::readHeader(const fs::path& copy)
{
    auto bytes = base::os::readFile((copy / kHeaderFile).string(), 64 * 1024);
    if (! bytes)
        return std::nullopt;
    auto v = cbor::decode(bytes.value(), {.depth = 8});
    if (! v || ! v.value().isMap())
        return std::nullopt;
    const auto& m = v.value();
    const auto* format = m.find(1);
    if (format == nullptr || ! format->isText() || format->asText() != "freesp16-autosave")
        return std::nullopt;
    Header h;
    if (const auto* n = m.find(2); n != nullptr && n->isText())
        h.name = n->asText();
    if (const auto* p = m.find(3); p != nullptr && p->isText())
        h.project = fs::path(p->asText());
    if (const auto* b = m.find(4);
        b != nullptr && b->isInt() && b->asInt() >= 0 && b->asInt() <= std::numeric_limits<std::uint32_t>::max())
        h.base = static_cast<std::uint32_t>(b->asInt());
    return h;
}

std::optional<fs::path> Autosave::newerThan(const fs::path& folder, const std::string& name, const fs::path& bundle)
{
    const auto copy = fileFor(folder, name);
    const auto header = readHeader(copy);
    if (! header || header->project != bundle || header->base != stampOf(bundle))
        return std::nullopt;
    std::error_code ec;
    if (! fs::is_regular_file(copy / "manifest.cbor", ec))
        return std::nullopt;
    return copy;
}

void Autosave::setTarget(std::string name, fs::path bundle)
{
    if (job_)
        job_->thread.join(), finish();
    name_ = name.empty() ? std::string("untitled") : std::move(name);
    bundle_ = std::move(bundle);
    base_ = stampOf(bundle_);
    pending_ = {};
    pendingSinceMs_.reset();
    full_ = true;
}

bool Autosave::unsaved() const noexcept { return bus_.dirty() && pending_.any(); }

void Autosave::tick(double nowMs, bool playing)
{
    if (job_ && job_->done.load(std::memory_order_acquire))
        finish();
    if (! enabled_ || job_)
        return;
    if (! bus_.dirty())
    {
        // Undone back to the saved state: the copy holds nothing worth restoring.
        if (pending_.any())
        {
            discardCopy();
            pending_ = {};
        }
        pendingSinceMs_.reset();
        return;
    }
    if (! pending_.any())
        return;
    if (! pendingSinceMs_)
        pendingSinceMs_ = nowMs;
    const double interval = playing ? std::max(config_.playingIntervalMs, config_.idleIntervalMs)
                                    : config_.idleIntervalMs;
    if (nowMs - *pendingSinceMs_ >= interval)
    {
        if (! writeNow() && pendingSinceMs_)
            pendingSinceMs_ = nowMs;
    }
}

std::shared_ptr<Autosave::Job> Autosave::prepare()
{
    auto job = std::make_shared<Job>();
    job->snapshot = std::make_unique<model::Project>(bus_.project());
    job->file = file();
    job->full = full_;
    job->taken = pending_;
    job->options.dirty = full_ ? Dirty::all() : Dirty {pending_.project, pending_.scenes};
    cbor::Value header(cbor::Map {});
    header.set(1, cbor::Value(std::string("freesp16-autosave")));
    header.set(2, cbor::Value(name_));
    header.set(3, cbor::Value(bundle_.string()));
    header.set(4, cbor::Value(static_cast<std::int64_t>(base_)));
    job->options.extraFiles.push_back({kHeaderFile, cbor::encode(header)});
    pending_ = {};
    full_ = false;
    pendingSinceMs_.reset();
    return job;
}

bool Autosave::writeNow()
{
    if (job_ || ! unsaved())
        return false;
    std::error_code ec;
    fs::create_directories(config_.folder, ec);
    if (ec)
    {
        pendingSinceMs_.reset();
        const auto err = Result<void>::failure("Could not create " + config_.folder.string(), ec.message());
        APP_LOG_WARN("autosave", "%s (%s)", err.error().message.c_str(), err.error().detail.c_str());
        if (onWritten)
            onWritten(err);
        return false;
    }
    auto job = prepare();
    auto body = [raw = job.get()] { raw->run(); };
    auto started = config_.threads != nullptr
                       ? base::threads::spawn(*config_.threads, base::threads::Role::Worker, body, "autosave")
                       : base::os::Thread::start({.name = "autosave"}, body);
    if (! started)
    {
        job->run(); // no thread: write here
        job_ = std::move(job);
        finish();
        return true;
    }
    job->thread = std::move(started.value());
    job_ = std::move(job);
    return true;
}

Result<void> Autosave::writeBlocking()
{
    if (job_)
    {
        job_->thread.join();
        finish();
    }
    if (! unsaved())
        return {};
    std::error_code ec;
    fs::create_directories(config_.folder, ec);
    if (ec)
        return Result<void>::failure("Could not create " + config_.folder.string(), ec.message());
    job_ = prepare();
    job_->run();
    auto result = job_->result;
    finish();
    return result;
}

void Autosave::finish()
{
    auto job = std::move(job_);
    if (! job)
        return;
    job->thread.join();
    if (! job->result)
    {
        // Nothing lost: those chunks are still to write, and the copy may be torn — write it whole next time.
        pending_.merge(job->taken);
        full_ = true;
        APP_LOG_WARN("autosave", "%s: %s", job->file.string().c_str(), job->result.error().message.c_str());
    }
    else
        ++writes_;
    if (onWritten)
        onWritten(job->result);
}

void Autosave::onSaved(const edit::DirtyChunks& since)
{
    if (job_)
    {
        job_->thread.join();
        finish();
    }
    discardCopy();
    base_ = stampOf(bundle_);
    pending_ = since;
    pendingSinceMs_.reset();
}

void Autosave::discardCopy()
{
    std::error_code ec;
    fs::remove_all(file(), ec);
    full_ = true;
}
} // namespace services::store
