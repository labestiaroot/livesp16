// SAMPLING/EDIT and LIVE SAMPLING (sampling/Commands.md, SamplingView.h): the app's sampling session. It owns the
// capture hub (allocated on the first REC or arm, installed in the engine's SamplingStage through the bridge), sends
// the session values the screens set (sampling.set) as the stage's ControlIds, and watches the hub's status once per
// frame: a finished take (sampling: Done; live: the window complete) is copied out of the ring, written to
// <library>/Recordings/ as a 16-bit WAV, decoded onto its track and assigned through domain/SampleEdits (one undo
// step). A live take is then reported to the LiveSampler (LiveTakeReady) so LOOP AFTER REC starts at the next
// boundary.
//
// A take stays "unsaved" (RECORDED TEMP., SMP-010) until it is saved or discarded: DISCARD puts the track's previous
// sample and slices back (undoable) and deletes the file. v2 writes the take into Recordings/ at once (v1 kept a part
// file until SAVE); live.save marks it saved.
//
// Takes own their slot (scene, track) — a take is the track's only while the track plays it:
//   - An unsaved take whose track no longer plays it (another sample loaded, the assignment undone) is not unsaved:
//     no badge, no DISCARD. The live take is then off its track: the LiveSampler stops its loop triggers.
//   - Protected: a slot with an unsaved take, or with a take on its way (SAMPLING in standby or recording, a live take
//     armed or recording, a finished one not on its track yet). The bus guard refuses any edit that replaces such a
//     slot's track or scene whole (a swap, a paste, a delete, an import, the undo or redo of one): the take would land
//     on, or be discarded over, another track. The UI's UNSAVED TAKE flags (HOME's swap guard) follow the unsaved ones.
//   - UNLOAD (LIVE SAMPLING) takes the live take off its own slot: the track's sample before the take comes back (the
//     take's file stays in Recordings/); a sample that has replaced the take since stays where it is.
//   - OPEN / CREATE NEW (AppContext::projectChangeBlocked) wait while the live take is unsaved or a take is on its way;
//     a new project forgets the other takes (they are in Recordings/ already) and the live take.
#include "app/views/track/TrackShared.h"

#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/SampleHost.h"
#include "base/rt/CaptureHub.h"
#include "domain/ModelSlots.h"
#include "domain/SampleEdits.h"
#include "dsp/SampleBuffer.h"
#include "dsp/SampleOps.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "edit/SetValue.h"
#include "engine/bridge/EngineBridge.h"
#include "engine/taps/LiveSampler.h"
#include "engine/taps/SamplingStage.h"
#include "gui/core/ScreenHost.h"
#include "gui/screens/sampling/SamplingView.h"
#include "model/Project.h"
#include "platform/shared/audio/WavWriter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <new>
#include <string>
#include <system_error>
#include <vector>

namespace app::track
{
namespace
{
namespace fs = std::filesystem;
namespace cap = base::capture;
namespace lib = services::library;
using engine::bridge::ControlId;
using gui::screens::SamplingSetting;

constexpr int kChunk = 4096;
constexpr int kMaxOverdubUndoLayers = 8;
constexpr int kMaxRecordedTakes = 8;
// Ring length: the longest take plus room for PRE-ROLL, the input latency and a live take's margins.
constexpr double kRingSeconds = engine::taps::kMaxTakeSeconds + 8.0;
// LIVE SAMPLING's REC LENGTH (bars, live.length) → the LiveSampler's length index (beats; 8 bars clamps to 16 beats).
constexpr std::array<int, 6> kLiveLengthIndex {2, 3, 4, 5, 6, 6};

struct SampleBufferRelease
{
    void operator()(const dsp::SampleBuffer* b) const noexcept { dsp::release(b); }
};
using RetainedSamplePtr = std::shared_ptr<const dsp::SampleBuffer>;

RetainedSamplePtr retainShared(const dsp::SampleBuffer* b)
{
    if (b == nullptr)
        return {};
    dsp::retain(b);
    return RetainedSamplePtr(b, SampleBufferRelease {});
}

struct OverdubLayer
{
    RetainedSamplePtr buffer;
    std::uint32_t seq = 0;
};

struct TakeSnapshot
{
    std::uint32_t takeSeq = 0;
    int scene = 0;
    int track = 0;
    RetainedSamplePtr buffer;
    std::int64_t durationFrames = 0;
    bool normalized = false;
    bool trimmed = false;
    bool live = false;
    std::string label;
    std::string sampleId;
    fs::path file;
};

struct Take
{
    int scene = 0, track = 0;
    fs::path file;
    model::Playback playback; // the track before the take (DISCARD)
    model::SliceSettings slices;
    bool live = false;
    std::string sample; // the take's sample id once it is on its track ("" = not yet)
};

struct SamplingPart : std::enable_shared_from_this<SamplingPart>
{
    explicit SamplingPart(Shared& s) : sh(s) {}
    ~SamplingPart()
    {
        if (hub != nullptr)
            hub->release();
    }
    SamplingPart(const SamplingPart&) = delete;
    SamplingPart& operator= (const SamplingPart&) = delete;

