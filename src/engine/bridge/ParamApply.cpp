#include "engine/bridge/ParamApply.h"

#include "engine/Engine.h"
#include "engine/bridge/EngineMsg.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace engine::bridge
{
namespace
{
using params::ParamId;

int roundi(float v) noexcept
{
    if (! std::isfinite(v))
        return 0;
    const double d = std::clamp(static_cast<double>(v), static_cast<double>(std::numeric_limits<int>::min()),
                                static_cast<double>(std::numeric_limits<int>::max()));
    return static_cast<int>(std::lround(d));
}
template <class T> T clampTo(float v, int lo, int hi) noexcept
{
    if (! std::isfinite(v))
        return static_cast<T>(0 < lo ? lo : (0 > hi ? hi : 0));
    const double d = static_cast<double>(v);
    if (d <= static_cast<double>(lo))
        return static_cast<T>(lo);
    if (d >= static_cast<double>(hi))
        return static_cast<T>(hi);
    const int i = static_cast<int>(d >= 0.0 ? d + 0.5 : d - 0.5);
    return static_cast<T>(i < lo ? lo : (i > hi ? hi : i));
}
bool on(float v) noexcept
{
    return v >= 0.5f;
}

struct Where
{
    int scene = 0, track = 0;
    bool ok = false;
};
Where trackOf(base::Scope s) noexcept
{
    if (! s.isTrack())
        return {};
    return {s.scene.value() & (kScenes - 1), s.track.value() & (kTracks - 1), true};
}
Where sceneOf(base::Scope s) noexcept
{
    if (! s.scene.valid())
        return {};
    return {s.scene.value() & (kScenes - 1), 0, true};
}

// A strip field of (scene, track): the mixer's per-scene table (it applies the current scene's itself).
bool strip(Engine& e, Where w, ParamId id, float v) noexcept
{
    auto p = e.mixer().strip(w.scene, w.track);
    switch (id)
    {
    case ParamId::TrackVolume:
        p.volume = clampTo<std::uint8_t>(v, 0, 127);
        break; // lint-ok: the knob range
    case ParamId::TrackPan:
        p.pan = clampTo<std::int8_t>(v, -64, 64);
        break; // lint-ok: the pan range
    case ParamId::TrackMute:
        p.mute = on(v);
        break;
    case ParamId::TrackSolo:
        p.solo = on(v);
        break;
    case ParamId::TrackMuteMode:
        p.stopSteps = roundi(v) == static_cast<int>(model::MuteMode::Steps);
        break;
    case ParamId::SendAmount:
        p.send = clampTo<std::uint8_t>(v, 0, 127);
        break; // lint-ok: the knob range
    case ParamId::SendAmountB:
        p.sendB = clampTo<std::uint8_t>(v, 0, 127);
        break; // lint-ok: the knob range
    case ParamId::SendChannel:
        p.sendChannel = clampTo<std::uint8_t>(v, 0, 1);
        break;
    case ParamId::TrackSendAPreFader:
        p.preFader = on(v);
        break;
    case ParamId::TrackSendBPreFader:
        p.preFaderB = on(v);
        break;
    default:
        return false;
    }
    e.mixer().setStrip(w.scene, w.track, p, 0);
    return true;
}

bool lfo(Engine& e, Where w, ParamId id, float v) noexcept
{
    auto p = e.lfos().params(w.scene, w.track);
    switch (id)
    {
    case ParamId::LfoSpeed:
        p.speed = std::isfinite(v) ? (v < 0.0f ? 0.0f : (v > model::lfo::kKnobMax ? model::lfo::kKnobMax : v)) : 0.0f;
        break;
    case ParamId::LfoDepth:
        p.depth = clampTo<std::uint8_t>(v, 0, 127);
        break; // lint-ok: the knob range
    case ParamId::LfoPhase:
        p.phase = clampTo<std::uint8_t>(v, 0, 127);
        break; // lint-ok: the knob range
    case ParamId::LfoRandomSeeds:
        p.randomStart = clampTo<std::uint8_t>(v, 0, 127);
        break; // lint-ok: the knob
    case ParamId::LfoShape:
        p.shape = static_cast<mod::LfoShape>(clampTo<int>(v, 0, mod::kLfoShapes - 1));
        break;
    case ParamId::LfoTriggerMode:
        p.mode = static_cast<model::LfoTriggerMode>(clampTo<int>(v, 0, 2));
        break;
    case ParamId::LfoTriggerOn:
        p.triggerOn = static_cast<model::LfoTriggerOn>(clampTo<int>(v, 0, 2));
        break;
    case ParamId::LfoSync:
        p.sync = on(v);
        break;
    case ParamId::LfoSyncTable:
        p.syncTable = static_cast<model::lfo::SyncTable>(clampTo<int>(v, 0, 1));
        break;
    case ParamId::LfoBypass:
        p.bypass = on(v);
        break;
    default:
        return false;
    }
    e.lfos().setParams(w.scene, w.track, p);
    return true;
}

bool output(Engine& e, mix::RoutingParam p, base::Scope scope, float v) noexcept
{
    return e.outputs().set(p, scope, v);
}
} // namespace

bool applyParam(Engine& e, ParamId id, base::Scope scope, float v) noexcept
{
    const Where t = trackOf(scope);

    switch (id)
    {
    // ---- mixer strip (TrackVolume fast-path avoids copying StripParams & recomputing untouched pan/send lanes)
    case ParamId::TrackVolume:
        if (! t.ok)
            return false;
        e.mixer().setTrackVolume(t.scene, t.track, clampTo<std::uint8_t>(v, 0, 127), 0); // lint-ok: the knob range
        return true;
    case ParamId::TrackPan:
    case ParamId::TrackMute:
    case ParamId::TrackSolo:
    case ParamId::TrackMuteMode:
    case ParamId::SendAmount:
    case ParamId::SendAmountB:
    case ParamId::SendChannel:
    case ParamId::TrackSendAPreFader:
    case ParamId::TrackSendBPreFader:
        return t.ok && strip(e, t, id, v);

    // ---- LFO
    case ParamId::LfoSpeed:
    case ParamId::LfoDepth:
    case ParamId::LfoPhase:
    case ParamId::LfoRandomSeeds:
    case ParamId::LfoShape:
    case ParamId::LfoTriggerMode:
    case ParamId::LfoTriggerOn:
    case ParamId::LfoSync:
    case ParamId::LfoSyncTable:
    case ParamId::LfoBypass:
        return t.ok && lfo(e, t, id, v);

    // ---- sequencer and ratchets
    case ParamId::SeqOffset:
        if (! t.ok)
            return false;
        e.sequencer().setTrackOffset(t.scene, t.track, roundi(v));
        return true;
    case ParamId::SeqRetriggerCount:
    case ParamId::SeqRetriggerSpeed:
    {
        if (! t.ok)
            return false;
        const auto r = e.perf().trackRetrig(t.scene, t.track);
        const bool count = id == ParamId::SeqRetriggerCount;
        e.perf().setRetrig(t.scene, t.track, count ? roundi(v) : r.count, count ? r.speedIndex : roundi(v));
        return true;
    }
    case ParamId::MidiLength:
        // The gate of note tracks (steps); sample tracks have none (their Off is the envelope's).
        if (! t.ok)
            return false;
        e.sequencer().setGateSteps(t.scene, t.track,
                                   notes::isNoteTrack(e.router().settings(t.scene, t.track).type) ? v : 0.0f);
        e.midi().setTrackParam(t.scene, t.track, id, v);
        return true;

    // ---- outputs
    case ParamId::TrackOutput:
        if (! t.ok)
            return false;
        e.mixer().setTrackOutput(t.scene, t.track, clampTo<std::uint8_t>(v, 0, mix::kOutAssigns - 1));
        return output(e, mix::RoutingParam::OutAssign, scope, v);
    case ParamId::TrackThruBypass:
        return t.ok && output(e, mix::RoutingParam::ThruBypass, scope, v);
    case ParamId::RoutingAssign:
        if (scope.scene.valid())
            return output(e, mix::RoutingParam::AssignMode, base::Scope::ofScene(scope.scene), v);
        for (int s = 0; s < kScenes; ++s)
            output(e, mix::RoutingParam::AssignMode, base::Scope::ofScene(base::SceneIndex{s}), v);
        return true;
    case ParamId::RoutingHeadphone:
        if (scope.scene.valid())
            return output(e, mix::RoutingParam::HeadphoneCue, base::Scope::ofScene(scope.scene), v);
        for (int s = 0; s < kScenes; ++s)
            output(e, mix::RoutingParam::HeadphoneCue, base::Scope::ofScene(base::SceneIndex{s}), v);
        return true;
    case ParamId::RoutingFxMode:
    {
        if (scope.scene.valid())
        {
            e.setFxMode(scope.scene.value() & (kScenes - 1), roundi(v));
            return true;
        }
        for (int s = 0; s < kScenes; ++s)
            e.setFxMode(s, roundi(v));
        return true;
    }

    // ---- scene / rack
    case ParamId::SceneBpm:
    {
        const Where s = sceneOf(scope);
        if (! s.ok)
            return false;
        e.switcher().setSceneBpm(s.scene, std::isfinite(v) && v > 0.0f ? v : 0.0f);
        return true;
    }
    case ParamId::RackVolume:
    case ParamId::RackPan:
    case ParamId::RackSendA:
    case ParamId::RackSendB:
    case ParamId::RackSendAPreFader:
    case ParamId::RackSendBPreFader:
    {
        const Where s = sceneOf(scope);
        if (! s.ok)
            return false;
        auto rp = e.mixer().rackBus(s.scene);
        switch (id)
        {
        case ParamId::RackVolume:
            rp.volume = clampTo<std::uint8_t>(v, 0, 127);
            break; // lint-ok: the knob range
        case ParamId::RackPan:
            rp.pan = clampTo<std::int8_t>(v, -64, 64);
            break; // lint-ok: the pan range
        case ParamId::RackSendA:
            rp.send = clampTo<std::uint8_t>(v, 0, 127);
            break; // lint-ok: the knob range
        case ParamId::RackSendB:
            rp.sendB = clampTo<std::uint8_t>(v, 0, 127);
            break; // lint-ok: the knob range
        case ParamId::RackSendAPreFader:
            rp.sendAPreFader = on(v);
            break;
        case ParamId::RackSendBPreFader:
            rp.sendBPreFader = on(v);
            break;
        default:
            return false;
        }
        e.mixer().setRackBus(s.scene, s.scene, rp, 0);
        return true;
    }

    // ---- project
    case ParamId::ProjectMasterVolume:
        e.mixer().setGlobal(mix::GlobalParam::MasterVolume, v);
        return true;
    case ParamId::ProjectSendVolume:
        e.mixer().setGlobal(mix::GlobalParam::SendReturnVolume, v);
        return true;
    case ParamId::ProjectSendBVolume:
        e.mixer().setGlobal(mix::GlobalParam::SendBReturnVolume, v);
        return true;
    case ParamId::ProjectSendAOutput:
        e.mixer().setSendOutput(0, clampTo<std::uint8_t>(v, 0, 4));
        return true;
    case ParamId::ProjectSendBOutput:
        e.mixer().setSendOutput(1, clampTo<std::uint8_t>(v, 0, 4));
        return true;
    case ParamId::ProjectHeadphoneVolume:
        e.mixer().setGlobal(mix::GlobalParam::HeadphoneVolume, v);
        e.outputs().setHeadphoneVolume(v);
        return true;
    case ParamId::ProjectMonitorVolume:
        return output(e, mix::RoutingParam::MonitorLevel, base::Scope::project(), v);
    case ParamId::ProjectSoftLimiter:
        e.mixer().setGlobal(mix::GlobalParam::SoftLimiter, on(v) ? 1.0f : 0.0f);
        e.sampling().setLimiter(on(v));
        return true;
    case ParamId::ProjectSwing:
        e.sequencer().setSwing(roundi(v));
        return true;
    case ParamId::ProjectTempo:
        if (! std::isfinite(v) || ! (v > 0.0f))
            return false;
        e.transport().setTempo(static_cast<double>(v));
        return true;
    case ParamId::ProjectPatternQuantize:
        e.switcher().setUnit(static_cast<seq::SwitchUnit>(clampTo<int>(v, 0, 4)));
        return true;
    case ParamId::ProjectPadQuantize: // the record QUANTIZE of live hits (SEQ-042)
        e.sequencer().setRecordQuantize(static_cast<model::QuantizeUnit>(clampTo<int>(v, 0, 4)));
        return true;
    case ParamId::ProjectPadStartsSequence:
        e.sequencer().setPadStartsSequence(on(v));
        return true;
    case ParamId::ProjectPlayArrangement:
        e.arranger().setSongMode(on(v));
        return true;
    case ParamId::RibbonPitchBottom:
        e.setRibbonPitch(false, roundi(v));
        return true;
    case ParamId::RibbonPitchTop:
        e.setRibbonPitch(true, roundi(v));
        return true;

    // ---- router track settings, sample playback, amp envelope, or MIDI track transmit values (all disjoint from
    // above)
    default:
        if (const auto f = notes::trackFieldOf(id); f != notes::TrackField::Count)
        {
            if (! t.ok)
                return false;
            e.router().setTrackParam(t.scene, t.track, f, v);
            if (f == notes::TrackField::ChokeGroup)
                e.sources().setChokeGroup(t.scene, t.track, roundi(v));
            else if (f == notes::TrackField::Type)
                e.sources().setRackType(t.scene, t.track, e.router().settings(t.scene, t.track).type);
            else if (f == notes::TrackField::Input)
                e.sources().setRackInput(t.scene, t.track, e.router().settings(t.scene, t.track).input);
            e.midi().setTrackParam(t.scene, t.track, id, v); // NOTE 1 is also what the MIDI stage sends
            return true;
        }
        if (const auto f = voice::playbackFieldOf(id); f != voice::PlaybackField::Count)
        {
            if (! t.ok)
                return false;
            e.setPlaybackField(t.scene, t.track, f, v);
            return true;
        }
        if (const auto f = mod::ampEnvFieldOf(id); f != mod::AmpEnvField::Count)
        {
            if (! t.ok)
                return false;
            auto p = e.envelope(t.scene, t.track);
            if (mod::applyParam(p, f, v))
                e.setEnvelope(t.scene, t.track, p);
            return true;
        }
        return t.ok && e.midi().setTrackParam(t.scene, t.track, id, v);
    }
}

bool applyLfoDestination(Engine& e, base::Scope scope, int dest) noexcept
{
    const Where t = trackOf(scope);
    if (! t.ok)
        return false;
    auto p = e.lfos().params(t.scene, t.track);
    p.destination = dest >= 0 && dest < params::kParamCount ? static_cast<params::ParamId>(dest) : mod::kNoDest;
    if (dest < 0)
    {
        p.targets[0].dest = mod::kNoDest;
        p.targets[0].kind = mod::LfoTargetKind::Catalogue;
        p.targets[0].clapParamId = 0;
    }
    else if (p.targets[0].isActive())
    {
        p.targets[0].dest = p.destination;
        p.targets[0].kind = mod::LfoTargetKind::Catalogue;
        p.targets[0].clapParamId = 0;
    }
    e.lfos().setParams(t.scene, t.track, p);
    return true;
}

bool applyLfoTarget(Engine& e, const LfoDestMsg& msg) noexcept
{
    if ((msg.flags & kLfoDestExplicitSlot) == 0u)
        return applyLfoDestination(e, msg.scope, msg.dest);
    const Where t = trackOf(msg.scope);
    if (! t.ok)
        return false;
    auto p = e.lfos().params(t.scene, t.track);
    const int idx = std::clamp<int>(static_cast<int>(msg.slotIndex), 0, model::kLfoTargets - 1);
    auto& slot = p.targets[static_cast<std::size_t>(idx)];
    const auto kind = msg.kind <= static_cast<std::uint8_t>(mod::LfoTargetKind::ClapTrack)
                          ? static_cast<mod::LfoTargetKind>(msg.kind)
                          : mod::LfoTargetKind::Catalogue;
    slot.kind = kind;
    slot.depth = static_cast<std::int8_t>(std::clamp<int>(msg.depth, -100, 100));
    slot.fxUnit = static_cast<std::uint8_t>(std::clamp<int>(msg.fxUnit, 0, base::kTrackChainMax - 1));
    if (kind == mod::LfoTargetKind::Catalogue)
    {
        slot.dest =
            (msg.dest >= 0 && msg.dest < params::kParamCount) ? static_cast<params::ParamId>(msg.dest) : mod::kNoDest;
        slot.clapParamId = 0;
    }
    else
    {
        slot.dest = mod::kNoDest;
        slot.clapParamId = msg.clapParamId;
    }
    if (idx == 0)
        p.destination = (kind == mod::LfoTargetKind::Catalogue) ? slot.dest : mod::kNoDest;
    e.lfos().setParams(t.scene, t.track, p);
    return true;
}
} // namespace engine::bridge
