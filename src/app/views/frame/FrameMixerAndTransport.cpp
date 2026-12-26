// FrameArea Arranger, Mixer, Rack, AFS routing, BPM/Quantize and Transport command wiring.
#include "app/views/frame/FrameAreaInternal.h"

#include "app/EngineHost.h"
#include "app/MidiHost.h"
#include "app/SurfaceHost.h"
#include "edit/Commands.h"
#include "engine/Engine.h"
#include "engine/notes/NoteRouter.h"
#include "engine/scene/SceneImage.h"

#include <algorithm>
#include <memory>

namespace app
{
namespace
{
namespace arr = domain::arrangement;
using gui::UiCommand;
using SwitchMsg = engine::bridge::SwitchMsg;
using SwitchOp = engine::bridge::SwitchOp;
} // namespace

void registerFrameArranger(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView(params::RouteId::Arranger, [s] { return static_cast<const void*>(s->arrangerView()); });
    r.addCommand("arranger.insertCurrent",
                 [s](const UiCommand& c)
                 {
                     const auto [scene, pattern] = s->current();
                     return s->run(arr::insertRow(s->project(), c.a, arr::rowOf(scene, pattern)));
                 });
    r.addCommand("arranger.move", [s](const UiCommand& c) { return s->run(arr::moveRow(s->project(), c.a, c.b)); });
    r.addCommand("arranger.duplicate",
                 [s](const UiCommand& c) { return s->run(arr::duplicateRow(s->project(), c.a)); });
    r.addCommand("arranger.copy", [s](const UiCommand& c) { return s->rows.copy(s->project(), c.a); });
    r.addCommand("arranger.paste", [s](const UiCommand& c) { return s->run(s->rows.pasteBefore(s->project(), c.a)); });
    r.addCommand("arranger.delete", [s](const UiCommand& c) { return s->run(arr::deleteRow(s->project(), c.a)); });
    r.addCommand("arranger.clear", [s](const UiCommand&) { return s->run(arr::clear(s->project())); });
    const auto value = [](int field, int v) { return field == static_cast<int>(arr::RowField::Bpm) ? v / 10.0 : v; };
    r.addCommand("arranger.edit",
                 [s, value](const UiCommand& c)
                 {
                     if (c.b < 0 || c.b > static_cast<int>(arr::RowField::Bpm))
                         return false;
                     return s->run(arr::editField(s->project(), c.a, static_cast<arr::RowField>(c.b), value(c.b, c.c)));
                 });
    r.addCommand("arranger.setRackMask", [s](const UiCommand& c)
                 { return s->run(arr::editRackMask(s->project(), c.a, static_cast<std::uint16_t>(c.b & 0xFFFF))); });
    r.addCommand("arranger.append",
                 [s, value](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a > static_cast<int>(arr::RowField::Bpm))
                         return false;
                     const auto [scene, pattern] = s->current();
                     const auto row =
                         arr::withField(arr::rowOf(scene, pattern), static_cast<arr::RowField>(c.a), value(c.a, c.b));
                     return s->run(arr::appendRow(s->project(), row));
                 });
    r.addCommand("arranger.start",
                 [s](const UiCommand& c)
                 {
                     if (s->ctx.engine == nullptr || c.a < 0 || c.a >= arr::rowCount(s->project()))
                         return false;
                     SwitchMsg m;
                     m.op = SwitchOp::ArrangerStart;
                     m.value = static_cast<float>(c.a);
                     return s->ctx.engine->bridge().post(m); // UI-305: the engine cues the row (PLAY starts there)
                 });
    r.addCommand("edit.undo", [s](const UiCommand&) { return s->ctx.bus->undo(); });
    r.addCommand("edit.redo", [s](const UiCommand&) { return s->ctx.bus->redo(); });
}

