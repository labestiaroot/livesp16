// Per-(scene, track) sample slots over the pool (TrackSamples.h).
#include "services/library/TrackSamples.h"

#include "services/library/Decoder.h"

#include <cmath>

namespace services::library
{
namespace fs = std::filesystem;
using base::Result;
using base::SceneIndex;
using base::TrackIndex;

namespace
{
bool sameRate(double a, double b) noexcept { return std::fabs(a - b) < 1e-6; }
} // namespace

TrackSamples::TrackSamples(SamplePool& pool, SampleRoots roots) : pool_(pool), roots_(std::move(roots)) {}

TrackSamples::~TrackSamples()
{
    *alive_ = false;
    for (auto& sl : slots_)
        if (sl.request != 0)
            pool_.cancel(std::exchange(sl.request, 0));
}

void TrackSamples::load(SceneIndex s, TrackIndex t, std::string_view modelPath, double engineRate, Done done)
{
    const auto file = resolveSamplePath(modelPath, roots_);
    start(s, t, std::string(modelPath), file ? *file : fs::path(), engineRate, false, std::move(done));
}

void TrackSamples::loadFile(SceneIndex s, TrackIndex t, const fs::path& file, double engineRate, Done done)
{
    start(s, t, modelPathOf(file, roots_), file, engineRate, true, std::move(done));
}

void TrackSamples::sync(const model::Project& project, SceneIndex s, TrackIndex t, double engineRate, Done done)
{
    if (! s.valid() || ! t.valid())
        return;
    const auto& track =
        project.scenes[static_cast<std::size_t>(s.value())].tracks[static_cast<std::size_t>(t.value())];
    const std::string& id = track.playback.sample;
    if (id.empty() || track.type != model::TrackType::Sample) // only SAMPLE tracks play a sample
    {
        const Slot& sl = slot(s, t);
        if (sl.buffer || sl.request != 0 || ! sl.path.empty())
            clear(s, t);
        return;
    }
    const model::SampleRef* ref = project.sample(id);
    const std::string wanted = ref != nullptr ? ref->path : id;
    const Slot& sl = slot(s, t);
    if (sl.request != 0 ? (sl.pending == wanted && sameRate(sl.pendingRate, engineRate))
                        : (sl.path == wanted && sameRate(sl.rate, engineRate)))
        return;
    const auto file = ref != nullptr ? resolveSamplePath(ref->path, roots_) : std::nullopt;
    start(s, t, wanted, file ? *file : fs::path(), engineRate, false, std::move(done));
}

int TrackSamples::retryFailed(const model::Project& project, double engineRate, Done done)
{
    int n = 0;
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
        {
            Slot& sl = slot(s, t);
            if (sl.error.empty() || sl.request != 0 || sl.buffer)
                continue;
            sl.path.clear(); // not "the path it already holds": sync starts the load again
            sync(project, s, t, engineRate, done);
            ++n;
        }
    return n;
}

void TrackSamples::syncAll(const model::Project& project, double engineRate, Done done)
{
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
            sync(project, s, t, engineRate, done);
}

void TrackSamples::start(SceneIndex s, TrackIndex t, std::string modelPath, const fs::path& file, double engineRate,
                         bool needContentId, Done done)
{
    if (! s.valid() || ! t.valid())
        return;
    Slot& sl = slot(s, t);
    if (sl.request != 0)
    {
        ++sl.generation; // the superseded load's done (Cancelled, delivered inside cancel()) is ignored
        pool_.cancel(std::exchange(sl.request, 0));
    }
    const std::uint64_t generation = ++sl.generation;
    sl.pending = std::move(modelPath);
    sl.pendingRate = engineRate;
    std::weak_ptr<bool> alive = alive_;
    // An unresolvable path goes through the pool too (an empty path is never a file): the error then arrives on the
    // message thread like every other result.
    sl.request = pool_.request(
        {file, engineRate, needContentId},
        [this, alive, s, t, generation, done = std::move(done)](Result<SampleHandle> r, const LoadInfo& info)
        {
            if (alive.expired())
                return;
            Slot& x = slot(s, t);
            if (x.generation != generation)
                return; // superseded, cancelled or cleared
            x.request = 0;
            x.path = std::move(x.pending);
            x.rate = x.pendingRate;
            if (! r)
            {
                base::Error e = r.error();
                if (info.file.empty())
                    e = {SamplePool::kNotFound, x.path};
                fail(s, t, e, info, done);
                return;
            }
            x.error.clear();
            install(s, t, r.value());
            if (done)
                done(s, t, std::move(r), info);
        });
}

void TrackSamples::fail(SceneIndex s, TrackIndex t, const base::Error& e, const LoadInfo& info, const Done& done)
{
    slot(s, t).error = e.message;
    install(s, t, {});
    if (done)
        done(s, t, e, info);
}

void TrackSamples::install(SceneIndex s, TrackIndex t, SampleHandle buffer)
{
    Slot& sl = slot(s, t);
    if (sl.buffer == buffer)
        return;
    sl.buffer = std::move(buffer);
    if (onInstalled)
        onInstalled(s, t, sl.buffer.get());
}

void TrackSamples::cancel(SceneIndex s, TrackIndex t)
{
    if (! s.valid() || ! t.valid())
        return;
    Slot& sl = slot(s, t);
    if (sl.request == 0)
        return;
    ++sl.generation;
    sl.pending.clear();
    pool_.cancel(std::exchange(sl.request, 0));
}

void TrackSamples::clear(SceneIndex s, TrackIndex t)
{
    if (! s.valid() || ! t.valid())
        return;
    cancel(s, t);
    Slot& sl = slot(s, t);
    ++sl.generation;
    sl.path.clear();
    sl.error.clear();
    sl.rate = 0;
    install(s, t, {});
}

void TrackSamples::clearAll()
{
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
            clear(s, t);
}

void TrackSamples::replace(const dsp::SampleBuffer* oldBuffer, const dsp::SampleBuffer* newBuffer)
{
    if (oldBuffer == nullptr || oldBuffer == newBuffer)
        return;
    for (const auto s : base::all<SceneIndex>())
        for (const auto t : base::all<TrackIndex>())
            if (slot(s, t).buffer.get() == oldBuffer)
                install(s, t, SampleHandle::retain(newBuffer));
}

float TrackSamples::progress(SceneIndex s, TrackIndex t) const
{
    const Slot& sl = slot(s, t);
    return sl.request != 0 ? pool_.progress(sl.request) : 1.0f;
}

model::SampleRef TrackSamples::refFor(const fs::path& file, const LoadInfo& info) const
{
    model::SampleRef ref;
    ref.id = info.contentId;
    ref.path = modelPathOf(file, roots_);
    ref.name = file.stem().string();
    return ref;
}
} // namespace services::library
