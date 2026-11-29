// The lamp model (plan §12.3 LampModel + LampRules; v1 PadController::paintLamps, ScenePatternKeys::lamps and the
// transport lamps): one lamp frame from the surface's state, the transport and the model, once per UI frame. The pads
// follow the ladder of LampRules in the track's LED colour; the step keys show the step entry bar, or the patterns /
// scenes / length of a SCENE / PATTERN mode; the mode keys, PLAY, REC, SCENE and PATTERN show their state.
#include "surface/InputRouter.h"
#include "surface/ShellPort.h"

namespace surface
{
namespace
{
LampPadMode lampMode(domain::PadMode m, bool muteHeld) noexcept
{
    if (muteHeld)
        return LampPadMode::Solo;
    switch (m)
    {
    case domain::PadMode::Play: return LampPadMode::Play;
    case domain::PadMode::Track: return LampPadMode::Track;
    case domain::PadMode::Mute: return LampPadMode::Mute;
    case domain::PadMode::Slice: return LampPadMode::Slice;
    case domain::PadMode::Scale: return LampPadMode::Scale;
    }
    return LampPadMode::Play;
}
} // namespace

void InputRouter::lamps(LampFrame& f, const LampFeed& feed, double nowMs) const
{
    (void) nowMs; // the states carry their own times; resolve() reads the clock
    ModeLamps m;
    m.padMode = lampMode(pads_.mode(), false); // the mode keys show the mode; MUTE held blinks the MUTE key (solo)
    m.muteHeldSinceMs = pads_.muteHeldSinceMs();
    const auto t = perf_.transport();
    m.recArmed = perf_.recArmed();
    m.recWaiting = t == domain::TransportState::PreCount;
    m.playing = t == domain::TransportState::Playing;
    m.paused = t == domain::TransportState::Paused;
    const auto km = steps_.mode();
    m.sceneMode = km == KeyMode::Scene || km == KeyMode::ScenePatterns;
    m.patternMode = km == KeyMode::Pattern || km == KeyMode::Length;
    m.hold = perf_.stripHold();
    m.stripMode = static_cast<StripMode>(perf_.stripMode());
    m.afsActive = feed.afsActive;
    m.over = feed.afsOver;
    modeLamps(m, f);
    stripLamps(perf_.stripLeds(), f);

    const int scene = perf_.currentScene();
    const int selected = shell_.selectedTrack();
    const bool anySolo = perf_.anySolo(scene);
    const bool onSelected = pads_.padsShowSelected();
    const auto mode = lampMode(pads_.mode(), pads_.muteHeld());
    for (int pad = 0; pad < base::kPads; ++pad)
    {
        const int track = onSelected ? selected : pad;
        const auto look = perf_.track(scene, track);
        PadLamp p;
        p.hasContent = look.hasContent;
        p.rgb = ledColour(look.colour);
        p.lastHitMs = onSelected ? pads_.lastPadHitMs(pad) : pads_.lastTrackHitMs(track);
        p.selected = track == selected;
        p.muted = look.muted;
        p.soloed = look.soloed;
        p.anySolo = anySolo;
        if (mode == LampPadMode::Scale)
            p.root = perf_.scaleRoot(scene, selected, pad);
        else if (mode == LampPadMode::Slice)
        {
            const int sl = perf_.sliceForPad(scene, selected, pad);
            p.inSlices = sl >= 0;
            p.rgb = sl >= 0 ? ledColour(perf_.sliceColour(scene, selected, sl)) : 0;
            p.selected = sl >= 0 && sl == pads_.selectedSlice();
        }
        f[hal::pad(pad + 1)] = padLamp(mode, p);
    }
    steps_.lamps(f, feed.playStep, feed.beatPhase, feed.playing, pads_.mode() == domain::PadMode::Slice,
                 pads_.activeSlice());
}
} // namespace surface
