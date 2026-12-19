// SamplingPart offline sample edits, SamplingView builder, auto-trim/normalize/zero-cross, and take selection/discard.
#include "app/views/track/SamplingInternal.h"

#include "app/EngineHost.h"
#include "app/SampleHost.h"
#include "domain/ModelSlots.h"
#include "domain/SampleEdits.h"
#include "dsp/SampleOps.h"
#include "edit/SetValue.h"
#include "gui/core/ScreenHost.h"

#include <algorithm>
#include <cmath>
#include <system_error>

namespace app::track
{
namespace fs = std::filesystem;
namespace cap = base::capture;
using engine::bridge::ControlId;

std::string SamplingPart::safeName(std::string_view name)
{
    std::string out;
    for (const char c : name)
        out.push_back(c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20 ? '_' : c);
    while (! out.empty() && (out.back() == ' ' || out.back() == '.'))
        out.pop_back();
    return out;
}

fs::path SamplingPart::freeFile(const fs::path& dir, const std::string& stem)
{
    std::error_code ec;
    fs::path f = dir / (stem + ".wav");
    for (int n = 2; fs::exists(f, ec); ++n)
        f = dir / (stem + " " + std::to_string(n) + ".wav");
    return f;
}

bool SamplingPart::edit(int scene, int track, Edit op, std::string_view name, bool replace)
{
    scene &= base::kScenes - 1;
    track &= base::kTracks - 1;
    const auto dir = recordings();
    const auto* b = sh.ctx.samples != nullptr ? sh.ctx.samples->currentSample(scene, track) : nullptr;
    if (dir.empty() || b == nullptr || b->frames <= 0)
    {
        sh.toast("No sample on this track");
        return false;
    }
    const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
    const std::int64_t start = std::clamp<std::int64_t>(tr.playback.start, 0, b->frames - 1);
    const std::int64_t length =
        tr.playback.length > 0 ? std::min(tr.playback.length, b->frames - start) : b->frames - start;
    const int channels = b->channels > 1 ? 2 : 1;
    std::string stem;
    if (const auto* ref = sh.project().sample(tr.playback.sample))
        stem = safeName(! ref->name.empty() ? ref->name : fs::path(ref->path).stem().string());
    if (stem.empty())
        stem = "SAMPLE";
    if (op == Edit::Save)
    {
        const auto wanted = safeName(name);
        if (wanted.empty())
            return false;
        const auto file = freeFile(dir, wanted);
        const bool ok = writeWav(file, b->sampleRate, channels, length, [&](std::int64_t at, int n, float* l, float* r) {
            const int ch1 = channels > 1 ? 1 : 0;
            for (int i = 0; i < n; ++i)
            {
                l[i] = b->sampleAt(0, start + at + i);
                r[i] = b->sampleAt(ch1, start + at + i);
            }
            return true;
        });
        if (! ok)
        {
            sh.toast("The selection could not be saved");
            return false;
        }
        std::erase_if(takes, [&](const Take& t) { return t.scene == scene && t.track == track; }); // now saved
        if (replace)
            assignFile(scene, track, file, true, false, false, 0);
        sh.toast("Saved to Recordings/");
        return true;
    }
    // NORMALIZE: the selection's peak to full scale; FADE IN / OUT: a linear ramp over the selection. The whole
    // sample is rewritten (a new file); the track keeps its region.
    float gain = 1.0f;
    if (op == Edit::Normalize)
    {
        float peak = 0;
        for (int c = 0; c < channels; ++c)
            for (std::int64_t i = start; i < start + length; ++i)
                peak = std::max(peak, std::abs(b->sampleAt(c, i)));
        if (peak <= 0.0f)
            return false;
        gain = 1.0f / peak;
    }
    const auto rampAt = [&](std::int64_t i) {
        if (i < start || i >= start + length)
            return 1.0f;
        const float x = static_cast<float>(static_cast<double>(i - start) /
                                           static_cast<double>(std::max<std::int64_t>(1, length - 1)));
        switch (op)
        {
        case Edit::Normalize: return gain;
        case Edit::FadeIn: return x;
        case Edit::FadeOut: return 1.0f - x;
        default: return 1.0f;
        }
    };
    const auto file =
        freeFile(dir, stem + (op == Edit::Normalize ? " NORM" : op == Edit::FadeIn ? " FADE IN" : " FADE OUT"));
    const bool ok =
        writeWav(file, b->sampleRate, channels, b->frames, [&](std::int64_t at, int n, float* l, float* r) {
            const int ch1 = channels > 1 ? 1 : 0;
            for (int i = 0; i < n; ++i)
            {
                const float g = rampAt(at + i);
                l[i] = b->sampleAt(0, at + i) * g;
                r[i] = b->sampleAt(ch1, at + i) * g;
            }
            return true;
        });
    if (! ok)
    {
        sh.toast("The edit could not be saved");
        return false;
    }
    std::erase_if(takes, [&](const Take& t) { return t.scene == scene && t.track == track; });
    assignFile(scene, track, file, false, true, false, 0);
    return true;
}

const gui::screens::SamplingView* SamplingPart::fill()
{
    view.hub = hub;
    view.unsaved = 0;
    const int scene = sh.scene();
    for (const auto& t : takes)
        if (t.scene == scene && unsaved(t))
            view.unsaved |= 1u << t.track;
    view.liveTrack = liveScene == scene ? liveTrack : -1;
    view.liveUnsaved = liveUnsaved && view.liveTrack >= 0;
    view.liveRetro = liveRetro;
    bool statusOverdub = false;
    if (hub != nullptr)
    {
        const auto& st = hub->status;
        const auto ls = static_cast<cap::LiveState>(st.liveState.load(std::memory_order_acquire));
        statusOverdub = st.liveOverdub.load(std::memory_order_acquire) != 0 &&
                        (ls == cap::LiveState::Overdub || ls == cap::LiveState::Looping ||
                         ls == cap::LiveState::LoopPending);
    }
    view.liveOverdub = overdubRequested || statusOverdub;
    view.liveUndoCount = static_cast<int>(overdubUndo_.size());
    view.takeCount = static_cast<int>(takeHistory_.size());
    view.activeTake = activeTakeIndex_;
    int tgtScene = 0, tgtTrack = 0;
    if (resolveTarget(tgtScene, tgtTrack))
    {
        const auto* buf = sh.ctx.samples->currentSample(tgtScene, tgtTrack);
        view.canAutoProcess = buf != nullptr && buf->frames > 0;
        if (view.canAutoProcess)
        {
            const auto& pb = sh.project()
                                 .scenes[static_cast<std::size_t>(tgtScene)]
                                 .tracks[static_cast<std::size_t>(tgtTrack)]
                                 .playback;
            view.activeDurationFrames = buf->frames;
            view.activeStartFrame = std::clamp<std::int64_t>(pb.start, 0, buf->frames);
            const std::int64_t len = pb.length > 0 ? std::min(pb.length, buf->frames - view.activeStartFrame)
                                                   : (buf->frames - view.activeStartFrame);
            view.activeEndFrame = view.activeStartFrame + len;
        }
        else
        {
            view.activeDurationFrames = 0;
            view.activeStartFrame = 0;
            view.activeEndFrame = 0;
        }
    }
    else
    {
        view.canAutoProcess = false;
        view.activeDurationFrames = 0;
        view.activeStartFrame = 0;
        view.activeEndFrame = 0;
    }
    view.settings = settings;
    if (sh.ctx.engine != nullptr)
    {
        const auto feed = sh.ctx.engine->feed();
        view.bpm = feed.bpm > 0 ? static_cast<double>(feed.bpm) : 120.0;
        view.ppq = feed.ppq;
        view.playing = feed.playing;
    }
    return &view;
}

bool SamplingPart::resolveTarget(int& outScene, int& outTrack) const
{
    if (sh.ctx.samples == nullptr)
        return false;
    if (sh.ctx.host != nullptr)
    {
        const int s = sh.scene(), t = sh.track();
        if (sh.ctx.samples->currentSample(s, t) != nullptr)
        {
            outScene = s;
            outTrack = t;
            return true;
        }
    }
    if (activeTakeIndex_ >= 0 && activeTakeIndex_ < static_cast<int>(takeHistory_.size()))
    {
        const auto& snap = takeHistory_[static_cast<std::size_t>(activeTakeIndex_)];
        if (sh.ctx.samples->currentSample(snap.scene, snap.track) != nullptr)
        {
            outScene = snap.scene;
            outTrack = snap.track;
            return true;
        }
    }
    if (liveTrack >= 0 && sh.ctx.samples->currentSample(liveScene, liveTrack) != nullptr)
    {
        outScene = liveScene;
        outTrack = liveTrack;
        return true;
    }
    const int s = sh.scene(), t = sh.track();
    if (sh.ctx.samples->currentSample(s, t) != nullptr)
    {
        outScene = s;
        outTrack = t;
        return true;
    }
    return false;
}

void SamplingPart::setPlaybackRegion(int scene, int track, std::int64_t start, std::int64_t length,
                                     std::int64_t loopStart, std::string_view label)
{
    if (sh.ctx.bus == nullptr)
        return;
    auto next =
        sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].playback;
    if (next.start == start && next.length == length && next.loopStart == loopStart)
        return;
    next.start = start;
    next.length = length;
    next.loopStart = loopStart;
    sh.bus().execute(
        edit::makeSetValue(label, domain::playbackValue(scene, track), std::move(next), edit::Coalesce::No));
}

