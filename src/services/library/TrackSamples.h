// The library's API for the domain layer: which sample each (scene, track) plays (LIB-012/013/030/031; ported from
// v1 services/library/TrackLoader + TrackSampleSync, without the engine: services may not include engine/).
//
//   load(scene, track, modelPath, R, done)    the file a SampleRef::path names ("$Lib/…", "$Bundle/…", "$Ext:<n>/…",
//                                              absolute; Locations.h) decoded for engine rate R on a worker
//   loadFile(scene, track, file, R, done)     a BROWSE load: the file is also hashed (LoadInfo::contentId) so the
//                                              caller can add refFor(file, info) to the project's pool
//   sync(project, scene, track, R) / syncAll  the model's choice: tracks[t].playback.sample → project.sample(id)->path
//   done(scene, track, Result<SampleHandle>, LoadInfo)   on the message thread (Workers::pump), once per load that is
//                                              not superseded: a retained buffer, or an error text
//   progress(scene, track)                     0…1 of the load in flight (1 when idle)
//   onInstalled(scene, track, buffer)          the slot's buffer changed (nullptr = cleared): the composition root
//                                              wires it to engine::bridge::EngineBridge::installSample (which takes
//                                              the engine's own reference)
//   pool().residentBytes() / limitBytes()      the memory meter;  pool().collect() once per frame frees what nobody
//                                              references beyond the cache budget
//
// A new load on a slot supersedes the one in flight there (it is cancelled; its done is not called). The old buffer
// keeps playing until the new one is installed (the transport never stops, UI-410). A load that fails clears the
// slot and reports the error; cancel() keeps the slot as it was. References: each slot holds one (the document's use)
// while it has a buffer. Reloads (SamplePool::reloadIfChanged) move every slot holding the old buffer to the new one
// when `pool().onReplaced` is wired to replace().
//
// Message thread only.
#pragma once

#include "base/Limits.h"
#include "base/Types.h"
#include "model/Project.h"
#include "services/library/Locations.h"
#include "services/library/SamplePool.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace services::library
{
class TrackSamples
{
public:
    using Done = std::function<void(base::SceneIndex, base::TrackIndex, base::Result<SampleHandle>, const LoadInfo&)>;

    explicit TrackSamples(SamplePool& pool, SampleRoots roots = {});
    ~TrackSamples(); // gives back the slots' references (the engine keeps its own)
    TrackSamples(const TrackSamples&) = delete;
    TrackSamples& operator= (const TrackSamples&) = delete;

    void setRoots(SampleRoots roots) { roots_ = std::move(roots); }
    const SampleRoots& roots() const noexcept { return roots_; }
    SamplePool& pool() noexcept { return pool_; }

    void load(base::SceneIndex, base::TrackIndex, std::string_view modelPath, double engineRate, Done done = {});
    void loadFile(base::SceneIndex, base::TrackIndex, const std::filesystem::path& file, double engineRate,
                  Done done = {});
    // Loads (or clears) the slot to what the model names; a slot already holding or loading that path at that rate
    // is left alone (no done). An id the pool does not list, or an unresolvable path, reports kNotFound.
    void sync(const model::Project&, base::SceneIndex, base::TrackIndex, double engineRate, Done done = {});
    void syncAll(const model::Project&, double engineRate, Done done = {});
    // Syncs again every slot whose last load failed (new roots: a volume came back); the number tried.
    int retryFailed(const model::Project&, double engineRate, Done done = {});

    void cancel(base::SceneIndex, base::TrackIndex);
    void clear(base::SceneIndex, base::TrackIndex);
    void clearAll();
    // Moves every slot holding `oldBuffer` to `newBuffer` (wire SamplePool::onReplaced here).
    void replace(const dsp::SampleBuffer* oldBuffer, const dsp::SampleBuffer* newBuffer);

    const dsp::SampleBuffer* current(base::SceneIndex s, base::TrackIndex t) const noexcept
    {
        return slot(s, t).buffer.get();
    }
    bool loading(base::SceneIndex s, base::TrackIndex t) const noexcept { return slot(s, t).request != 0; }
    float progress(base::SceneIndex, base::TrackIndex) const;
    // The model path the slot loads, else the one it holds or failed on ("" = none); the last error text ("" = none).
    const std::string& path(base::SceneIndex s, base::TrackIndex t) const noexcept
    {
        return loading(s, t) ? slot(s, t).pending : slot(s, t).path;
    }
    const std::string& error(base::SceneIndex s, base::TrackIndex t) const noexcept { return slot(s, t).error; }

    // The pool entry for a file just loaded with loadFile: id = LoadInfo::contentId, path = its alias under the roots
    // (absolute outside them), name = the file name without extension.
    model::SampleRef refFor(const std::filesystem::path& file, const LoadInfo& info) const;

    std::function<void(base::SceneIndex, base::TrackIndex, const dsp::SampleBuffer*)> onInstalled;

private:
    struct Slot
    {
        std::string path;    // model path of `buffer` (or of the failed load when `error` is set)
        double rate = 0;     // engine rate of `buffer`
        SampleHandle buffer; // the document's reference
        std::string pending; // model path of the load in flight
        double pendingRate = 0;
        SamplePool::RequestId request = 0;
        std::uint64_t generation = 0;
        std::string error;
    };
    static constexpr int kSlots = base::kScenes * base::kTracks;
    static int index(base::SceneIndex s, base::TrackIndex t) noexcept
    {
        return (s.valid() ? s.value() : 0) * base::kTracks + (t.valid() ? t.value() : 0);
    }
    Slot& slot(base::SceneIndex s, base::TrackIndex t) noexcept { return slots_[static_cast<std::size_t>(index(s, t))]; }
    const Slot& slot(base::SceneIndex s, base::TrackIndex t) const noexcept
    {
        return slots_[static_cast<std::size_t>(index(s, t))];
    }
    void start(base::SceneIndex, base::TrackIndex, std::string modelPath, const std::filesystem::path& file,
               double engineRate, bool needContentId, Done done);
    void fail(base::SceneIndex, base::TrackIndex, const base::Error&, const LoadInfo&, const Done&);
    void install(base::SceneIndex, base::TrackIndex, SampleHandle);

    SamplePool& pool_;
    SampleRoots roots_;
    std::array<Slot, kSlots> slots_ {};
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};
} // namespace services::library