    Shared& sh;
    cap::CaptureHub* hub = nullptr; // our reference (the engine's slot holds its own)
    bool installed = false;
    std::array<float, gui::screens::kSamplingSettings> settings = gui::screens::kSamplingDefaults;
    std::uint32_t builtSeq = 0, builtLiveSeq = 0;
    std::vector<Take> takes; // unsaved, one per (scene, track) at most
    int liveTrack = -1, liveScene = 0;
    bool liveUnsaved = false;
    std::string liveSample;       // the live take's sample id once on its track ("" = not yet)
    model::Playback livePlayback; // its track before the take (UNLOAD)
    model::SliceSettings liveSlices;
    bool armRequested = false; // LIVE ARM sent, the engine not armed on it yet
    int armScene = 0, armTrack = 0;
    bool liveRetro = false;
    bool overdubRequested = false;
    int overdubJobsInFlight = 0;
    std::vector<OverdubLayer> overdubUndo_;
    std::vector<TakeSnapshot> takeHistory_;
    int activeTakeIndex_ = -1;
    bool samplingOpen = false, liveOpen = false;
    gui::screens::SamplingView view;
    edit::Subscription opened; // the bus: a new project
    edit::ChangeSet exchanged; // the guard's scratch

    engine::bridge::EngineBridge* bridge() const noexcept
    {
        return sh.ctx.engine != nullptr ? &sh.ctx.engine->bridge() : nullptr;
    }
    void control(ControlId id, float value, bool flag = false, int a = 0, int b = 0) const
    {
        if (auto* br = bridge())
            br->control(id, value, flag, a, b);
    }
    int setting(SamplingSetting s) const noexcept
    {
        return static_cast<int>(std::lround(settings[static_cast<std::size_t>(s)]));
    }

    // The hub, allocated and installed on first use. False = no memory for the ring (the toast says so).
    bool ensureHub()
    {
        if (hub != nullptr)
            return true;
        auto* h = new (std::nothrow) cap::CaptureHub;
        if (h == nullptr || ! h->ring.allocate(static_cast<std::int64_t>(kRingSeconds * base::kEngineRate)))
        {
            delete h;
            sh.toast("Not enough memory to record");
            return false;
        }
        h->sampleRate = base::kEngineRate;
        hub = h;
        return true;
    }
    // The hub into the engine (once; again after a full queue refused it), then the session values.
    void installHub()
    {
        auto* br = bridge();
        if (hub == nullptr || br == nullptr || installed)
            return;
        hub->retain(); // the engine slot's reference (a full queue gives it back through the destroy function)
        installed = br->installRaw(engine::bridge::InstallKind::CaptureHub, 0, 0, hub, &cap::releaseCaptureHub);
        if (installed)
            sendAll();
    }
    bool ready()
    {
        if (! ensureHub())
            return false;
        installHub();
        return true;
    }

