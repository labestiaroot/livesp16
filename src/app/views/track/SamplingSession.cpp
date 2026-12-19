// SamplingPart session lifecycle, CaptureHub management, settings dispatch, and bus/project guards.
#include "app/views/track/SamplingInternal.h"

#include "app/EngineHost.h"
#include "edit/Commands.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace app::track
{
namespace cap = base::capture;
using engine::bridge::ControlId;
using gui::screens::SamplingSetting;

SamplingPart::SamplingPart(Shared& s) : sh(s) {}

SamplingPart::~SamplingPart()
{
    if (hub != nullptr)
        hub->release();
}

engine::bridge::EngineBridge* SamplingPart::bridge() const noexcept
{
    return sh.ctx.engine != nullptr ? &sh.ctx.engine->bridge() : nullptr;
}

void SamplingPart::control(ControlId id, float value, bool flag, int a, int b) const
{
    if (auto* br = bridge())
        br->control(id, value, flag, a, b);
}

int SamplingPart::setting(SamplingSetting s) const noexcept
{
    return static_cast<int>(std::lround(settings[static_cast<std::size_t>(s)]));
}

// The hub, allocated and installed on first use. False = no memory for the ring (the toast says so).
bool SamplingPart::ensureHub()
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
void SamplingPart::installHub()
{
    auto* br = bridge();
    if (hub == nullptr || br == nullptr || installed)
        return;
    hub->retain(); // the engine slot's reference (a full queue gives it back through the destroy function)
    installed = br->installRaw(engine::bridge::InstallKind::CaptureHub, 0, 0, hub, &cap::releaseCaptureHub);
    if (installed)
        sendAll();
}

bool SamplingPart::ready()
{
    if (! ensureHub())
        return false;
    installHub();
    return true;
}

void SamplingPart::send(SamplingSetting s) const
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

void SamplingPart::sendAll() const
{
    for (int s = 0; s < gui::screens::kSamplingSettings; ++s)
        send(static_cast<SamplingSetting>(s));
    control(ControlId::LiveRetro, 0, liveRetro);
}

void SamplingPart::monitor() const
{
    control(ControlId::Monitor, 0, samplingOpen || liveOpen);
}

Take* SamplingPart::takeOf(int scene, int track)
{
    for (auto& t : takes)
        if (t.scene == scene && t.track == track)
            return &t;
    return nullptr;
}

const Take* SamplingPart::takeOf(int scene, int track) const
{
    for (const auto& t : takes)
        if (t.scene == scene && t.track == track)
            return &t;
    return nullptr;
}

// The track plays the sample `id`.
bool SamplingPart::plays(int scene, int track, const std::string& id) const
{
    const auto& tr = sh.project()
                         .scenes[static_cast<std::size_t>(scene & (base::kScenes - 1))]
                         .tracks[static_cast<std::size_t>(track & (base::kTracks - 1))];
    return tr.playback.sample == id;
}

// Not saved yet, and still on its track (or on its way there).
bool SamplingPart::unsaved(const Take& t) const
{
    return t.sample.empty() || plays(t.scene, t.track, t.sample);
}

bool SamplingPart::unsavedAt(int scene, int track) const
{
    const auto* t = takeOf(scene, track);
    return t != nullptr && unsaved(*t);
}

// A take is on its way to (scene, track): SAMPLING in standby or recording, a live take armed or recording, or a
// finished take not built yet.
bool SamplingPart::pendingAt(int scene, int track) const
{
    if (armRequested && armScene == scene && armTrack == track)
        return true;
    if (hub == nullptr)
        return false;
    const auto& st = hub->status;
    const auto rec = static_cast<cap::RecState>(st.state.load(std::memory_order_acquire));
    if ((rec == cap::RecState::Standby || rec == cap::RecState::Recording ||
         (rec == cap::RecState::Done && st.takeSeq.load(std::memory_order_relaxed) != builtSeq)) &&
        st.takeScene.load(std::memory_order_relaxed) == scene && st.takeTrack.load(std::memory_order_relaxed) == track)
        return true;
    const auto live = static_cast<cap::LiveState>(st.liveState.load(std::memory_order_acquire));
    if ((live == cap::LiveState::Armed || live == cap::LiveState::Recording || live == cap::LiveState::Overdub ||
         (live == cap::LiveState::Done && st.liveSeq.load(std::memory_order_relaxed) != builtLiveSeq)) &&
        st.liveScene.load(std::memory_order_relaxed) == scene && st.liveTrack.load(std::memory_order_relaxed) == track)
        return true;
    return overdubJobsInFlight > 0 && liveScene == scene && liveTrack == track;
}

bool SamplingPart::protects(int scene, int track) const
{
    return unsavedAt(scene, track) || pendingAt(scene, track);
}

bool SamplingPart::pendingAny() const
{
    for (int s = 0; s < base::kScenes; ++s)
        for (int t = 0; t < base::kTracks; ++t)
            if (pendingAt(s, t))
                return true;
    return false;
}

// The bus guard: an edit that replaces a protected slot's track or scene whole is refused.
bool SamplingPart::refuses(const edit::Command& c)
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
std::string SamplingPart::projectChangeBlocked() const
{
    const bool live = liveTrack >= 0 && liveUnsaved && unsavedAt(liveScene, liveTrack);
    return live || pendingAny() ? std::string("Save or unload the live take before changing projects") : std::string();
}

// A new project: nothing recorded into the old one belongs to it.
void SamplingPart::projectReplaced()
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

void SamplingPart::forgetLive()
{
    liveTrack = -1;
    liveUnsaved = false;
    liveSample.clear();
    overdubRequested = false;
    overdubUndo_.clear();
}
} // namespace app::track
