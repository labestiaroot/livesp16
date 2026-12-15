// The sample pool (LIB-030/031, plan §5.4 "sample memory"; ported from v1 services/library/SamplePool without JUCE):
// every sample of the open project decoded into RAM once per engine rate, shared by every track that uses it, keyed
// by content (dsp::SampleBuffer::contentId, the XXH64 of the PCM data and both rates): the same file on 16 tracks —
// or two files with the same audio — is resident once.
//
// References (SampleBuffer::refs): whoever holds a SampleHandle holds one (the document's track slots, TrackSamples),
// the engine one per installed slot and per sounding voice. The pool itself holds none: a buffer nobody references
// stays cached (undo, preview → load and re-loads are instant) until the cached bytes exceed Config::cacheBytes or
// room is needed for a new one; collect() frees the oldest first. Freeing happens here, on the message thread — never
// on the audio thread, whose release() only decrements and bumps dsp::zeroReleaseCount().
//
// Memory meter = residentBytes() / limitBytes() (any thread). A sample that does not fit even after evicting every
// unreferenced buffer is refused with "Not enough memory for this sample".
// Reload (LIB-031): reloadIfChanged() compares mtime + size, re-decodes on a change and, when the audio differs,
// calls onReplaced(old, new) so every holder of `old` can move to `new`; `old` is freed once released.
//
// Message thread API; decoding, hashing and the waveform overview run on Workers.
#pragma once