    void send(SamplingSetting s) const
    {
        const int v = setting(s);
        switch (s)
        {
        case gui::screens::kSmpSource: control(ControlId::SamplingSource, static_cast<float>(v)); break;
        case gui::screens::kSmpThreshold: control(ControlId::SamplingThreshold, static_cast<float>(v)); break;
        case gui::screens::kSmpLength: control(ControlId::SamplingLength, static_cast<float>(v)); break;
        case gui::screens::kSmpQuantize: control(ControlId::SamplingQuantize, static_cast<float>(v)); break;
        case gui::screens::kLiveLength:
            control(ControlId::LiveLength,
                    static_cast<float>(kLiveLengthIndex[static_cast<std::size_t>(std::clamp(v, 0, 5))]));
            break;
        case gui::screens::kLiveLoopAfterRec: control(ControlId::LiveLoopAfterRec, 0, v != 0); break;
        case gui::screens::kLiveNudge: control(ControlId::LiveNudge, static_cast<float>(v)); break;
        default: break; // live.track, live.saveTo: the session's own
        }
    }
    void sendAll() const
    {
        for (int s = 0; s < gui::screens::kSamplingSettings; ++s)
            send(static_cast<SamplingSetting>(s));
        control(ControlId::LiveRetro, 0, liveRetro);
    }
    void monitor() const { control(ControlId::Monitor, 0, samplingOpen || liveOpen); }

    // ---- takes ----
    Take* takeOf(int scene, int track)
    {
        for (auto& t : takes)
            if (t.scene == scene && t.track == track)
                return &t;
        return nullptr;
    }
    const Take* takeOf(int scene, int track) const
    {
        for (const auto& t : takes)
            if (t.scene == scene && t.track == track)
                return &t;
        return nullptr;
    }
    // The track plays the sample `id`.
    bool plays(int scene, int track, const std::string& id) const
    {
        const auto& tr = sh.project()
                             .scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                             .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
        return tr.playback.sample == id;
    }
    // Not saved yet, and still on its track (or on its way there).
    bool unsaved(const Take& t) const { return t.sample.empty() || plays(t.scene, t.track, t.sample); }
    bool unsavedAt(int scene, int track) const
    {
        const auto* t = takeOf(scene, track);
        return t != nullptr && unsaved(*t);
    }
    // A take is on its way to (scene, track): SAMPLING in standby or recording, a live take armed or recording, or a
    // finished take not built yet.
    bool pendingAt(int scene, int track) const
    {
        if (armRequested && armScene == scene && armTrack == track)
            return true;
        if (hub == nullptr)
            return false;
        const auto& st = hub->status;
        const auto rec = static_cast<cap::RecState>(st.state.load(std::memory_order_acquire));
        if ((rec == cap::RecState::Standby || rec == cap::RecState::Recording ||
             (rec == cap::RecState::Done && st.takeSeq.load(std::memory_order_relaxed) != builtSeq)) &&
            st.takeScene.load(std::memory_order_relaxed) == scene &&
            st.takeTrack.load(std::memory_order_relaxed) == track)
            return true;
        const auto live = static_cast<cap::LiveState>(st.liveState.load(std::memory_order_acquire));
        if ((live == cap::LiveState::Armed || live == cap::LiveState::Recording ||
             live == cap::LiveState::Overdub ||
             (live == cap::LiveState::Done && st.liveSeq.load(std::memory_order_relaxed) != builtLiveSeq)) &&
            st.liveScene.load(std::memory_order_relaxed) == scene &&
            st.liveTrack.load(std::memory_order_relaxed) == track)
            return true;
        return overdubJobsInFlight > 0 && liveScene == scene && liveTrack == track;
    }
    bool protects(int scene, int track) const { return unsavedAt(scene, track) || pendingAt(scene, track); }
    bool pendingAny() const
    {
        for (int s = 0; s < base::kScenes; ++s)
            for (int t = 0; t < base::kTracks; ++t)
                if (pendingAt(s, t))
                    return true;
        return false;
    }