bool SamplingPart::autoTrim(float thresholdDb, bool snapZero)
{
    int scene = 0, track = 0;
    if (! resolveTarget(scene, track))
        return false;
    const auto* buf = sh.ctx.samples->currentSample(scene, track);
    if (buf == nullptr || buf->frames <= 0)
        return false;
    const auto bounds = dsp::autoTrimBounds(*buf, thresholdDb, snapZero);
    if (! bounds.trimmed || bounds.end <= bounds.start)
        return false;
    dsp::SampleBuffer* trimmed = dsp::cloneTrimmed(*buf, bounds.start, bounds.end);
    if (trimmed == nullptr)
        return false;
    const bool isLive = liveTrack == track && liveScene == scene;
    if (isLive)
    {
        if (static_cast<int>(overdubUndo_.size()) >= kMaxOverdubUndoLayers)
            overdubUndo_.erase(overdubUndo_.begin());
        overdubUndo_.push_back(OverdubLayer {retainShared(buf), builtLiveSeq});
        liveUnsaved = true;
    }
    sh.ctx.samples->adoptAndInstallLiveBuffer(scene, track, trimmed);
    setPlaybackRegion(scene, track, 0, trimmed->frames, 0, "AUTO TRIM");
    if (activeTakeIndex_ >= 0 && activeTakeIndex_ < static_cast<int>(takeHistory_.size()))
    {
        auto& snap = takeHistory_[static_cast<std::size_t>(activeTakeIndex_)];
        if (snap.scene == scene && snap.track == track)
        {
            snap.buffer = retainShared(trimmed);
            snap.durationFrames = trimmed->frames;
            snap.trimmed = true;
        }
    }
    if (isLive && hub != nullptr)
        control(ControlId::LiveTakeReady, static_cast<float>(hub->status.liveSeq.load(std::memory_order_acquire)),
                false, track);
    return true;
}

