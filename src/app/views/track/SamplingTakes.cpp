// SamplingPart WAV take capture, asynchronous track assignment, and per-frame ring/overdub polling.
#include "app/views/track/SamplingInternal.h"

#include "app/ExtAudioHost.h"
#include "app/SampleHost.h"
#include "domain/SampleEdits.h"
#include "engine/taps/LiveSampler.h"
#include "gui/core/ScreenHost.h"

#include <algorithm>
#include <cstdio>
#include <memory>
#include <system_error>
#include <vector>

namespace app::track
{
namespace fs = std::filesystem;
namespace cap = base::capture;
namespace lib = services::library;
using engine::bridge::ControlId;

fs::path SamplingPart::recordings() const
{
    if (sh.ctx.samples == nullptr)
        return {};
    const auto& libRoot = sh.ctx.samples->tracks().roots().library;
    return libRoot.empty() ? fs::path {} : libRoot / "Recordings";
}

fs::path SamplingPart::freeName(const fs::path& dir, int scene, int track) const
{
    char name[48];
    for (int n = 1;; ++n)
    {
        std::snprintf(name, sizeof name, "REC S%02d T%02d %03d.wav", scene + 1, track + 1, n);
        std::error_code ec;
        if (! fs::exists(dir / name, ec))
            return dir / name;
    }
}

// Ring [from, from + frames) → Recordings/. Empty path = failed.
fs::path SamplingPart::writeTake(int scene, int track, std::int64_t from, std::int64_t frames, int channels)
{
    const auto dir = recordings();
    if (dir.empty() || frames <= 0)
        return {};
    std::error_code ec;
    fs::create_directories(dir, ec);
    const auto file = freeName(dir, scene, track);
    const bool ok = writeWav(file, hub->sampleRate, channels, frames, [&](std::int64_t at, int n, float* l, float* r) {
        return hub->ring.read(from + at, n, l, r);
    });
    return ok ? file : fs::path {};
}

// A written take onto its track (decode on the workers, then the model edit). live: tell the LiveSampler.
void SamplingPart::loadTake(int scene, int track, const fs::path& file, bool live, std::uint32_t seq)
{
    if (sh.ctx.samples == nullptr)
        return;
    Take t;
    t.scene = scene;
    t.track = track;
    t.file = file;
    t.live = live;
    const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    if (const auto* old = takeOf(scene, track)) // a take over an unsaved take: DISCARD goes back to before both
    {
        t.playback = old->playback;
        t.slices = old->slices;
    }
    else
    {
        t.playback = tr.playback;
        t.slices = tr.slices;
    }
    std::erase_if(takes, [&](const Take& o) { return o.scene == scene && o.track == track; });
    if (live)
    {
        livePlayback = t.playback;
        liveSlices = t.slices;
    }
    takes.push_back(t);
    assignFile(scene, track, file, true, false, live, seq); // a new recording starts on the default grid
}

// A file onto a track: decode on the workers, then the model edit (one undo step). live: the LiveSampler hears
// that take `seq` is in the slot.
void SamplingPart::assignFile(int scene, int track, const fs::path& file, bool resetSlices, bool keepRegion, bool live,
                              std::uint32_t seq)
{
    std::weak_ptr<SamplingPart> self = weak_from_this();
    sh.ctx.samples->tracks().loadFile(
        base::SceneIndex {scene}, base::TrackIndex {track}, file, base::kEngineRate,
        [self, resetSlices, keepRegion, live, seq, file](base::SceneIndex s, base::TrackIndex tr2,
                                                         base::Result<lib::SampleHandle> r,
                                                         const lib::LoadInfo& info) {
            auto part = self.lock();
            if (! part)
                return;
            auto* take = part->takeOf(s.value(), tr2.value());
            if (take != nullptr && take->file != file)
                take = nullptr; // a later take of the slot
            const bool ours = live && part->liveTrack == tr2.value() && part->liveScene == s.value();
            if (! r)
            {
                part->sh.toast("Recording could not be loaded");
                if (take != nullptr) // never on its track: nothing to save or discard
                    std::erase_if(part->takes, [&](const Take& o) {
                        return o.scene == s.value() && o.track == tr2.value() && o.file == file;
                    });
                if (ours)
                    part->forgetLive();
                return;
            }
            domain::SampleLoad load;
            load.ref = part->sh.ctx.samples->tracks().refFor(info.file, info);
            load.frames = r.value() ? r.value()->frames : 0;
            load.resetSlices = resetSlices;
            load.keepRegion = keepRegion;
            domain::assignSample(part->sh.bus(), s.value(), tr2.value(), load);
            if (take != nullptr)
                take->sample = load.ref.id;
            if (ours)
                part->liveSample = load.ref.id;
            if (seq > 0 && r.value())
            {
                TakeSnapshot snap;
                snap.takeSeq = seq;
                snap.scene = s.value();
                snap.track = tr2.value();
                snap.buffer = retainShared(r.value().get());
                snap.durationFrames = r.value()->frames;
                snap.live = live;
                snap.label = file.stem().string();
                snap.sampleId = load.ref.id;
                snap.file = file;
                if (static_cast<int>(part->takeHistory_.size()) >= kMaxRecordedTakes)
                    part->takeHistory_.erase(part->takeHistory_.begin());
                part->takeHistory_.push_back(std::move(snap));
                part->activeTakeIndex_ = static_cast<int>(part->takeHistory_.size()) - 1;
            }
            if (live)
                part->control(ControlId::LiveTakeReady, static_cast<float>(seq), false, tr2.value());
        });
}

void SamplingPart::frame()
{
    // The SOURCE's channels of the external interface are converted whatever THRU tracks use (the ring, the
    // monitor and the meters read them, PRE-ROLL and LIVE SAMPLING need their past).
    if (auto* ext = sh.ctx.extAudio)
        ext->setExtraInputs(ExtAudioHost::usbInputsOf(setting(gui::screens::kSmpSource)));
    // The live take off its track (another sample there now): no more loop triggers of it.
    if (liveTrack >= 0 && ! liveSample.empty() && ! plays(liveScene, liveTrack, liveSample))
    {
        if (sh.ctx.samples != nullptr)
            sh.ctx.samples->clearLiveBuffer(liveScene, liveTrack);
        control(ControlId::LiveUnload, 0, false, liveTrack);
        forgetLive();
    }
    if (auto* host = sh.ctx.host) // the tiles' UNSAVED TAKE badge, HOME's swap guard
    {
        auto& tiles = host->state().tracks;
        const int scene = sh.scene();
        for (int t = 0; t < base::kTracks; ++t)
            tiles[static_cast<std::size_t>(t)].unsavedTake = unsavedAt(scene, t);
    }
    if (hub == nullptr)
        return;
    if (armRequested)
    {
        // The engine has the arm once its status names the slot.
        const auto& as = hub->status;
        const auto live = static_cast<cap::LiveState>(as.liveState.load(std::memory_order_acquire));
        armRequested = ! ((live == cap::LiveState::Armed || live == cap::LiveState::Recording) &&
                          as.liveScene.load(std::memory_order_relaxed) == armScene &&
                          as.liveTrack.load(std::memory_order_relaxed) == armTrack);
    }
    if (overdubRequested)
    {
        const auto& os = hub->status;
        const auto live = static_cast<cap::LiveState>(os.liveState.load(std::memory_order_acquire));
        if (live == cap::LiveState::Overdub ||
            (live == cap::LiveState::Done && os.liveOverdub.load(std::memory_order_acquire) != 0))
            overdubRequested = false;
    }
    const auto& st = hub->status;
    const std::int64_t head = hub->ring.head();
    // SAMPLING: a take whose end is known and written.
    const auto seq = st.takeSeq.load(std::memory_order_acquire);
    if (seq != builtSeq &&
        static_cast<cap::RecState>(st.state.load(std::memory_order_acquire)) == cap::RecState::Done)
    {
        const auto start = st.takeStart.load(std::memory_order_relaxed),
                   end = st.takeEnd.load(std::memory_order_relaxed);
        if (start >= 0 && end > start && head >= end)
        {
            builtSeq = seq;
            const int scene = st.takeScene.load(std::memory_order_relaxed) & (base::kScenes - 1);
            const int track = st.takeTrack.load(std::memory_order_relaxed) & (base::kTracks - 1);
            const int channels = st.takeChannels.load(std::memory_order_relaxed) == 1 ? 1 : 2;
            if (const auto file = writeTake(scene, track, start, end - start, channels); ! file.empty())
                loadTake(scene, track, file, false, seq);
            else
                sh.toast("The recording could not be saved");
        }
    }
    // LIVE SAMPLING: the window is complete; either a new base take or a synced overdub pass.
    const auto liveSeq = st.liveSeq.load(std::memory_order_acquire);
    if (liveSeq != builtLiveSeq &&
        static_cast<cap::LiveState>(st.liveState.load(std::memory_order_acquire)) == cap::LiveState::Done)
    {
        const auto start = st.liveStart.load(std::memory_order_relaxed);
        const auto length = st.liveLength.load(std::memory_order_relaxed);
        const auto margin = static_cast<std::int64_t>(st.liveMargin.load(std::memory_order_relaxed));
        const auto nudge = st.liveNudge.load(std::memory_order_relaxed);
        const bool isOverdub = st.liveOverdub.load(std::memory_order_acquire) != 0;
        const int scene = st.liveScene.load(std::memory_order_relaxed) & (base::kScenes - 1);
        const int track = st.liveTrack.load(std::memory_order_relaxed) & (base::kTracks - 1);
        const int channels = st.ringChannels.load(std::memory_order_relaxed) == 1 ? 1 : 2;
        if (isOverdub)
        {
            if (start >= 0 && length > 0 && head >= start + length)
            {
                const std::uint32_t prevSeq = builtLiveSeq;
                builtLiveSeq = liveSeq;
                overdubRequested = false;
                const auto* baseBuf = sh.ctx.samples != nullptr && liveTrack == track && liveScene == scene
                                          ? sh.ctx.samples->currentSample(scene, track)
                                          : nullptr;
                if (baseBuf != nullptr && baseBuf->frames > 0)
                {
                    struct OverdubJobData
                    {
                        RetainedSamplePtr base;
                        std::vector<float> passL, passR;
                        std::int64_t length = 0, margin = 0;
                        std::int32_t nudge = 0;
                        int scene = 0, track = 0, ringChannels = 2;
                        std::uint32_t prevSeq = 0, liveSeq = 0;
                        std::unique_ptr<dsp::SampleBuffer, dsp::SampleBufferDeleter> mixed;
                    };
                    auto job = std::make_shared<OverdubJobData>();
                    job->base = retainShared(baseBuf);
                    job->passL.resize(static_cast<std::size_t>(length));
                    job->passR.resize(static_cast<std::size_t>(length));
                    job->length = length;
                    job->margin = margin;
                    job->nudge = nudge;
                    job->scene = scene;
                    job->track = track;
                    job->ringChannels = channels;
                    job->prevSeq = prevSeq;
                    job->liveSeq = liveSeq;
                    bool readOk = true;
                    for (std::int64_t at = 0; readOk && at < length; at += kChunk)
                    {
                        const int n = static_cast<int>(std::min<std::int64_t>(kChunk, length - at));
                        readOk = hub->ring.read(start + at, n, job->passL.data() + at, job->passR.data() + at);
                    }
                    if (readOk)
                    {
                        ++overdubJobsInFlight;
                        std::weak_ptr<SamplingPart> self = weak_from_this();
                        sh.ctx.samples->workers().run(
                            [job] {
                                const auto& b = *job->base;
                                const int outCh = (b.channels > 1 || job->ringChannels > 1) ? 2 : 1;
                                job->mixed.reset(dsp::allocateSampleBuffer(b.frames, outCh, b.sampleRate,
                                                                           dsp::SampleStorage::Float32));
                                if (! job->mixed)
                                    return;
                                for (int c = 0; c < outCh; ++c)
                                {
                                    float* dst = dsp::writableChannel(job->mixed.get(), c);
                                    const int srcCh = b.channels > 1 ? c : 0;
                                    for (std::int64_t i = 0; i < b.frames; ++i)
                                        dst[i] = b.sampleAt(srcCh, i);
                                }
                                const std::int64_t mixLen = std::min(job->length, b.frames);
                                const std::int64_t loopOffset =
                                    b.frames >= job->length
                                        ? std::clamp<std::int64_t>(job->margin + job->nudge, 0, b.frames - job->length)
                                        : 0;
                                const int fadeFrames = engine::taps::computeLoopCrossfadeFrames(b.sampleRate);
                                for (int c = 0; c < outCh; ++c)
                                {
                                    float* dst = dsp::writableChannel(job->mixed.get(), c);
                                    const float* pass =
                                        (c == 0 || job->ringChannels == 1) ? job->passL.data() : job->passR.data();
                                    engine::taps::blendOverdubLayer(dst + loopOffset, pass, dst + loopOffset, mixLen,
                                                                    fadeFrames);
                                }
                            },
                            [self, job] {
                                auto part = self.lock();
                                if (! part)
                                    return;
                                part->overdubJobsInFlight = std::max(0, part->overdubJobsInFlight - 1);
                                if (part->sh.ctx.samples == nullptr || part->liveTrack != job->track ||
                                    part->liveScene != job->scene ||
                                    part->sh.ctx.samples->currentSample(job->scene, job->track) != job->base.get())
                                    return;
                                if (! job->mixed)
                                {
                                    part->sh.toast("Not enough memory for overdub");
                                    part->control(ControlId::LiveTakeReady, static_cast<float>(job->liveSeq), false,
                                                  job->track);
                                    return;
                                }
                                if (static_cast<int>(part->overdubUndo_.size()) >= kMaxOverdubUndoLayers)
                                    part->overdubUndo_.erase(part->overdubUndo_.begin());
                                part->overdubUndo_.push_back(OverdubLayer {job->base, job->prevSeq});
                                part->sh.ctx.samples->adoptAndInstallLiveBuffer(job->scene, job->track,
                                                                                job->mixed.release());
                                part->liveUnsaved = true;
                                part->control(ControlId::LiveTakeReady, static_cast<float>(job->liveSeq), false,
                                              job->track);
                            });
                    }
                    else
                    {
                        sh.toast("The overdub could not be captured");
                        control(ControlId::LiveTakeReady, static_cast<float>(liveSeq), false, track);
                    }
                }
            }
        }
        else
        {
            const auto from = std::max<std::int64_t>(0, start - margin);
            const auto to = start + length + margin;
            if (start >= 0 && length > 0 && head >= to)
            {
                builtLiveSeq = liveSeq;
                armRequested = false;
                overdubRequested = false;
                overdubUndo_.clear();
                if (sh.ctx.samples != nullptr)
                    sh.ctx.samples->clearLiveBuffer(scene, track);
                if (const auto file = writeTake(scene, track, from, to - from, channels); ! file.empty())
                {
                    liveTrack = track;
                    liveScene = scene;
                    liveUnsaved = true;
                    liveSample.clear();
                    loadTake(scene, track, file, true, liveSeq);
                }
                else
                    sh.toast("The recording could not be saved");
            }
        }
    }
}
} // namespace app::track
