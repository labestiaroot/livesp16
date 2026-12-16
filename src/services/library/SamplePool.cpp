// The sample pool (SamplePool.h).
#include "services/library/SamplePool.h"

#include "base/os/File.h"
#include "services/interop/sp16/StockDisk.h"
#include "services/library/Decoder.h"
#include "services/library/Locations.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace services::library
{
namespace fs = std::filesystem;
using base::Result;

struct SamplePool::Job
{
    // in
    fs::path file;
    bool needContentId = false, reload = false, idOnly = false;
    double engineRate = 44100;
    std::int64_t limitBytes = 0;
    fs::file_time_type previousModified {};
    std::int64_t previousSize = -1;
    std::atomic<float> fraction {0.0f};
    std::atomic<bool> cancel {false};
    // out
    bool unchanged = false;
    std::optional<base::Error> error;
    SampleBufferPtr buffer;
    std::shared_ptr<const Overview> overview;
    LoadInfo info;
    fs::file_time_type modified {};
    std::int64_t size = 0;
    std::size_t pretouchedPages = 0;
    std::size_t pretouchedBytes = 0;

    void run()
    {
        info.file = file;
        std::error_code ec;
        if (! fs::is_regular_file(file, ec))
        {
            error = base::Error {kNotFound, file.string()};
            return;
        }
        modified = fs::last_write_time(file, ec);
        size = static_cast<std::int64_t>(fs::file_size(file, ec));
        if (reload && modified == previousModified && size == previousSize)
        {
            unchanged = true;
            return;
        }
        if (needContentId)
        {
            auto id = contentIdOfFile(file);
            if (! id)
            {
                error = id.error();
                return;
            }
            info.contentId = id.value();
        }
        if (idOnly)
            return;
        readSidecar();
        DecodeReport report;
        DecodeOptions options;
        options.limitBytes = limitBytes;
        options.cancel = &cancel;
        options.progress = &fraction;
        auto decoded = Decoder::decode(file, engineRate, report, options);
        if (! decoded)
        {
            error = decoded.error();
            return;
        }
        info.source = report.source;
        info.notes = report.notes;
        info.resampled = report.resampled;
        info.mixedDown = report.mixedDown;
        info.truncated = report.truncated;
        info.longSample = report.longSample;
        info.loopStart = decoded.value().loopStart;
        info.loopEnd = decoded.value().loopEnd;
        buffer = std::move(decoded.value().buffer);
        if (buffer != nullptr)
            pretouchedPages = SamplePool::pretouchSampleBuffer(*buffer, &pretouchedBytes);
        overview = std::make_shared<const Overview>(Overview::build(*buffer));
    }

    // The stock "<sample>.dat" (SampleAdjunctData: bars, BPM), when present and readable.
    void readSidecar()
    {
        const fs::path dat = file.string() + ".dat";
        std::error_code ec;
        if (! fs::is_regular_file(dat, ec))
            return;
        auto bytes = base::os::readFile(dat.string(), interop::sp16::kMaxWavDatBytes + 1);
        if (! bytes)
            return;
        if (auto parsed = interop::sp16::parseWavDat(bytes.value()))
        {
            info.sidecarBpm = parsed.value().bpm > 0 ? parsed.value().bpm : 0.0;
            info.sidecarBars = parsed.value().bar > 0 ? parsed.value().bar : 0.0;
        }
    }
};

Overview Overview::build(const dsp::SampleBuffer& b)
{
    Overview o;
    if (b.frames <= 0)
        return o;
    Level level;
    level.framesPerBin = kFinestBin;
    const std::int64_t bins = (b.frames + kFinestBin - 1) / kFinestBin;
    level.min.assign(static_cast<std::size_t>(bins), 0.0f);
    level.max.assign(static_cast<std::size_t>(bins), 0.0f);
    if (b.isInt16())
    {
        constexpr float kScale = 1.0f / 32768.0f;
        for (std::int64_t bin = 0; bin < bins; ++bin)
        {
            std::int16_t lo = std::numeric_limits<std::int16_t>::max();
            std::int16_t hi = std::numeric_limits<std::int16_t>::min();
            const std::int64_t begin = bin * kFinestBin, end = std::min(b.frames, begin + kFinestBin);
            for (int c = 0; c < b.channels; ++c)
                for (std::int64_t i = begin; i < end; ++i)
                {
                    const std::int16_t v = b.ch16[c][i];
                    lo = std::min(lo, v), hi = std::max(hi, v);
                }
            level.min[static_cast<std::size_t>(bin)] = static_cast<float>(lo) * kScale;
            level.max[static_cast<std::size_t>(bin)] = static_cast<float>(hi) * kScale;
        }
    }
    else
    {
        for (std::int64_t bin = 0; bin < bins; ++bin)
        {
            float lo = std::numeric_limits<float>::max(), hi = std::numeric_limits<float>::lowest();
            const std::int64_t begin = bin * kFinestBin, end = std::min(b.frames, begin + kFinestBin);
            for (int c = 0; c < b.channels; ++c)
                for (std::int64_t i = begin; i < end; ++i)
                    lo = std::min(lo, b.ch[c][i]), hi = std::max(hi, b.ch[c][i]);
            level.min[static_cast<std::size_t>(bin)] = lo;
            level.max[static_cast<std::size_t>(bin)] = hi;
        }
    }
    o.levels.push_back(std::move(level));
    while (o.levels.back().min.size() > 1)
    {
        const Level& prev = o.levels.back();
        Level next;
        next.framesPerBin = prev.framesPerBin * 4;
        const std::size_t n = (prev.min.size() + 3) / 4;
        next.min.resize(n), next.max.resize(n);
        for (std::size_t i = 0; i < n; ++i)
        {
            const auto a = static_cast<std::ptrdiff_t>(i * 4);
            const auto e = static_cast<std::ptrdiff_t>(std::min(prev.min.size(), i * 4 + 4));
            next.min[i] = *std::min_element(prev.min.begin() + a, prev.min.begin() + e);
            next.max[i] = *std::max_element(prev.max.begin() + a, prev.max.begin() + e);
        }
        o.levels.push_back(std::move(next));
    }
    return o;
}

std::int64_t SamplePool::defaultLimitBytes() noexcept
{
    return sizeof(void*) < 8 ? (512ll << 20) : (4ll << 30); // the unit (32-bit, RAM shared with everything else)
}

std::size_t SamplePool::pretouchPages(const void* data, std::size_t bytes) noexcept
{
    if (data == nullptr || bytes == 0)
        return 0;
    const auto* p = static_cast<const volatile std::uint8_t*>(data);
    const std::uintptr_t startAddr = reinterpret_cast<std::uintptr_t>(data);
    std::uint8_t sink = p[0];
    std::size_t pages = 1;
    const std::size_t firstStep = kPageSize - static_cast<std::size_t>(startAddr & (kPageSize - 1));
    for (std::size_t off = firstStep; off < bytes; off += kPageSize)
    {
        sink ^= p[off];
        ++pages;
    }
    (void) sink;
    return pages;
}

std::size_t SamplePool::pretouchSampleBuffer(const dsp::SampleBuffer& buffer, std::size_t* outBytes) noexcept
{
    if (outBytes != nullptr)
        *outBytes = 0;
    if (buffer.frames <= 0 || buffer.channels == 0)
        return 0;
    const int channels = std::min<int>(buffer.channels, 2);
    const std::size_t elemSize = buffer.isInt16() ? sizeof(std::int16_t) : sizeof(float);
    const std::uint64_t channelBytes64 = static_cast<std::uint64_t>(buffer.frames) * elemSize;
    if (channelBytes64 > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
        return 0;
    const std::size_t channelBytes = static_cast<std::size_t>(channelBytes64);
    std::size_t totalPages = 0;
    std::size_t totalBytes = 0;
    for (int c = 0; c < channels; ++c)
    {
        const void* ptr = buffer.isInt16() ? static_cast<const void*>(buffer.ch16[c])
                                           : static_cast<const void*>(buffer.ch[c]);
        if (ptr == nullptr)
            continue;
        totalPages += pretouchPages(ptr, channelBytes);
        totalBytes += channelBytes;
    }
    if (outBytes != nullptr)
        *outBytes = totalBytes;
    return totalPages;
}

SamplePool::SamplePool(Workers& workers, Config config) : workers_(workers), config_(config) {}

SamplePool::~SamplePool()
{
    *alive_ = false;
    for (auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0)
            dsp::freeSampleBuffer(h);
}

SamplePool::Key SamplePool::keyOf(const fs::path& file, double rate)
{
    return {file.lexically_normal().string(), std::llround(rate * 1000.0)};
}

void SamplePool::later(std::function<void()> fn)
{
    std::weak_ptr<bool> alive = alive_;
    workers_.post([alive, fn = std::move(fn)] {
        if (! alive.expired())
            fn();
    });
}

SamplePool::RequestId SamplePool::request(Request r, Done done)
{
    const RequestId id = nextId_++;
    enqueue(id, r, std::move(done));
    return id;
}

void SamplePool::enqueue(RequestId id, const Request& r, Done done)
{
    const Key key = keyOf(r.file, r.engineRate);
    auto& flight = inFlight_[key];
    const bool joinable = flight.job != nullptr && ! flight.job->cancel.load(std::memory_order_relaxed);
    flight.waiters.push_back({id, std::move(done), r.needContentId});
    requests_[id] = key;
    if (joinable)
        return; // joins the decode in flight (deliver() hashes afterwards if this one needs the id)
    const auto it = files_.find(key);
    if (it == files_.end())
        return start(key, r, false, false);
    if (r.needContentId && it->second.info.contentId.empty())
        return start(key, r, false, true); // resident but never hashed: only the hash is missing
    // Resident: delivered from RAM on the next pump (never inside request()), through a flight without a decode.
    flight.job = std::make_shared<Job>();
    flight.job->idOnly = true;
    flight.job->fraction.store(1.0f);
    later([this, key, job = flight.job] {
        auto f = inFlight_.find(key);
        if (f == inFlight_.end() || f->second.job != job)
            return;
        auto waiters = std::move(f->second.waiters);
        inFlight_.erase(f);
        const double rate = static_cast<double>(key.second) / 1000.0;
        auto e = files_.find(key);
        if (e == files_.end()) // freed meanwhile (purge): decode again for whoever still waits
        {
            for (auto& w : waiters)
                enqueue(w.id, {fs::path(key.first), rate, w.needContentId}, std::move(w.done));
            return;
        }
        for (const auto& w : waiters)
            requests_.erase(w.id);
        LoadInfo info = e->second.info;
        info.cached = true;
        deliver(e->second.buffer, info, waiters, rate);
    });
}

void SamplePool::cancel(RequestId id)
{
    const auto r = requests_.find(id);
    if (r == requests_.end())
        return;
    const Key key = r->second;
    requests_.erase(r);
    auto f = inFlight_.find(key);
    if (f == inFlight_.end())
        return;
    auto& ws = f->second.waiters;
    const auto w = std::find_if(ws.begin(), ws.end(), [id](const Waiter& x) { return x.id == id; });
    if (w == ws.end())
        return;
    Done done = std::move(w->done);
    ws.erase(w);
    if (ws.empty() && f->second.job && ! f->second.job->reload)
        f->second.job->cancel.store(true, std::memory_order_relaxed);
    LoadInfo info;
    info.file = key.first;
    if (done)
        done(Result<SampleHandle>::failure(Decoder::kCancelled), info);
}

float SamplePool::progress(RequestId id) const
{
    const auto r = requests_.find(id);
    if (r == requests_.end())
        return 1.0f;
    const auto f = inFlight_.find(r->second);
    if (f == inFlight_.end() || ! f->second.job)
        return 1.0f;
    return std::clamp(f->second.job->fraction.load(std::memory_order_relaxed), 0.0f, 1.0f);
}

void SamplePool::start(const Key& key, const Request& r, bool reload, bool idOnly)
{
    auto job = std::make_shared<Job>();
    job->file = r.file;
    job->needContentId = r.needContentId;
    job->reload = reload;
    job->idOnly = idOnly;
    job->engineRate = r.engineRate;
    job->limitBytes = std::max<std::int64_t>(1, config_.limitBytes - residentBytes() + cachedBytes());
    if (auto it = files_.find(key); reload && it != files_.end())
    {
        job->previousModified = it->second.modified;
        job->previousSize = it->second.size;
    }
    inFlight_[key].job = job;
    std::weak_ptr<bool> alive = alive_;
    workers_.run([job] { job->run(); },
                 [this, alive, job, key] {
                     if (! alive.expired())
                         finish(key, *job);
                 });
}

void SamplePool::finish(const Key& key, Job& job)
{
    std::vector<Waiter> waiters;
    if (auto it = inFlight_.find(key); it != inFlight_.end() && it->second.job.get() == &job)
    {
        waiters = std::move(it->second.waiters);
        inFlight_.erase(it);
    }
    for (const auto& w : waiters)
        requests_.erase(w.id);
    const double rate = static_cast<double>(key.second) / 1000.0;
    if (job.unchanged) // a reload found the file as it was: whoever joined it gets the resident buffer
    {
        if (auto f = files_.find(key); f != files_.end() && ! waiters.empty())
        {
            LoadInfo info = f->second.info;
            info.cached = true;
            deliver(f->second.buffer, info, waiters, rate);
        }
        return;
    }
    if (job.error)
    {
        for (auto& w : waiters)
            if (w.done)
                w.done(*job.error, job.info);
        return;
    }
    if (job.idOnly)
    {
        auto f = files_.find(key);
        if (f == files_.end()) // freed while hashing: decode it again
        {
            for (auto& w : waiters)
                enqueue(w.id, {job.file, rate, w.needContentId}, std::move(w.done));
            return;
        }
        f->second.info.contentId = job.info.contentId;
        LoadInfo info = f->second.info;
        info.cached = true;
        deliver(f->second.buffer, info, waiters, rate);
        return;
    }

    if (job.pretouchedPages > 0)
    {
        pretouchedPages_.fetch_add(job.pretouchedPages, std::memory_order_relaxed);
        pretouchedBytes_.fetch_add(job.pretouchedBytes, std::memory_order_relaxed);
    }

    const dsp::SampleBuffer* buffer = nullptr;
    const std::uint64_t content = job.buffer->contentId;
    if (auto same = byContent_.find(content); same != byContent_.end())
        buffer = same->second; // the same audio is already resident (another file, or an unchanged reload)
    else
    {
        const std::size_t bytes = dsp::sampleBufferBytes(job.buffer.get());
        if (! makeRoom(bytes))
        {
            const base::Error full {Decoder::kNoMemory, std::to_string(bytes) + " bytes needed"};
            for (auto& w : waiters)
                if (w.done)
                    w.done(full, job.info);
            return;
        }
        buffer = job.buffer.release();
        BufferEntry e;
        e.bytes = bytes;
        e.lastUse = ++useClock_;
        e.overview = job.overview;
        buffers_.emplace(buffer, std::move(e));
        byContent_[content] = buffer;
        resident_.fetch_add(static_cast<std::int64_t>(bytes), std::memory_order_relaxed);
    }

    const dsp::SampleBuffer* old = nullptr;
    FileEntry& f = files_[key];
    if (job.reload)
    {
        old = f.buffer;
        if (job.info.contentId.empty())
            job.info.contentId = f.info.contentId;
    }
    f.buffer = buffer;
    f.modified = job.modified;
    f.size = job.size;
    f.info = job.info;
    if (old != nullptr && old != buffer)
    {
        if (auto b = buffers_.find(old); b != buffers_.end())
            b->second.replaced = true;
        if (onReplaced)
        {
            const SampleHandle keep = SampleHandle::retain(buffer); // both stay alive across the callback
            onReplaced(old, buffer);
        }
    }
    deliver(buffer, f.info, waiters, rate);
}

void SamplePool::deliver(const dsp::SampleBuffer* buffer, const LoadInfo& info, std::vector<Waiter>& waiters,
                         double rate)
{
    if (auto b = buffers_.find(buffer); b != buffers_.end())
        b->second.lastUse = ++useClock_;
    const SampleHandle keep = SampleHandle::retain(buffer); // valid through every callback
    for (auto& w : waiters)
    {
        if (! w.done)
            continue;
        if (w.needContentId && info.contentId.empty())
        {
            enqueue(w.id, {info.file, rate, true}, std::move(w.done)); // joined a load that did not hash: hash now
            continue;
        }
        w.done(SampleHandle::retain(buffer), info);
    }
}

void SamplePool::reloadIfChanged(const fs::path& file)
{
    const std::string path = file.lexically_normal().string();
    std::vector<Key> keys;
    for (const auto& [key, e] : files_)
        if (key.first == path && inFlight_.count(key) == 0)
            keys.push_back(key);
    for (const auto& key : keys)
    {
        const auto& e = files_.at(key);
        start(key, {e.info.file, static_cast<double>(key.second) / 1000.0, ! e.info.contentId.empty()}, true, false);
    }
}

void SamplePool::reloadAllIfChanged()
{
    std::vector<fs::path> files;
    for (const auto& [key, e] : files_)
        if (files.empty() || files.back() != fs::path(key.first))
            files.emplace_back(key.first);
    for (const auto& f : files)
        reloadIfChanged(f);
}

const Overview& SamplePool::overview(const dsp::SampleBuffer* h) const
{
    static const Overview empty;
    const auto it = buffers_.find(h);
    return it != buffers_.end() && it->second.overview ? *it->second.overview : empty;
}

const dsp::SampleBuffer* SamplePool::find(const fs::path& file, double engineRate) const
{
    const auto it = files_.find(keyOf(file, engineRate));
    return it != files_.end() ? it->second.buffer : nullptr;
}

bool SamplePool::uses(const fs::path& file) const
{
    const std::string path = file.lexically_normal().string();
    for (const auto& [key, e] : files_)
        if (key.first == path && e.buffer->refs.load(std::memory_order_acquire) > 0)
            return true;
    return false;
}

std::int64_t SamplePool::cachedBytes() const
{
    std::int64_t total = 0;
    for (const auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0)
            total += static_cast<std::int64_t>(e.bytes);
    return total;
}

void SamplePool::freeBuffer(const dsp::SampleBuffer* h)
{
    const auto it = buffers_.find(h);
    if (it == buffers_.end())
        return;
    resident_.fetch_sub(static_cast<std::int64_t>(it->second.bytes), std::memory_order_relaxed);
    buffers_.erase(it);
    if (auto c = byContent_.find(h->contentId); c != byContent_.end() && c->second == h)
        byContent_.erase(c);
    for (auto f = files_.begin(); f != files_.end();)
        f = f->second.buffer == h ? files_.erase(f) : std::next(f);
    dsp::freeSampleBuffer(h);
}

const dsp::SampleBuffer* SamplePool::oldestUnreferenced() const
{
    const dsp::SampleBuffer* oldest = nullptr;
    std::uint64_t when = ~std::uint64_t {0};
    for (const auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0 && e.lastUse < when)
            oldest = h, when = e.lastUse;
    return oldest;
}

bool SamplePool::makeRoom(std::size_t bytes)
{
    if (config_.limitBytes <= 0 ||
        static_cast<std::uint64_t>(bytes) > static_cast<std::uint64_t>(config_.limitBytes))
        return false;
    const std::int64_t headroom = config_.limitBytes - static_cast<std::int64_t>(bytes);
    while (residentBytes() > headroom)
    {
        const dsp::SampleBuffer* oldest = oldestUnreferenced();
        if (oldest == nullptr)
            return false;
        freeBuffer(oldest);
    }
    return true;
}

std::size_t SamplePool::collect()
{
    const std::uint64_t zero = dsp::zeroReleaseCount();
    if (zero == lastZeroCount_)
        return 0;
    lastZeroCount_ = zero;
    std::size_t freed = 0;
    std::vector<const dsp::SampleBuffer*> replaced;
    std::int64_t cached = 0;
    for (const auto& [h, e] : buffers_)
        if (h->refs.load(std::memory_order_acquire) == 0)
        {
            if (e.replaced)
                replaced.push_back(h);
            else
                cached += static_cast<std::int64_t>(e.bytes);
        }
    for (const auto* h : replaced)
        freeBuffer(h), ++freed;
    while (cached > config_.cacheBytes)
    {
        const dsp::SampleBuffer* oldest = oldestUnreferenced();
        if (oldest == nullptr)
            break;
        cached -= static_cast<std::int64_t>(buffers_.at(oldest).bytes);
        freeBuffer(oldest), ++freed;
    }
    return freed;
}

std::size_t SamplePool::purge()
{
    std::size_t freed = 0;
    while (const dsp::SampleBuffer* h = oldestUnreferenced())
        freeBuffer(h), ++freed;
    lastZeroCount_ = dsp::zeroReleaseCount();
    return freed;
}
} // namespace services::library
