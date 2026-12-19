// Autosave (plan §11.1; v1 PRJ-030/031 ported to bundles): a copy of the edited project in
// <system>/autosave/<name>.sixteen — never the user's bundle — written on a worker from a snapshot, rewriting only the
// chunks changed since the last copy (the rest is hard-linked by the bundle writer).
//
// When: tick() (once per UI-loop iteration, after the bus's flush) writes when the project has unsaved changes not in
// the copy yet and the first of them is 60 s old while the transport is stopped, 5 min old while it plays.
// writeBlocking() writes at once on the caller (the POWER key, a termination signal, a lost device). A user save makes
// the copy stale: onSaved() removes it.
//
// The copy's autosave.cbor names the project and the bundle state the edits started from (the CRC of the bundle's
// manifest), so newerThan() needs no clock — the unit's clock restarts at 2016 on every boot.
// Cost on the message thread: one copy of the model into the snapshot (≈ 1.2 MB).
#pragma once

#include "base/Result.h"
#include "base/threads/ThreadMap.h"
#include "edit/CommandBus.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace services::store
{
class Autosave
{
public:
    static constexpr double kIdleIntervalMs = 60000.0;
    static constexpr double kPlayingIntervalMs = 300000.0;
    static constexpr const char* kHeaderFile = "autosave.cbor";

    struct Config
    {
        std::filesystem::path folder; // <data>/System/autosave
        double idleIntervalMs = kIdleIntervalMs, playingIntervalMs = kPlayingIntervalMs;
        const base::threads::ThreadMap* threads = nullptr; // the Worker role's scheduling (null: inherited)
    };

    struct Header
    {
        std::string name;
        std::filesystem::path project; // the bundle the copy belongs to ("" for a project never saved)
        std::uint32_t base = 0;        // stampOf(project) when the edits started
    };

    Autosave(edit::CommandBus& bus, Config config);
    ~Autosave(); // waits for a write in flight
    Autosave(const Autosave&) = delete;
    Autosave& operator= (const Autosave&) = delete;

    void setEnabled(bool on) noexcept { enabled_ = on; }
    bool enabled() const noexcept { return enabled_; }
    void setIdleInterval(double ms) noexcept { config_.idleIntervalMs = ms; }
    // The project being edited (after new / open / save as / rename). The next copy is complete.
    void setTarget(std::string name, std::filesystem::path bundle);

    void tick(double nowMs, bool playing); // message thread
    bool writeNow();                       // starts a write; false when nothing is unsaved or one runs
    base::Result<void> writeBlocking();    // waits for a write in flight, then writes on the caller if needed
    // The user saved the bundle: the copy is stale. `since`: chunks edited after the save's snapshot (a background
    // save), still unsaved, so the next copy holds them.
    void onSaved(const edit::DirtyChunks& since = {});

    bool busy() const noexcept { return job_ != nullptr; }
    int writes() const noexcept { return writes_; }
    std::filesystem::path file() const { return fileFor(config_.folder, name_); }
    std::function<void(const base::Result<void>&)> onWritten; // message thread, after each write

    static std::filesystem::path fileFor(const std::filesystem::path& folder, const std::string& name);
    static std::optional<Header> readHeader(const std::filesystem::path& copy);
    // The CRC-32C of the bundle's manifest (0 when there is none): changes with every save that changes anything.
    static std::uint32_t stampOf(const std::filesystem::path& bundle);
    // The copy of `name` when it holds edits made on `bundle` as it is now.
    static std::optional<std::filesystem::path> newerThan(const std::filesystem::path& folder, const std::string& name,
                                                          const std::filesystem::path& bundle);

private:
    struct Job;
    bool unsaved() const noexcept;
    std::shared_ptr<Job> prepare();
    void finish();
    void discardCopy();

    edit::CommandBus& bus_;
    Config config_;
    edit::Subscription changes_;
    edit::DirtyChunks pending_ {}; // changed since the copy
    bool full_ = true;             // the copy must be written whole (none yet, or another project's)
    std::optional<double> pendingSinceMs_;
    std::string name_ = "untitled";
    std::filesystem::path bundle_;
    std::uint32_t base_ = 0;
    std::shared_ptr<Job> job_;
    bool enabled_ = true;
    int writes_ = 0;
    double spawnBackoffMs_ = 0.0;
};
} // namespace services::store
