// registerSampling router wiring for sampling.* and live.* commands.
#include "app/views/track/SamplingInternal.h"

#include "app/SampleHost.h"
#include "domain/SampleEdits.h"

#include <algorithm>
#include <memory>
#include <string>
#include <string_view>

namespace app::track
{
namespace cap = base::capture;
using engine::bridge::ControlId;
using gui::screens::SamplingSetting;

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
    r.addCommand("sampling.normalize",
                 [part](const gui::UiCommand& c) { return part->edit(c.b, c.a, SamplingPart::Edit::Normalize); });
    r.addCommand("sampling.fadeIn",
                 [part](const gui::UiCommand& c) { return part->edit(c.b, c.a, SamplingPart::Edit::FadeIn); });
    r.addCommand("sampling.fadeOut",
                 [part](const gui::UiCommand& c) { return part->edit(c.b, c.a, SamplingPart::Edit::FadeOut); });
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
            domain::restoreSample(part->sh.bus(), scene, track, part->livePlayback, part->liveSlices, "UNLOAD TAKE");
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