bool SamplingPart::autoNormalize(float targetDb)
{
    int scene = 0, track = 0;
    if (! resolveTarget(scene, track))
        return false;
    const auto* buf = sh.ctx.samples->currentSample(scene, track);
    if (buf == nullptr || buf->frames <= 0)
        return false;
    dsp::SampleBuffer* norm = dsp::cloneNormalized(*buf, targetDb);
    if (norm == nullptr)
        return false;
    const bool isLive = liveTrack == track && liveScene == scene;
    if (isLive)
    {
        if (static_cast<int>(overdubUndo_.size()) >= kMaxOverdubUndoLayers)
            overdubUndo_.erase(overdubUndo_.begin());
        overdubUndo_.push_back(OverdubLayer {retainShared(buf), builtLiveSeq});
        liveUnsaved = true;
    }
    sh.ctx.samples->adoptAndInstallLiveBuffer(scene, track, norm);
    if (activeTakeIndex_ >= 0 && activeTakeIndex_ < static_cast<int>(takeHistory_.size()))
    {
        auto& snap = takeHistory_[static_cast<std::size_t>(activeTakeIndex_)];
        if (snap.scene == scene && snap.track == track)
        {
            snap.buffer = retainShared(norm);
            snap.durationFrames = norm->frames;
            snap.normalized = true;
        }
    }
    if (isLive && hub != nullptr)
        control(ControlId::LiveTakeReady, static_cast<float>(hub->status.liveSeq.load(std::memory_order_acquire)),
                false, track);
    return true;
}

