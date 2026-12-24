#include "engine/scene/SceneImage.h"

#include "engine/fx/FxModel.h"
#include "engine/notes/TrackSettings.h"
#include "model/Project.h"
#include "params/Params.h"

#include <algorithm>
#include <cmath>

namespace engine::scene
{
namespace
{
template <class T> T clampTo(double v, int lo, int hi) noexcept
{
    if (! std::isfinite(v))
        return static_cast<T>(lo);
    const long r = std::lround(v);
    return static_cast<T>(std::clamp<long>(r, lo, hi));
}

constexpr int kEnvAttackMax = 127, kEnvTimeMax = 128; // hold / release 128 = INFINITY (model/EnvTime.h)
constexpr int kKnobMax = 127;
} // namespace

TrackImage trackImageOf(const model::Track& t) noexcept
{
    TrackImage im;
    im.type = t.type;
    im.triggerMode = t.triggerMode;
    im.chokeGroup = clampTo<std::uint8_t>(t.chokeGroup, 0, notes::kChokeGroups);
    im.input = clampTo<std::uint8_t>(t.inputSource, 0, model::input::kCodeMax);
    im.scaleType = clampTo<std::uint8_t>(t.padScale.type, 0, UINT8_MAX);
    im.keyShift = clampTo<std::int8_t>(t.padScale.keyShift, INT8_MIN, INT8_MAX);
    im.scaleArea = clampTo<std::int8_t>(t.padScale.windowOffset, INT8_MIN, INT8_MAX);
    im.midiScaleType = clampTo<std::uint8_t>(t.midiScale.type, 0, UINT8_MAX);
    im.midiScaleArea = clampTo<std::int8_t>(t.midiScale.position, INT8_MIN, INT8_MAX);
    im.midiScaleRoot = clampTo<std::uint8_t>(t.midiScale.rootNote, 0, kKnobMax);
    im.transpose = clampTo<std::int8_t>(t.seq.transpose, -24, 24); // lint-ok: ±2 octaves (A p.50)
    im.midiNote = clampTo<std::uint8_t>(t.midi.notes[0], 0, kKnobMax);
    im.outAssign = static_cast<std::uint8_t>(t.output);
    im.thruBypass = t.thruBypass;

    auto& p = im.playback;
    p.region.start = std::max<std::int64_t>(0, t.playback.start);
    p.region.loopStart = std::max<std::int64_t>(0, t.playback.loopStart);
    p.region.length = t.playback.length > 0 ? t.playback.length : model::playback::kWholeSample;
    p.region.loop = t.playback.loop;
    p.region.reverse = t.playback.reverse;
    p.pitchCents = static_cast<float>(t.playback.pitchCents);
    p.bypass = t.playback.bypass;
    p.stretch = t.playback.stretch;

    auto& e = im.env;
    e.attack = clampTo<std::uint8_t>(t.ampEnv.attack * kEnvAttackMax, 0, kEnvAttackMax);
    e.hold = clampTo<std::uint8_t>(t.ampEnv.hold * kEnvTimeMax, 0, kEnvTimeMax);
    e.release = clampTo<std::uint8_t>(t.ampEnv.release * kEnvTimeMax, 0, kEnvTimeMax);
    e.decay = clampTo<std::uint8_t>(t.ampEnv.decay * kEnvAttackMax, 0, kEnvAttackMax);
    e.sustain = clampTo<std::uint8_t>(t.ampEnv.sustain * kEnvAttackMax, 0, kEnvAttackMax);
    e.velocity = clampTo<std::uint8_t>(t.ampEnv.volume, 0, kKnobMax);
    e.velocitySensitive = t.ampEnv.velocitySensitive;
    e.retrigger = t.ampEnv.retrigger;
    e.sync = t.ampEnv.sync;
    e.bypass = t.ampEnv.bypass;
    e.attackCurve = t.ampEnv.attackCurve;
    e.releaseCurve = t.ampEnv.releaseCurve;

    auto& s = im.strip;
    s.volume = clampTo<std::uint8_t>(t.volume, 0, kKnobMax);
    s.pan = clampTo<std::int8_t>(t.pan, -64, 64); // lint-ok: the pan range
    s.mute = t.mute;
    s.solo = t.solo;
    s.send = clampTo<std::uint8_t>(t.send.amount, 0, kKnobMax);
    s.sendB = clampTo<std::uint8_t>(t.send.amountB, 0, kKnobMax);
    s.sendChannel = clampTo<std::uint8_t>(t.send.channel, 0, 1);
    s.stopSteps = t.muteMode == model::MuteMode::Steps;
    s.preFader = t.send.preFader;
    s.preFaderB = t.send.preFaderB;

    im.lfo = mod::LfoParams::fromModel(t.lfo);

    im.retrig.count = clampTo<std::uint8_t>(t.seq.retriggerCount, 1, seq::kMaxRetrigCount);
    im.retrig.speedIndex = clampTo<std::uint8_t>(t.seq.retriggerSpeed, 0, seq::kRetrigSpeeds - 1);
    im.gateSteps = notes::isNoteTrack(t.type) ? static_cast<float>(t.midi.length) : 0.0f;
    im.midi = midi_rt::txTrackOf(t.midi);
    im.offset24 = clampTo<std::int16_t>(t.seq.offset, -24, 24); // lint-ok: ±1 step in 1/24 (SEQ-005)
    return im;
}

std::unique_ptr<SceneImage> buildSceneImage(const model::Project& project, int scene, const fxbank::FxSlotBank& fx,
                                            std::uint32_t quirkMask) // rt-ok: message thread / worker
{
    auto im = std::make_unique<SceneImage>(); // rt-ok: message thread / worker
    const int s = scene & (base::kScenes - 1);
    const auto& sc = project.scenes[static_cast<std::size_t>(s)];
    im->scene = static_cast<std::uint8_t>(s);
    im->bpm = 0.0f; // Scene::bpm is deprecated metadata; audio transport uses global project BPM
    for (int t = 0; t < base::kTracks; ++t)
        im->tracks[static_cast<std::size_t>(t)] = trackImageOf(sc.tracks[static_cast<std::size_t>(t)]);
    for (int p = 0; p < base::kPatterns; ++p)
    {
        const auto& pat = sc.patterns[static_cast<std::size_t>(p)];
        im->patternLength[static_cast<std::size_t>(p)] = clampTo<std::uint8_t>(pat.length, 1, base::kStepsPerPattern);
        std::uint16_t mute = 0, solo = 0;
        for (int t = 0; t < base::kTracks; ++t)
        {
            mute = static_cast<std::uint16_t>(mute | (pat.trackMutes[static_cast<std::size_t>(t)] ? 1u << t : 0u));
            solo = static_cast<std::uint16_t>(solo | (pat.trackSolos[static_cast<std::size_t>(t)] ? 1u << t : 0u));
        }
        im->patternMute[static_cast<std::size_t>(p)] = mute;
        im->patternSolo[static_cast<std::size_t>(p)] = solo;
    }
    im->assignMode = project.routing.assignMode;
    im->headphoneCue = clampTo<std::uint8_t>(project.routing.headphoneSource, 0, UINT8_MAX);
    im->sendBReturnVolume = clampTo<std::uint8_t>(project.settings.sendBReturnVolume, 0, kKnobMax);
    im->sendAOutput = static_cast<std::uint8_t>(project.settings.sendAOutput);
    im->sendBOutput = static_cast<std::uint8_t>(project.settings.sendBOutput);
    im->afs = afsConfigOf(project.settings.afs);
    im->fx = fxbank::sceneState(project, s, fx, quirkMask);
    for (int r = 0; r < base::kRacks; ++r)
    {
        const auto& src = project.scenes[static_cast<std::size_t>(r)].bus;
        auto& dst = im->rackBuses[static_cast<std::size_t>(r)];
        dst.volume = clampTo<std::uint8_t>(src.volume, 0, kKnobMax);
        dst.send = clampTo<std::uint8_t>(src.sendA, 0, kKnobMax);
        dst.sendB = clampTo<std::uint8_t>(src.sendB, 0, kKnobMax);
        dst.pan = clampTo<std::int8_t>(src.pan, -64, 64); // lint-ok: the pan range
        dst.mute = src.mute;
        dst.solo = src.solo;
        dst.outAssign = static_cast<std::uint8_t>(src.output);
        dst.sendAPreFader = src.sendAPreFader;
        dst.sendBPreFader = src.sendBPreFader;
    }
    im->scenePattern = clampTo<std::uint8_t>(sc.scenePattern, 0, base::kPatterns - 1);
    for (int t = 0; t < base::kTracks; ++t)
        im->trackPatterns[static_cast<std::size_t>(t)] =
            clampTo<std::uint8_t>(sc.trackPatterns[static_cast<std::size_t>(t)], 0, base::kPatterns - 1);
    return im;
}
afs::AfsConfig afsConfigOf(const model::AfsSettings& a) noexcept
{
    afs::AfsConfig c;
    c.active = a.enabled;
    const bool master =
        a.targetKind == model::AfsTargetKind::Master || a.routeMode == model::AfsRouteMode::Master ||
        (a.targetKind == model::AfsTargetKind::Track && (a.sendTrack < 0 || a.sendTrack >= base::kTracks));
    c.targetKind = master ? model::AfsTargetKind::Master : a.targetKind;
    c.targetRack = static_cast<std::int8_t>(master ? 0 : std::clamp(a.targetRack, 0, base::kRacks - 1));
    c.track = static_cast<std::int8_t>(master || a.targetKind == model::AfsTargetKind::Rack ? -1 : a.sendTrack);
    c.postFx = ! master && (a.routeMode == model::AfsRouteMode::Post ||
                            (a.routeMode != model::AfsRouteMode::Pre && a.sendMode == 1));
    return c;
}
} // namespace engine::scene