#include "base/Result.h"
#include "dsp/SampleBuffer.h"
#include "services/library/AudioFile.h"
#include "services/library/Workers.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace services::library
{
// One retained reference to a buffer (released on destruction). Movable; copy = retain.
class SampleHandle
{
public:
    SampleHandle() noexcept = default;
    static SampleHandle retain(const dsp::SampleBuffer* b) noexcept
    {
        dsp::retain(b);
        return SampleHandle(b);
    }
    ~SampleHandle() { dsp::release(b_); }
    SampleHandle(const SampleHandle& o) noexcept : b_(o.b_) { dsp::retain(b_); }
    SampleHandle(SampleHandle&& o) noexcept : b_(std::exchange(o.b_, nullptr)) {}
    SampleHandle& operator= (SampleHandle o) noexcept
    {
        std::swap(b_, o.b_);
        return *this;
    }
    const dsp::SampleBuffer* get() const noexcept { return b_; }
    const dsp::SampleBuffer* operator->() const noexcept { return b_; }
    explicit operator bool() const noexcept { return b_ != nullptr; }
    void reset() noexcept { SampleHandle().swap(*this); }
    void swap(SampleHandle& o) noexcept { std::swap(b_, o.b_); }
    friend bool operator== (const SampleHandle& a, const SampleHandle& b) noexcept { return a.b_ == b.b_; }

private:
    explicit SampleHandle(const dsp::SampleBuffer* b) noexcept : b_(b) {}
    const dsp::SampleBuffer* b_ = nullptr;
};

struct LoadInfo
{
    std::filesystem::path file;
    std::string contentId; // "sha256:<hex>" of the file (a new SampleRef's id) when asked for, else ""
    AudioFileInfo source {};
    std::vector<std::string> notes; // decode notes (mixdown, resampling, truncation, long-sample warning)
    bool resampled = false, mixedDown = false, truncated = false, longSample = false;
    std::optional<std::int64_t> loopStart, loopEnd; // the file's loop, engine-rate frames
    double sidecarBpm = 0, sidecarBars = 0;         // the stock "<file>.dat" sidecar (0 = none / not set)
    bool cached = false;                            // served from RAM without decoding
};

// Min/max pyramid for waveform widgets: level 0 = kFinestBin frames per bin, each further level 4× coarser, down to one
// bin; values are the min/max over all channels of the bin (≈ 1/6 byte per frame in all).
struct Overview
{
    static constexpr std::int64_t kFinestBin = 64;
    struct Level
    {
        std::int64_t framesPerBin = 0;
        std::vector<float> min, max;
    };
    std::vector<Level> levels;
    static Overview build(const dsp::SampleBuffer&);
};

class SamplePool
{
public:
    using RequestId = std::uint64_t;
    // On the message thread. The handle is the receiver's own reference (drop it and the buffer becomes cached).
    using Done = std::function<void(base::Result<SampleHandle>, const LoadInfo&)>;
    static constexpr const char* kNotFound = "Sample file not found";

    struct Config
    {
        std::int64_t limitBytes = defaultLimitBytes();
        std::int64_t cacheBytes = 64ll << 20; // unreferenced buffers kept for undo / preview / re-loads
    };
    // 512 MB on a 32-bit build (the unit), 4 GB elsewhere.
    static std::int64_t defaultLimitBytes() noexcept;

    struct Request
    {
        std::filesystem::path file;
        double engineRate = 44100;
        bool needContentId = false; // also hash the file (LoadInfo::contentId) — for a new SampleRef
    };

    SamplePool(Workers&, Config);
    explicit SamplePool(Workers& w) : SamplePool(w, Config {}) {}
    ~SamplePool(); // frees every unreferenced buffer; one still referenced is left to its holders (the engine owner
                   // releases its references before the pool goes)
    SamplePool(const SamplePool&) = delete;
    SamplePool& operator= (const SamplePool&) = delete;

    // Decodes (or finds) a file at an engine rate. `done` runs exactly once (also on cancel), never inside request().
    RequestId request(Request, Done);
    // Drops one request: its `done` gets kCancelled now; the decode itself stops when nobody else waits for it.
    void cancel(RequestId);
    // 0…1 of the decode serving the request (1 once delivered or unknown).
    float progress(RequestId) const;

    std::int64_t residentBytes() const noexcept { return resident_.load(std::memory_order_relaxed); }
    std::int64_t limitBytes() const noexcept { return config_.limitBytes; }
    std::int64_t cachedBytes() const; // unreferenced (evictable) bytes
    void setConfig(Config c) noexcept { config_ = c; }

    void reloadIfChanged(const std::filesystem::path& file);
    void reloadAllIfChanged();
    // (old, new): a reload changed the audio of a file; every holder of `old` should move to `new`.
    std::function<void(const dsp::SampleBuffer* oldBuffer, const dsp::SampleBuffer* newBuffer)> onReplaced;

    const Overview& overview(const dsp::SampleBuffer*) const;
    const dsp::SampleBuffer* find(const std::filesystem::path& file, double engineRate) const;
    bool uses(const std::filesystem::path& file) const; // referenced at any rate (BROWSE refuses to move it)

    // Frees unreferenced buffers above the cache budget (oldest first) and replaced ones; call once per frame (cheap
    // when no reference reached zero since the last call). Returns the number freed.
    std::size_t collect();
    // Frees every unreferenced buffer now (an engine-rate change, a project close).
    std::size_t purge();
    std::size_t bufferCount() const noexcept { return buffers_.size(); }
    std::size_t pendingCount() const noexcept { return inFlight_.size(); }

    // Worker-thread page pre-touch (ERR-12 compliant: faults 4 KiB pages on worker threads before RT publication
    // without future page-locking).
    static constexpr std::size_t kPageSize = 4096;
    static std::size_t pretouchPages(const void* data, std::size_t bytes) noexcept;
    static std::size_t pretouchSampleBuffer(const dsp::SampleBuffer& buffer, std::size_t* outBytes = nullptr) noexcept;
    std::uint64_t pretouchedPages() const noexcept { return pretouchedPages_.load(std::memory_order_relaxed); }
    std::uint64_t pretouchedBytes() const noexcept { return pretouchedBytes_.load(std::memory_order_relaxed); }

private:
    struct Job;
    using Key = std::pair<std::string, std::int64_t>; // normalised path, engine rate in mHz
    struct FileEntry
    {
        const dsp::SampleBuffer* buffer = nullptr;
        std::filesystem::file_time_type modified {};
        std::int64_t size = 0;
        LoadInfo info;
    };
    struct BufferEntry
    {
        std::size_t bytes = 0;
        std::uint64_t lastUse = 0;
        bool replaced = false;
        std::shared_ptr<const Overview> overview;
    };
    struct Waiter
    {
        RequestId id = 0;
        Done done;
        bool needContentId = false;
    };
    struct Flight
    {
        std::vector<Waiter> waiters;
        std::shared_ptr<Job> job;
    };

    static Key keyOf(const std::filesystem::path&, double rate);
    void enqueue(RequestId, const Request&, Done);
    void start(const Key&, const Request&, bool reload, bool idOnly);
    void finish(const Key&, Job&);
    void deliver(const dsp::SampleBuffer*, const LoadInfo&, std::vector<Waiter>&, double rate);
    void later(std::function<void()>);
    bool makeRoom(std::size_t bytes);
    void freeBuffer(const dsp::SampleBuffer*);
    const dsp::SampleBuffer* oldestUnreferenced() const;

    Workers& workers_;
    Config config_;
    std::map<Key, FileEntry> files_;
    std::map<const dsp::SampleBuffer*, BufferEntry> buffers_;
    std::map<std::uint64_t, const dsp::SampleBuffer*> byContent_;
    std::map<Key, Flight> inFlight_;
    std::map<RequestId, Key> requests_; // waiting requests → their flight
    std::atomic<std::int64_t> resident_ {0};
    std::atomic<std::uint64_t> pretouchedPages_ {0};
    std::atomic<std::uint64_t> pretouchedBytes_ {0};
    std::uint64_t useClock_ = 0, lastZeroCount_ = ~std::uint64_t {0};
    RequestId nextId_ = 1;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace services::library