    // The bus guard: an edit that replaces a protected slot's track or scene whole is refused (the header).
    bool refuses(const edit::Command& c)
    {
        exchanged.clear();
        edit::collectExchanged(c, exchanged);
        for (const auto& x : exchanged.structural())
        {
            if ((x.kind != edit::Structure::Scene && x.kind != edit::Structure::Track) || ! x.scope.scene.valid())
                continue;
            const int scene = x.scope.scene.value();
            bool hit = false;
            if (x.kind == edit::Structure::Track)
                hit = x.scope.track.valid() && protects(scene, x.scope.track.value());
            else
                for (int t = 0; t < base::kTracks && ! hit; ++t)
                    hit = protects(scene, t);
            if (hit)
            {
                sh.toast("Save the take on that track first");
                return true;
            }
        }
        return false;
    }
    // Why the project may not change now ("" = it may).
    std::string projectChangeBlocked() const
    {
        const bool live = liveTrack >= 0 && liveUnsaved && unsavedAt(liveScene, liveTrack);
        return live || pendingAny() ? std::string("Save or unload the live take before changing projects")
                                    : std::string();
    }
    // A new project: nothing recorded into the old one belongs to it.
    void projectReplaced()
    {
        takes.clear();
        takeHistory_.clear();
        activeTakeIndex_ = -1;
        if (liveTrack >= 0)
            control(ControlId::LiveUnload, 0, false, liveTrack);
        forgetLive();
        armRequested = false;
        if (hub != nullptr)
        {
            builtSeq = hub->status.takeSeq.load(std::memory_order_acquire);
            builtLiveSeq = hub->status.liveSeq.load(std::memory_order_acquire);
        }
    }
    void forgetLive()
    {
        liveTrack = -1;
        liveUnsaved = false;
        liveSample.clear();
        overdubRequested = false;
        overdubUndo_.clear();
    }

    fs::path recordings() const
    {
        if (sh.ctx.samples == nullptr)
            return {};
        const auto& lib = sh.ctx.samples->tracks().roots().library;
        return lib.empty() ? fs::path {} : lib / "Recordings";
    }

    fs::path freeName(const fs::path& dir, int scene, int track) const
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

    // `frames` frames from `fetch(at, n, l, r)` (false = lost) → a 16-bit WAV of `channels` (1: the left side) at
    // `file`, written as a part file and renamed. False = failed (nothing left behind).
    template <class Fetch>
    static bool writeWav(const fs::path& file, double rate, int channels, std::int64_t frames, Fetch&& fetch)
    {
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        auto part = file;
        part += ".part";
        platform::shared::WavWriter w;
        if (frames <= 0 || ! w.open(part.string(), static_cast<int>(rate), channels, platform::shared::WavSampleFormat::Pcm16))
            return false;
        std::vector<float> l(kChunk), r(kChunk);
        std::vector<std::int16_t> out(static_cast<std::size_t>(kChunk * channels));
        const auto pcm = [](float x) {
            return static_cast<std::int16_t>(std::lround(std::clamp(x, -1.0f, 1.0f) * 32767.0f));
        };
        bool ok = true;
        for (std::int64_t at = 0; ok && at < frames; at += kChunk)
        {
            const int n = static_cast<int>(std::min<std::int64_t>(kChunk, frames - at));
            ok = fetch(at, n, l.data(), r.data());
            for (int i = 0; ok && i < n; ++i)
            {
                out[static_cast<std::size_t>(i * channels)] = pcm(l[static_cast<std::size_t>(i)]);
                if (channels > 1)
                    out[static_cast<std::size_t>(i * channels + 1)] = pcm(r[static_cast<std::size_t>(i)]);
            }
            ok = ok && w.write(std::span<const std::int16_t>(out.data(), static_cast<std::size_t>(n * channels)));
        }
        ok = w.close() && ok;
        if (ok)
            fs::rename(part, file, ec);
        if (! ok || ec)
        {
            fs::remove(part, ec);
            return false;
        }
        return true;
    }