void registerFrameMixerAndTransport(UiRouter& r, const std::shared_ptr<FrameState>& s)
{
    r.addView(params::RouteId::Mixer,
              [s]() -> const void*
              {
                  const auto* base = s->mixerView();
                  const auto& proj = s->project();
                  auto& mv = s->mixer;
                  mv.sendReturnZero[0] = proj.settings.sendTrackVolume <= 0;
                  mv.sendReturnZero[1] = proj.settings.sendBReturnVolume <= 0;
                  mv.sendChainEmpty[0] = mv.sendADevices == 0;
                  mv.sendChainEmpty[1] = mv.sendBDevices == 0;
                  const int activeScene = s->current().first & (base::kScenes - 1);
                  const auto& scRef = proj.scenes[frameAt(activeScene)];
                  for (int t = 0; t < base::kTracks; ++t)
                  {
                      const auto ti = frameAt(t);
                      mv.trackVolZero[ti] = scRef.tracks[ti].volume <= 0;
                  }
                  for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
                  {
                      const auto ri = frameAt(rIdx);
                      const auto& rb = proj.scenes[ri].bus;
                      mv.rackMuted[ri] = rb.mute;
                      mv.rackVolZero[ri] = rb.volume <= 0;
                  }
                  return static_cast<const void*>(base);
              });
    r.addCommand("mixer.busPage",
                 [s](const UiCommand& c)
                 {
                     s->busPage = std::clamp(c.a, 0, 2);
                     return true;
                 });
    r.addCommand("mixer.toggleLayer",
                 [s](const UiCommand& c)
                 {
                     if (s->ctx.host != nullptr)
                         s->ctx.host->state().mixerLayer = c.a != 0 ? 1 : 0;
                     return true;
                 });
    r.addCommand("mixer.toggleArmMute",
                 [s](const UiCommand&)
                 {
                     bool on = false;
                     if (s->ctx.surface != nullptr)
                         on = s->ctx.surface->router().pads().toggleArmMuteMode();
                     else if (s->ctx.host != nullptr)
                         on = ! s->ctx.host->state().armMuteMode;
                     else
                         return false;
                     if (s->ctx.host != nullptr)
                         s->ctx.host->state().armMuteMode = on;
                     return true;
                 });
    r.addCommand("mixer.armRackMute",
                 [s](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kRacks)
                         return false;
                     if (s->ctx.surface != nullptr)
                     {
                         s->ctx.surface->performer().toggleArmRackMute(c.a);
                         if (s->ctx.host != nullptr)
                             s->ctx.host->state().armedRackMuteMask = s->ctx.surface->performer().armedRackMuteMask();
                         return true;
                     }
                     if (s->ctx.host != nullptr)
                     {
                         auto& st = s->ctx.host->state();
                         st.armedRackMuteMask =
                             static_cast<std::uint16_t>(st.armedRackMuteMask ^ (std::uint16_t{1} << c.a));
                         if (s->ctx.engine != nullptr)
                             s->ctx.engine->bridge().setArmedMutes(st.armedRackMuteMask, st.armedTrackMuteMask);
                         return true;
                     }
                     return false;
                 });
    r.addCommand("mixer.armTrackMute",
                 [s](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= base::kTracks)
                         return false;
                     const int focusedRack = s->current().first & (base::kRacks - 1);
                     if (s->ctx.surface != nullptr)
                     {
                         s->ctx.surface->performer().toggleArmTrackMute(focusedRack, c.a);
                         if (s->ctx.host != nullptr)
                             s->ctx.host->state().armedTrackMuteMask[frameAt(focusedRack)] =
                                 s->ctx.surface->performer().armedTrackMuteMask(focusedRack);
                         return true;
                     }
                     if (s->ctx.host != nullptr)
                     {
                         auto& st = s->ctx.host->state();
                         auto& mask = st.armedTrackMuteMask[frameAt(focusedRack)];
                         mask = static_cast<std::uint16_t>(mask ^ (std::uint16_t{1} << c.a));
                         if (s->ctx.engine != nullptr)
                             s->ctx.engine->bridge().setArmedMutes(st.armedRackMuteMask, st.armedTrackMuteMask);
                         return true;
                     }
                     return false;
                 });
    r.addCommand("mixer.clearMuteSolo",
                 [s](const UiCommand&)
                 {
                     bool hadArmed = false;
                     if (s->ctx.surface != nullptr)
                     {
                         auto& perf = s->ctx.surface->performer();
                         hadArmed = perf.armedRackMuteMask() != 0u;
                         for (int rIdx = 0; rIdx < base::kRacks && ! hadArmed; ++rIdx)
                             hadArmed = perf.armedTrackMuteMask(rIdx) != 0u;
                         perf.clearArmedMutes();
                         if (s->ctx.host != nullptr)
                         {
                             s->ctx.host->state().armedRackMuteMask = 0;
                             s->ctx.host->state().armedTrackMuteMask.fill(0);
                         }
                     }
                     else if (s->ctx.host != nullptr)
                     {
                         auto& st = s->ctx.host->state();
                         hadArmed = st.armedRackMuteMask != 0u;
                         for (const auto m : st.armedTrackMuteMask)
                             if (m != 0u)
                                 hadArmed = true;
                         if (hadArmed)
                         {
                             st.armedRackMuteMask = 0;
                             st.armedTrackMuteMask.fill(0);
                             if (s->ctx.engine != nullptr)
                                 s->ctx.engine->bridge().setArmedMutes(st.armedRackMuteMask, st.armedTrackMuteMask);
                         }
                     }
                     const auto& p = s->project();
                     auto group = std::make_unique<edit::CommandGroup>("CLEAR MUTE/SOLO");
                     for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
                     {
                         for (int t = 0; t < base::kTracks; ++t)
                         {
                             const auto& tr = p.scenes[frameAt(rIdx)].tracks[frameAt(t)];
                             const auto scope = base::Scope::ofTrack(base::SceneIndex{rIdx}, base::TrackIndex{t});
                             if (tr.mute)
                                 group->add(std::make_unique<edit::SetParam>(params::ParamId::TrackMute, scope, 0.0,
                                                                             edit::Coalesce::No));
                             if (tr.solo)
                                 group->add(std::make_unique<edit::SetParam>(params::ParamId::TrackSolo, scope, 0.0,
                                                                             edit::Coalesce::No));
                         }
                     }
                     for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
                     {
                         const auto& rb = p.scenes[frameAt(rIdx)].bus;
                         if (rb.mute || rb.solo)
                         {
                             model::RackBus next = rb;
                             next.mute = false;
                             next.solo = false;
                             group->add(std::make_unique<edit::SetRackBus>(rIdx, next, edit::Coalesce::No));
                         }
                     }
                     if (group->empty())
                     {
                         if (! hadArmed)
                             return false;
                         if (s->ctx.host != nullptr)
                             s->ctx.host->showToast("MUTE / SOLO CLEARED");
                         return true;
                     }
                     if (! s->run(std::move(group)))
                         return false;
                     if (s->ctx.host != nullptr)
                         s->ctx.host->showToast("MUTE / SOLO CLEARED");
                     return true;
                 });
    const auto updateRack = [s](int rack0, auto&& fn, edit::Coalesce col)
    {
        const int rack = rack0 & (base::kRacks - 1);
        model::RackBus next = s->project().scenes[frameAt(rack)].bus;
        fn(next);
        return s->run(std::make_unique<edit::SetRackBus>(rack, next, col));
    };
    r.addCommand("rack.toggleMute", [updateRack](const UiCommand& c)
                 { return updateRack(c.a, [](model::RackBus& rb) { rb.mute = ! rb.mute; }, edit::Coalesce::No); });
    r.addCommand("rack.toggleSolo", [updateRack](const UiCommand& c)
                 { return updateRack(c.a, [](model::RackBus& rb) { rb.solo = ! rb.solo; }, edit::Coalesce::No); });
    r.addCommand("rack.muteOthers",
                 [s](const UiCommand& c)
                 {
                     const auto& p = s->project();
                     const int me = c.a & (base::kRacks - 1);
                     bool othersMuted = true;
                     for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
                         if (rIdx != me && ! p.scenes[frameAt(rIdx)].bus.mute)
                             othersMuted = false;
                     const bool unmuteAll = othersMuted && ! p.scenes[frameAt(me)].bus.mute;
                     auto group = std::make_unique<edit::CommandGroup>("RACK MUTE");
                     for (int rIdx = 0; rIdx < base::kRacks; ++rIdx)
                     {
                         const bool want = unmuteAll ? false : (rIdx != me);
                         model::RackBus next = p.scenes[frameAt(rIdx)].bus;
                         if (next.mute != want)
                         {
                             next.mute = want;
                             group->add(std::make_unique<edit::SetRackBus>(rIdx, next, edit::Coalesce::No));
                         }
                     }
                     return ! group->empty() && s->run(std::move(group));
                 });
    r.addCommand("rack.setVolume",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [v = c.b](model::RackBus& rb) { rb.volume = std::clamp(v, 0, 127); },
                         edit::Coalesce::Yes);
                 });
    r.addCommand("rack.setPan",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [v = c.b](model::RackBus& rb) { rb.pan = std::clamp(v, -64, 64); }, edit::Coalesce::Yes);
                 });
    r.addCommand("rack.setSendA",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [v = c.b](model::RackBus& rb) { rb.sendA = std::clamp(v, 0, 127); }, edit::Coalesce::Yes);
                 });
    r.addCommand("rack.setSendB",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [v = c.b](model::RackBus& rb) { rb.sendB = std::clamp(v, 0, 127); }, edit::Coalesce::Yes);
                 });
    r.addCommand("rack.setSendAPreFader",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [on = c.b != 0](model::RackBus& rb) { rb.sendAPreFader = on; }, edit::Coalesce::No);
                 });
    r.addCommand("rack.setSendBPreFader",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [on = c.b != 0](model::RackBus& rb) { rb.sendBPreFader = on; }, edit::Coalesce::No);
                 });
    r.addCommand("rack.toggleSendAPreFader",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [](model::RackBus& rb) { rb.sendAPreFader = ! rb.sendAPreFader; }, edit::Coalesce::No);
                 });
    r.addCommand("rack.toggleSendBPreFader",
                 [updateRack](const UiCommand& c) {
                     return updateRack(
                         c.a, [](model::RackBus& rb) { rb.sendBPreFader = ! rb.sendBPreFader; }, edit::Coalesce::No);
                 });
    r.addCommand("afs.moveOwner",
                 [s](const UiCommand& c)
                 {
                     auto a = domain::frame::afsOf(s->project(), s->current().first);
                     const auto cfg = engine::scene::afsConfigOf(a);
                     const int kind = std::clamp(c.a, 0, 2);
                     const int rack = std::clamp(c.b, 0, base::kRacks - 1);
                     const int track1 = std::clamp(c.c, 0, base::kTracks);
                     a.enabled = true;
                     a.targetKind = static_cast<model::AfsTargetKind>(kind);
                     if (kind == 0)
                     {
                         a.targetRack = 0;
                         a.sendTrack = -1;
                         a.routeMode = model::AfsRouteMode::Master;
                     }
                     else if (kind == 1)
                     {
                         a.targetRack = rack;
                         a.sendTrack = -1;
                         a.routeMode = cfg.postFx ? model::AfsRouteMode::Post : model::AfsRouteMode::Pre;
                         a.sendMode = cfg.postFx ? 1 : 0;
                     }
                     else
                     {
                         a.targetRack = rack;
                         a.sendTrack = std::max(0, track1 - 1);
                         a.routeMode = cfg.postFx ? model::AfsRouteMode::Post : model::AfsRouteMode::Pre;
                         a.sendMode = cfg.postFx ? 1 : 0;
                     }
                     auto cmd = domain::frame::setAfs(s->project(), s->current().first, a);
                     return cmd == nullptr || s->run(std::move(cmd));
                 });
    r.addCommand("scene.launchQuantize",
                 [s](const UiCommand& c)
                 {
                     const int q = std::clamp(c.a, 0, 4);
                     if (s->ctx.host != nullptr)
                         s->ctx.host->state().sceneLaunchQuantize = q;
                     return s->run(std::make_unique<edit::SetParam>(params::ParamId::ProjectPatternQuantize,
                                                                    base::Scope::project(), static_cast<double>(q),
                                                                    edit::Coalesce::No));
                 });
    r.addValues("afs.", &s->afs);
    r.addValues("rack.", &s->rackValues);
    r.addFrame([s](double) { s->afs.frame(); });

    r.addView(params::RouteId::BpmQuantize, [s] { return static_cast<const void*>(s->bpmView()); });
    r.addCommand("seq.recordQuantize",
                 [s](const UiCommand& c)
                 {
                     if (c.a < 0 || c.a >= domain::frame::kRecordQuantizeCount)
                         return false;
                     s->rememberedQuantize = c.a;
                     const auto unit = domain::frame::recordQuantizeUnit(c.a);
                     if (s->project().settings.padQuantize != unit)
                         s->ctx.bus->execute(std::make_unique<edit::SetParam>(
                             params::ParamId::ProjectPadQuantize, base::Scope::project(), static_cast<double>(unit)));
                     return true;
                 });
    r.addCommand("transport.metronome",
                 [s](const UiCommand& c)
                 {
                     s->bpm.metronome = c.a != 0;
                     if (s->ctx.engine != nullptr)
                         s->ctx.engine->bridge().control(engine::bridge::ControlId::Metronome, 0.0f, s->bpm.metronome);
                     return true;
                 });
    r.addCommand("sync.beatOne", [s](const UiCommand&) { // AUDIO IN sync: the beat heard now is beat 1
        if (s->ctx.midi == nullptr || ! s->ctx.midi->audioSync().running())
            return false;
        s->ctx.midi->audioSync().markDownbeat();
        return true;
    });
    r.addCommand("transport.nudge",
                 [s](const UiCommand& c)
                 {
                     if (s->ctx.engine == nullptr)
                         return false;
                     return s->ctx.engine->bridge().control(engine::bridge::ControlId::Nudge,
                                                            static_cast<float>(std::clamp(c.a, -1, 1)));
                 });
    r.addCommand("transport.nudgeReset",
                 [s](const UiCommand&)
                 {
                     if (s->ctx.engine == nullptr)
                         return false;
                     return s->ctx.engine->bridge().control(engine::bridge::ControlId::MidiNudgeReset, 0.0f);
                 });
    r.addCommand("midi.noteOn",
                 [s](const UiCommand& c)
                 {
                     if (s->ctx.engine == nullptr || c.a < 0 || c.a >= base::kTracks || c.b < 0 || c.b > 127)
                         return false;
                     const int vel = std::clamp(c.c > 0 ? c.c : 100, 1, 127);
                     engine::notes::LiveNote n{};
                     n.pad = -1;
                     n.rack = -1;
                     n.track = static_cast<std::uint8_t>(c.a);
                     n.key = static_cast<std::uint8_t>(c.b);
                     n.velocity = static_cast<std::uint8_t>(vel);
                     n.kind = engine::notes::NoteKind::On;
                     return s->ctx.engine->bridge().postNote(n);
                 });
    r.addCommand("midi.noteOff",
                 [s](const UiCommand& c)
                 {
                     if (s->ctx.engine == nullptr || c.a < 0 || c.a >= base::kTracks || c.b < 0 || c.b > 127)
                         return false;
                     engine::notes::LiveNote n{};
                     n.pad = -1;
                     n.rack = -1;
                     n.track = static_cast<std::uint8_t>(c.a);
                     n.key = static_cast<std::uint8_t>(c.b);
                     n.velocity = 0;
                     n.kind = engine::notes::NoteKind::Off;
                     return s->ctx.engine->bridge().postNote(n);
                 });
}
} // namespace app