bool SamplingPart::zeroCross(int flag)
{
    int scene = 0, track = 0;
    if (! resolveTarget(scene, track) || sh.ctx.bus == nullptr)
        return false;
    const auto* buf = sh.ctx.samples->currentSample(scene, track);
    if (buf == nullptr || buf->frames <= 1)
        return false;
    const auto& pb =
        sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].playback;
    const std::int64_t curStart = std::clamp<std::int64_t>(pb.start, 0, buf->frames - 1);
    const std::int64_t curLen =
        pb.length > 0 ? std::min(pb.length, buf->frames - curStart) : (buf->frames - curStart);
    const std::int64_t curEnd = std::clamp<std::int64_t>(curStart + curLen, curStart + 1, buf->frames);
    const double rate = buf->sampleRate > 0.0 ? buf->sampleRate : base::kEngineRate;
    const int windowFrames = std::max(1, static_cast<int>(std::lround(rate * 0.005)));
    const bool snapStart = (flag == 0 || flag == 1);
    const bool snapEnd = (flag == 0 || flag == 2);
    std::int64_t newStart = snapStart ? dsp::snapToZeroCrossing(*buf, curStart, windowFrames) : curStart;
    std::int64_t newEnd = snapEnd ? dsp::snapToZeroCrossing(*buf, curEnd, windowFrames) : curEnd;
    if (newEnd <= newStart)
    {
        if (snapStart && ! snapEnd)
            newStart = std::max<std::int64_t>(0, newEnd - 1);
        else
            newEnd = std::min(buf->frames, newStart + 1);
    }
    const std::int64_t newLoopStart =
        pb.loopStart == curStart ? newStart : std::clamp<std::int64_t>(pb.loopStart, newStart, newEnd);
    setPlaybackRegion(scene, track, newStart, newEnd - newStart, newLoopStart, "ZERO-CROSS SNAP");
    return true;
}

bool SamplingPart::selectTake(int index)
{
    if (index < 0 || index >= static_cast<int>(takeHistory_.size()) || sh.ctx.samples == nullptr)
        return false;
    const auto& snap = takeHistory_[static_cast<std::size_t>(index)];
    if (! snap.buffer)
        return false;
    activeTakeIndex_ = index;
    sh.ctx.samples->installLiveBuffer(snap.scene, snap.track, snap.buffer.get());
    setPlaybackRegion(snap.scene, snap.track, 0, snap.durationFrames, 0, "SELECT TAKE");
    if (snap.live && liveTrack == snap.track && liveScene == snap.scene && hub != nullptr)
        control(ControlId::LiveTakeReady, static_cast<float>(hub->status.liveSeq.load(std::memory_order_acquire)),
                false, snap.track);
    return true;
}

bool SamplingPart::discard(int track, int scene)
{
    auto* t = takeOf(scene & (base::kScenes - 1), track & (base::kTracks - 1));
    if (t == nullptr || ! unsaved(*t)) // another sample has replaced it: that one stays
        return false;
    const Take take = *t;
    std::erase_if(takes, [&](const Take& o) { return o.scene == take.scene && o.track == take.track; });
    std::erase_if(takeHistory_, [&](const TakeSnapshot& s) { return s.file == take.file; });
    if (takeHistory_.empty())
        activeTakeIndex_ = -1;
    else if (activeTakeIndex_ >= static_cast<int>(takeHistory_.size()))
        activeTakeIndex_ = static_cast<int>(takeHistory_.size()) - 1;
    if (sh.ctx.samples != nullptr)
        sh.ctx.samples->clearLiveBuffer(take.scene, take.track);
    domain::restoreSample(sh.bus(), take.scene, take.track, take.playback, take.slices, "DISCARD RECORDING");
    std::error_code ec;
    fs::remove(take.file, ec);
    if (take.live && liveTrack == take.track && liveScene == take.scene)
    {
        control(ControlId::LiveUnload, 0, false, take.track);
        forgetLive();
    }
    return true;
}
} // namespace app::track