    // Ring [from, from + frames) → Recordings/. Empty path = failed.
    fs::path writeTake(int scene, int track, std::int64_t from, std::int64_t frames, int channels)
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
    void loadTake(int scene, int track, const fs::path& file, bool live, std::uint32_t seq)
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
    void assignFile(int scene, int track, const fs::path& file, bool resetSlices, bool keepRegion, bool live,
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

    // ---- EDIT (SMP-009, UID-780/781): the selected track's selection = its START … START + LENGTH.
    enum class Edit
    {
        Save,
        Normalize,
        FadeIn,
        FadeOut
    };

    static std::string safeName(std::string_view name)
    {
        std::string out;
        for (const char c : name)
            out.push_back(c == '/' || c == '\\' || c == ':' || static_cast<unsigned char>(c) < 0x20 ? '_' : c);
        while (! out.empty() && (out.back() == ' ' || out.back() == '.'))
            out.pop_back();
        return out;
    }

    static fs::path freeFile(const fs::path& dir, const std::string& stem)
    {
        std::error_code ec;
        fs::path f = dir / (stem + ".wav");
        for (int n = 2; fs::exists(f, ec); ++n)
            f = dir / (stem + " " + std::to_string(n) + ".wav");
        return f;
    }

    bool edit(int scene, int track, Edit op, std::string_view name = {}, bool replace = false)
    {
        scene &= base::kScenes - 1;
        track &= base::kTracks - 1;
        const auto dir = recordings();
        const auto* b = sh.ctx.samples != nullptr
                            ? sh.ctx.samples->currentSample(scene, track)
                            : nullptr;
        if (dir.empty() || b == nullptr || b->frames <= 0)
        {
            sh.toast("No sample on this track");
            return false;
        }
        const auto& tr = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        const std::int64_t start = std::clamp<std::int64_t>(tr.playback.start, 0, b->frames - 1);
        const std::int64_t length = tr.playback.length > 0 ? std::min(tr.playback.length, b->frames - start)
                                                           : b->frames - start;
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
            const float x = static_cast<float>(static_cast<double>(i - start) / static_cast<double>(std::max<std::int64_t>(1, length - 1)));
            switch (op)
            {
            case Edit::Normalize: return gain;
            case Edit::FadeIn: return x;
            case Edit::FadeOut: return 1.0f - x;
            default: return 1.0f;
            }
        };
        const auto file = freeFile(dir, stem + (op == Edit::Normalize ? " NORM" : op == Edit::FadeIn ? " FADE IN" : " FADE OUT"));
        const bool ok = writeWav(file, b->sampleRate, channels, b->frames, [&](std::int64_t at, int n, float* l, float* r) {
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

    void frame()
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
        if (seq != builtSeq && static_cast<cap::RecState>(st.state.load(std::memory_order_acquire)) == cap::RecState::Done)
        {
            const auto start = st.takeStart.load(std::memory_order_relaxed), end = st.takeEnd.load(std::memory_order_relaxed);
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
        if (liveSeq != builtLiveSeq && static_cast<cap::LiveState>(st.liveState.load(std::memory_order_acquire)) ==
                                           cap::LiveState::Done)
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
                                    job->mixed.reset(dsp::allocateSampleBuffer(
                                        b.frames, outCh, b.sampleRate, dsp::SampleStorage::Float32));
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
                                            ? std::clamp<std::int64_t>(job->margin + job->nudge, 0,
                                                                       b.frames - job->length)
                                            : 0;
                                    const int fadeFrames = engine::taps::computeLoopCrossfadeFrames(b.sampleRate);
                                    for (int c = 0; c < outCh; ++c)
                                    {
                                        float* dst = dsp::writableChannel(job->mixed.get(), c);
                                        const float* pass =
                                            (c == 0 || job->ringChannels == 1) ? job->passL.data() : job->passR.data();
                                        engine::taps::blendOverdubLayer(dst + loopOffset, pass, dst + loopOffset,
                                                                        mixLen, fadeFrames);
                                    }
                                },
                                [self, job] {
                                    auto part = self.lock();
                                    if (! part)
                                        return;
                                    part->overdubJobsInFlight = std::max(0, part->overdubJobsInFlight - 1);
                                    if (part->sh.ctx.samples == nullptr || part->liveTrack != job->track ||
                                        part->liveScene != job->scene ||
                                        part->sh.ctx.samples->currentSample(job->scene, job->track) !=
                                            job->base.get())
                                        return;
                                    if (! job->mixed)
                                    {
                                        part->sh.toast("Not enough memory for overdub");
                                        part->control(ControlId::LiveTakeReady, static_cast<float>(job->liveSeq),
                                                      false, job->track);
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

    const gui::screens::SamplingView* fill()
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

    bool resolveTarget(int& outScene, int& outTrack) const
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

    void setPlaybackRegion(int scene, int track, std::int64_t start, std::int64_t length, std::int64_t loopStart,
                           std::string_view label)
    {
        if (sh.ctx.bus == nullptr)
            return;
        auto next = sh.project().scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)].playback;
        if (next.start == start && next.length == length && next.loopStart == loopStart)
            return;
        next.start = start;
        next.length = length;
        next.loopStart = loopStart;
        sh.bus().execute(edit::makeSetValue(label, domain::playbackValue(scene, track), std::move(next),
                                            edit::Coalesce::No));
    }

    bool autoTrim(float thresholdDb, bool snapZero)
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

    bool autoNormalize(float targetDb)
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

    bool zeroCross(int flag)
    {
        int scene = 0, track = 0;
        if (! resolveTarget(scene, track) || sh.ctx.bus == nullptr)
            return false;
        const auto* buf = sh.ctx.samples->currentSample(scene, track);
        if (buf == nullptr || buf->frames <= 1)
            return false;
        const auto& pb = sh.project()
                             .scenes[static_cast<std::size_t>(scene)]
                             .tracks[static_cast<std::size_t>(track)]
                             .playback;
        const std::int64_t curStart = std::clamp<std::int64_t>(pb.start, 0, buf->frames - 1);
        const std::int64_t curLen = pb.length > 0 ? std::min(pb.length, buf->frames - curStart)
                                                  : (buf->frames - curStart);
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

    bool selectTake(int index)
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

    bool discard(int track, int scene)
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
};
} // namespace

void registerSampling(UiRouter& r, Shared& sh)
{
    auto part = std::make_shared<SamplingPart>(sh);
    r.addView(params::RouteId::Sampling, [part] { return static_cast<const void*>(part->fill()); });
    r.addFrame([part](double) { part->frame(); });
    const std::weak_ptr<SamplingPart> self = part;
    if (sh.ctx.bus != nullptr)
    {
        sh.ctx.bus->setGuard([self](const edit::Command& c) {
            const auto p = self.lock();
            return p && p->refuses(c);
        });
        part->opened = sh.ctx.bus->subscribe([self](const edit::ChangeSet& c) {
            if (const auto p = self.lock(); p && c.touches(edit::Structure::Project))
                p->projectReplaced();
        });
    }
    sh.ctx.projectChangeBlocked = [self] {
        const auto p = self.lock();
        return p ? p->projectChangeBlocked() : std::string();
    };
    r.addCommand("sampling.screen", [part](const gui::UiCommand& c) {
        part->samplingOpen = c.a != 0;
        part->control(ControlId::SamplingScreen, 0, part->samplingOpen);
        part->monitor();
        return true;
    });
    r.addCommand("sampling.record", [part](const gui::UiCommand& c) {
        if (! part->ready())
            return false;
        part->control(ControlId::SamplingRec, 0, true, c.b & (base::kScenes - 1), c.a & (base::kTracks - 1));
        return true;
    });
    r.addCommand("sampling.stop", [part](const gui::UiCommand& c) {
        part->control(ControlId::SamplingRec, 0, false, c.b & (base::kScenes - 1), c.a & (base::kTracks - 1));
        return true;
    });
    r.addCommand("sampling.drop", [part](const gui::UiCommand& c) {
        part->control(ControlId::SamplingDrop, 0, false, c.b & (base::kScenes - 1), c.a & (base::kTracks - 1));
        return true;
    });
    r.addCommand("sampling.discard", [part](const gui::UiCommand& c) { return part->discard(c.a, c.b); });
    // The leave question's SAVE…: the take is already in Recordings/ — it stays on the track, no longer unsaved.
    r.addCommand("sampling.keep", [part](const gui::UiCommand& c) {
        const int track = c.a & (base::kTracks - 1), scene = c.b & (base::kScenes - 1);
        if (part->takeOf(scene, track) == nullptr)
            return false;
        std::erase_if(part->takes, [&](const Take& t) { return t.scene == scene && t.track == track; });
        part->sh.toast("Saved to Recordings/");
        return true;
    });
    // EDIT (sampling.editList): a = track, b = scene. SAVE SELECTION: the name rides on the id, c = 1 SAVE & REPLACE.
    r.addCommand("sampling.normalize", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::Normalize);
    });
    r.addCommand("sampling.fadeIn", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::FadeIn);
    });
    r.addCommand("sampling.fadeOut", [part](const gui::UiCommand& c) {
        return part->edit(c.b, c.a, SamplingPart::Edit::FadeOut);
    });
    r.addCommand("sampling.saveSelection.", [part](const gui::UiCommand& c) {
        const auto name = c.id.substr(std::string_view("sampling.saveSelection.").size());
        return part->edit(c.b, c.a, SamplingPart::Edit::Save, name, c.c == 1);
    });
    r.addCommand("sampling.autoTrim", [part](const gui::UiCommand& c) {
        const float thresholdDb = c.a == 0 ? -48.0f : (c.a < 0 ? static_cast<float>(c.a) : -static_cast<float>(c.a));
        const bool snapZero = (c.a == 0 && c.b == 0) ? true : (c.b > 0);
        return part->autoTrim(thresholdDb, snapZero);
    });
    r.addCommand("sampling.autoNormalize", [part](const gui::UiCommand& c) {
        const float targetDb =
            c.a == 0 ? -0.3f
                     : std::clamp(c.a < 0 ? static_cast<float>(c.a) * 0.1f : -static_cast<float>(c.a) * 0.1f, -60.0f,
                                  0.0f);
        return part->autoNormalize(targetDb);
    });
    r.addCommand("sampling.zeroCross", [part](const gui::UiCommand& c) { return part->zeroCross(c.a); });
    r.addCommand("sampling.selectTake", [part](const gui::UiCommand& c) { return part->selectTake(c.a); });
    r.addCommand("sampling.set", [part](const gui::UiCommand& c) {
        if (c.a < 0 || c.a >= gui::screens::kSamplingSettings)
            return false;
        part->settings[static_cast<std::size_t>(c.a)] = static_cast<float>(c.b);
        part->send(static_cast<SamplingSetting>(c.a));
        return true;
    });
    r.addCommand("live.screen", [part](const gui::UiCommand& c) {
        part->liveOpen = c.a != 0;
        part->control(ControlId::LiveMode, 0, part->liveOpen);
        if (! part->liveOpen)
        {
            part->armRequested = false; // LIVE off disarms (a running take completes: the status shows it)
            part->overdubRequested = false;
        }
        part->monitor();
        return true;
    });
    r.addCommand("live.arm", [part](const gui::UiCommand& c) {
        if (! part->ready())
            return false;
        part->control(ControlId::LiveArm, 0, false, c.a & (base::kScenes - 1), c.b & (base::kTracks - 1));
        part->armRequested = true;
        part->armScene = c.a & (base::kScenes - 1);
        part->armTrack = c.b & (base::kTracks - 1);
        return true;
    });
    r.addCommand("live.disarm", [part](const gui::UiCommand&) {
        part->control(ControlId::LiveDisarm, 0);
        part->armRequested = false;
        part->overdubRequested = false;
        return true;
    });
    r.addCommand("live.retro", [part](const gui::UiCommand& c) {
        part->liveRetro = c.a != 0;
        if (part->liveRetro)
            part->overdubRequested = false;
        part->control(ControlId::LiveRetro, 0, part->liveRetro);
        return true;
    });
    r.addCommand("live.overdub", [part](const gui::UiCommand& c) {
        const int scene = c.b & (base::kScenes - 1);
        const int track = c.c & (base::kTracks - 1);
        bool currentlyOn = part->overdubRequested;
        if (! currentlyOn && part->hub != nullptr)
        {
            const auto& st = part->hub->status;
            const auto ls = static_cast<cap::LiveState>(st.liveState.load(std::memory_order_acquire));
            currentlyOn = st.liveOverdub.load(std::memory_order_acquire) != 0 &&
                          (ls == cap::LiveState::Overdub || ls == cap::LiveState::Looping ||
                           ls == cap::LiveState::LoopPending);
        }
        const bool on = c.a < 0 ? ! currentlyOn : (c.a != 0);
        if (on)
        {
            if (part->liveRetro || part->liveTrack < 0 || scene != part->liveScene || track != part->liveTrack)
                return false;
            if (! part->ready())
                return false;
        }
        part->overdubRequested = on;
        part->control(ControlId::LiveOverdub, 0, on, scene, track);
        return true;
    });
    r.addCommand("live.undoLayer", [part](const gui::UiCommand&) {
        if (part->overdubUndo_.empty() || part->liveTrack < 0 || part->sh.ctx.samples == nullptr ||
            part->overdubJobsInFlight > 0)
            return false;
        if (part->hub != nullptr)
        {
            const auto ls = static_cast<cap::LiveState>(part->hub->status.liveState.load(std::memory_order_acquire));
            if (ls == cap::LiveState::Overdub)
                return false;
        }
        auto top = std::move(part->overdubUndo_.back());
        part->overdubUndo_.pop_back();
        part->sh.ctx.samples->installLiveBuffer(part->liveScene, part->liveTrack, top.buffer.get());
        const std::uint32_t seq =
            part->hub != nullptr ? part->hub->status.liveSeq.load(std::memory_order_acquire) : top.seq;
        part->control(ControlId::LiveTakeReady, static_cast<float>(seq), false, part->liveTrack);
        return true;
    });
    r.addCommand("live.nudge", [part](const gui::UiCommand& c) {
        part->settings[gui::screens::kLiveNudge] = static_cast<float>(c.a);
        part->send(gui::screens::kLiveNudge);
        return true;
    });
    // UNLOAD: the live take off its own slot (the header), whatever scene and track the screen names.
    r.addCommand("live.unload", [part](const gui::UiCommand&) {
        if (part->liveTrack < 0)
            return false;
        const int scene = part->liveScene, track = part->liveTrack;
        part->control(ControlId::LiveUnload, 0, false, track);
        if (part->sh.ctx.samples != nullptr)
            part->sh.ctx.samples->clearLiveBuffer(scene, track);
        const bool onTrack = ! part->liveSample.empty() && part->plays(scene, track, part->liveSample);
        std::erase_if(part->takes, [&](const Take& t) { return t.live && t.scene == scene && t.track == track; });
        part->forgetLive();
        if (onTrack)
            domain::restoreSample(part->sh.bus(), scene, track, part->livePlayback, part->liveSlices,
                                  "UNLOAD TAKE");
        return true;
    });
    r.addCommand("live.save", [part](const gui::UiCommand&) {
        if (part->liveTrack < 0)
            return false;
        // The take is already in Recordings/ (SAVE TO = LIBRARY, the one choice): it is no longer unsaved.
        std::erase_if(part->takes, [&](const Take& t) {
            return t.live && t.scene == part->liveScene && t.track == part->liveTrack;
        });
        part->liveUnsaved = false;
        part->sh.toast("Saved to Recordings/");
        return true;
    });
}
} // namespace app::track
