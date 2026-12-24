// The lamp model (plan §12.3 LampModel + LampRules; v1 PadController::paintLamps, ScenePatternKeys::lamps and the
// transport lamps): one lamp frame from the surface's state, the transport and the model, once per UI frame. The pads
// follow the ladder of LampRules in the track's LED colour (a muted pad at MUTE LED BRIGHTNESS, SurfaceOptions) and
// flash as the sequencer plays them (the pad a step sounds on in the pad mode: its track, its SCALE note, its SLICE;
// Performer::stepPad) as they do for a hit; the step keys show the step entry bar, or the patterns / scenes / length of
// a SCENE / PATTERN mode; the mode keys, PLAY, REC, SCENE and PATTERN show their state.
#include "surface/InputRouter.h"
#include "surface/ShellPort.h"

#include <algorithm>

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
    case domain::PadMode::Play:
        return LampPadMode::Play;
    case domain::PadMode::Track:
        return LampPadMode::Track;
    case domain::PadMode::Mute:
        return LampPadMode::Mute;
    case domain::PadMode::Slice:
        return LampPadMode::Slice;
    case domain::PadMode::Scale:
        return LampPadMode::Scale;
    }
    return LampPadMode::Play;
}
} // namespace

void InputRouter::lamps(LampFrame& f, const LampFeed& feed, double nowMs) const
{
    (void)nowMs; // the states carry their own times; resolve() reads the clock
    ModeLamps m;
    const bool padsCaptured = (shell_.captures() & kCapturePads) != 0;
    const bool globalRack = isGlobalRackView(shell_);
    // SSOT-P1-W9A: In Global Rack View, pads address Racks (never SLICE/SCALE), so suppress SLICE/SCALE mode-key LEDs
    // to keep LED state 1:1 with what the pads actually do.
    // B5 G7/G8: While a screen captures the pads (e.g. sampling.edit), suppress misleading SLICE/SCALE/MUTE mode LEDs.
    const bool suppressGlobalSliceScale =
        globalRack && (pads_.mode() == domain::PadMode::Slice || pads_.mode() == domain::PadMode::Scale);
    const bool suppressCapturedModes =
        padsCaptured && (pads_.mode() == domain::PadMode::Slice || pads_.mode() == domain::PadMode::Scale ||
                         pads_.mode() == domain::PadMode::Mute);
    m.padMode = (suppressGlobalSliceScale || suppressCapturedModes) ? LampPadMode::Play : lampMode(pads_.mode(), false);
    m.muteHeldSinceMs = padsCaptured ? -1.0 : pads_.muteHeldSinceMs();
    const auto t = perf_.transport();
    m.recArmed = perf_.recArmed();
    m.recWaiting = t == domain::TransportState::PreCount;
    m.playing = t == domain::TransportState::Playing;
    m.paused = t == domain::TransportState::Paused;
    const auto km = steps_.mode();
    m.sceneMode = sceneHeld_ || shell_.inSceneView();
    m.patternMode = patternHeld_ || km == KeyMode::Pattern || km == KeyMode::Length || km == KeyMode::TrackLength;
    m.hold = perf_.stripHold();
    m.stripMode = static_cast<StripMode>(std::clamp(perf_.stripMode(), 0, static_cast<int>(StripMode::Scratch)));
    m.afsActive = feed.afsActive;
    m.over = feed.afsOver;
    modeLamps(m, f);
    if (padsCaptured)
    {
        f[hal::Control::PadModeSlice] = {};
        f[hal::Control::PadModeScale] = {};
        f[hal::Control::PadModeMute] = {};
    }
    if (pads_.trackHeld())
        f[hal::Control::PadModeTrack] = LampState{LampMode::On, lampcolour::white, 0};
    stripLamps(perf_.stripLeds(), f);

    const int scene = perf_.currentScene();
    const int selected = shell_.selectedTrack();
    bool anyRackSolo = false;
    for (int r = 0; r < base::kPads; ++r)
        anyRackSolo |= perf_.rackBus(r, r).solo;
    const auto rackSilenced = [&](int r) noexcept
    {
        const auto& rb = perf_.rackBus(r, r);
        return rb.mute || (anyRackSolo && ! rb.solo);
    };
    const auto paintScenePads = [&](int focused)
    {
        const int cur = perf_.currentScene();
        const int pend = perf_.pendingScene();
        const std::uint16_t armedRacks = perf_.armedRackMuteMask();
        const int patLen = std::max(1, perf_.patternLength(cur, perf_.currentPattern()));
        const LampMode armedBlink = (feed.playing && feed.playStep >= 0 && feed.playStep > patLen - 4)
                                        ? LampMode::BlinkFast
                                        : LampMode::BlinkSlow;
        for (int s = 0; s < base::kPads; ++s)
        {
            const auto& rb = perf_.rackBus(s, s);
            const std::uint32_t rgb = ledColour(rb.colour >= 0 ? rb.colour : perf_.sceneColour(s));
            if ((armedRacks & (1u << s)) != 0u)
            {
                f[hal::pad(s + 1)] = LampState{armedBlink, rgb, 0};
                continue;
            }
            if (s == pend)
            {
                f[hal::pad(s + 1)] = LampState{LampMode::BlinkSlow, rgb, 0};
                continue;
            }
            if (rb.mute)
            {
                if (options_.mutedPadLevel == 0 || anyRackSolo)
                    f[hal::pad(s + 1)] = LampState{};
                else if (options_.mutedPadLevel <= kFaintLevel)
                    f[hal::pad(s + 1)] = LampState{LampMode::Faint, rgb, 0};
                else
                    f[hal::pad(s + 1)] = LampState{LampMode::Level, rgb, 0, options_.mutedPadLevel};
                continue;
            }
            if (anyRackSolo && ! rb.solo)
            {
                f[hal::pad(s + 1)] = LampState{LampMode::Faint, rgb, 0};
                continue;
            }
            const bool active = (((feed.activeRacksMask | feed.playingRacksMask) >> s) & 1u) != 0;
            const bool hasContent = ! rb.name.empty() || perf_.sceneHasContent(s);
            const bool selectedOrPlaying = s == cur || s == focused || active;
            LampMode lm = selectedOrPlaying ? LampMode::On : (hasContent ? LampMode::Dim : LampMode::Faint);
            const std::uint8_t pulseLow = selectedOrPlaying ? kPulseSelectedLevel : kDimLevel;
            if (rb.solo)
                lm = LampMode::Pulse;
            if (! rackSilenced(s) && ((feed.sceneTriggeredMask >> s) & 1u) != 0)
            {
                f[hal::pad(s + 1)] =
                    LampState{LampMode::Flash, rgb, nowMs, lm == LampMode::Pulse ? pulseLow : std::uint8_t{255}, lm};
            }
            else if (rb.solo)
                f[hal::pad(s + 1)] = LampState{LampMode::Pulse, rgb, 0, pulseLow};
            else
                f[hal::pad(s + 1)] = LampState{lm, rgb, 0};
        }
    };
    const auto paintTrackPads = [&](int targetScene)
    {
        const bool anyS = perf_.anySolo(targetScene);
        const bool isCurrentScene = targetScene == scene;
        const bool targetRackMuted = rackSilenced(targetScene);
        const int pat = perf_.currentPattern();
        const std::uint16_t armedTracks = perf_.armedTrackMuteMask(targetScene);
        const int patLen = std::max(1, perf_.patternLength(targetScene, pat));
        const LampMode armedBlink = (feed.playing && feed.playStep >= 0 && feed.playStep > patLen - 4)
                                        ? LampMode::BlinkFast
                                        : LampMode::BlinkSlow;
        const auto activePadMode = pads_.mode();
        const auto activeLampMode = (activePadMode == domain::PadMode::Track || activePadMode == domain::PadMode::Mute)
                                        ? lampMode(activePadMode, pads_.muteHeld())
                                        : LampPadMode::Play;
        for (int pad = 0; pad < base::kPads; ++pad)
        {
            const auto look = perf_.track(targetScene, pad);
            if ((armedTracks & (1u << pad)) != 0u)
            {
                f[hal::pad(pad + 1)] = LampState{armedBlink, ledColour(look.colour), 0};
                continue;
            }
            const bool silenced = look.muted || look.effectiveMuted || (anyS && ! look.soloed) || targetRackMuted;
            PadLamp p;
            p.hasContent = look.hasContent;
            p.rgb = ledColour(look.colour);
            p.lastHitMs = (isCurrentScene && ! silenced) ? pads_.lastTrackHitMs(pad) : -1e12;
            // PR-F0: paintTrackPads paints the track pads, so the step activity is checked for the track `pad`
            // (PadMode::Play returns the track's own pad), not against a SLICE / SCALE pad of the step.
            if (isCurrentScene && ! silenced && feed.playing && feed.playStep >= 0 &&
                perf_.stepPad(targetScene, pat, pad, feed.playStep, domain::PadMode::Play) == pad)
                p.lastHitMs = std::max(p.lastHitMs, feed.stepSinceMs);
            p.selected = pad == selected;
            p.muted = look.muted;
            p.effectiveMuted = look.effectiveMuted;
            p.mutedLevel = options_.mutedPadLevel;
            p.soloed = look.soloed;
            p.anySolo = anyS;
            f[hal::pad(pad + 1)] = padLamp(activeLampMode, p);
        }
    };
    if (sceneHeld_)
    {
        if (sceneJumpScene_ < 0)
            paintScenePads(shell_.focusedScene());
        else
            paintTrackPads(sceneJumpScene_);
    }
    else if (patternHeld_)
    {
        if (patternCascadeStage_ == 0)
            paintScenePads(shell_.focusedScene());
        else if (patternCascadeStage_ == 1)
            paintTrackPads(patternCascadeScene_);
        else
        {
            const int sc = patternCascadeScene_;
            const int tr = patternCascadeTrack_;
            const std::uint32_t rgb = ledColour(perf_.track(sc, tr).colour);
            const int activePat = perf_.activePatternFor(sc, tr);
            const int queuedPat = perf_.queuedPatternFor(sc, tr);
            const std::uint16_t content = perf_.patternContent(sc);
            for (int q = 0; q < base::kPads; ++q)
            {
                LampMode lm = (content >> q & 1u) != 0 ? LampMode::Dim : LampMode::Off;
                if (q == activePat)
                    lm = LampMode::On;
                if (q == queuedPat)
                    lm = LampMode::BlinkSlow;
                f[hal::pad(q + 1)] = LampState{lm, rgb, 0};
            }
        }
    }
    else if (padsCaptured)
    {
        // B5 G7/G8: Screen owns the pads (e.g. sampling.edit): light the active track pad brightly and show any
        // available slice/preview pads of the active track so pads give clear feedback instead of going dark/frozen.
        const int edit = editScene(shell_, scene);
        const auto selLook = perf_.track(edit, selected);
        const std::uint32_t selRgb = ledColour(selLook.colour);
        for (int pad = 0; pad < base::kPads; ++pad)
        {
            if (pad == selected)
            {
                f[hal::pad(pad + 1)] = LampState{LampMode::On, selRgb, 0};
                continue;
            }
            if (const int sl = perf_.sliceForPad(edit, selected, pad); sl >= 0)
            {
                f[hal::pad(pad + 1)] = LampState{LampMode::Dim, ledColour(perf_.sliceColour(edit, selected, sl)), 0};
                continue;
            }
            const auto look = perf_.track(edit, pad);
            f[hal::pad(pad + 1)] =
                look.hasContent ? LampState{LampMode::Faint, ledColour(look.colour), 0} : LampState{};
        }
    }
    else if (isGlobalRackView(shell_) && ! pads_.trackHeld())
        paintScenePads(-1);
    // PR-B: rack/scene pads only in actual Global Rack View (Home/Mixer Global layer; SSOT-08 isGlobalRackView is
    // the one predicate). A bare focusedScene < 0 on a non-Global screen (e.g. default shell without Global View)
    // must keep painting track/slice pads below.
    else if (isGlobalRackView(shell_) && (pads_.muteHeld() || pads_.mode() == domain::PadMode::Mute))
        paintScenePads(-1);
    else if (shell_.inSceneView() && ! pads_.trackHeld() && ! pads_.muteHeld() && pads_.mode() != domain::PadMode::Mute)
        paintTrackPads(editScene(shell_, scene));
    else
    {
        // PR-B parity: lamps inspect the edit scene (focused rack when >= 0) so they match pad actions while
        // playing P != F; only actual Global View (Home/Mixer Global layer, focused < 0) paints rack/scene pads,
        // never editScene tracks. Non-Global screens and the default shell (no Global View active) fall through to
        // track/slice pads on editScene(shell_, scene) below.
        const int edit = editScene(shell_, scene);
        if (isGlobalRackView(shell_))
        {
            // BL-W9-02: While TRACK is held in Global Rack View, highlight the selected rack pad for LED feedback.
            paintScenePads(pads_.trackHeld() ? selected : -1);
        }
        else
        {
            // PR-SSOT-RACK (SSOT-08): MUTE and SOLO (hold MUTE + pad) LEDs track the exact rack PadModes.cpp mutes
            // and solos — the edit scene (the focused rack when >= 0), never the playing scene, so while P != F
            // the pad the action toggles and the lamp that answers stay 1:1.
            const int lampScene = edit;
            const bool anySolo = perf_.anySolo(lampScene);
            const bool lampRackMuted = rackSilenced(lampScene);
            const bool onSelected = pads_.padsShowSelected();
            const auto lampModeVal = lampMode(pads_.mode(), pads_.muteHeld());
            const auto padMode = onSelected ? pads_.mode() : domain::PadMode::Play;
            const int pattern = perf_.currentPattern();
            const std::uint16_t armedTracks = onSelected ? std::uint16_t{0} : perf_.armedTrackMuteMask(lampScene);
            const int patLen = std::max(1, perf_.patternLength(lampScene, pattern));
            const LampMode armedBlink = (feed.playing && feed.playStep >= 0 && feed.playStep > patLen - 4)
                                            ? LampMode::BlinkFast
                                            : LampMode::BlinkSlow;
            const auto stepPad = [&](int track) {
                return feed.playing && feed.playStep >= 0
                           ? perf_.stepPad(lampScene, pattern, track, feed.playStep, padMode)
                           : -1;
            };
            const int selectedStepPad = onSelected ? stepPad(selected) : -1;
            for (int pad = 0; pad < base::kPads; ++pad)
            {
                const int track = onSelected ? selected : pad;
                const auto look = perf_.track(lampScene, track);
                if (! onSelected && (armedTracks & (1u << pad)) != 0u)
                {
                    f[hal::pad(pad + 1)] = LampState{armedBlink, ledColour(look.colour), 0};
                    continue;
                }
                const bool silenced = look.muted || look.effectiveMuted || (anySolo && ! look.soloed) || lampRackMuted;
                PadLamp p;
                p.hasContent = look.hasContent;
                p.rgb = ledColour(look.colour);
                p.lastHitMs = silenced ? -1e12 : (onSelected ? pads_.lastPadHitMs(pad) : pads_.lastTrackHitMs(track));
                if (! silenced && (onSelected ? selectedStepPad : stepPad(track)) == pad)
                    p.lastHitMs = std::max(p.lastHitMs, feed.stepSinceMs);
                p.selected = track == selected;
                p.muted = look.muted;
                p.effectiveMuted = look.effectiveMuted;
                p.mutedLevel = options_.mutedPadLevel;
                p.soloed = look.soloed;
                p.anySolo = anySolo;
                if (lampModeVal == LampPadMode::Scale)
                    p.root = perf_.scaleRoot(lampScene, selected, pad);
                else if (lampModeVal == LampPadMode::Slice)
                {
                    const int sl = perf_.sliceForPad(lampScene, selected, pad);
                    p.inSlices = sl >= 0;
                    p.rgb = sl >= 0 ? ledColour(perf_.sliceColour(lampScene, selected, sl)) : 0;
                    p.selected = sl >= 0 && sl == pads_.selectedSlice();
                }
                f[hal::pad(pad + 1)] = padLamp(lampModeVal, p);
            }
        }
    }
    steps_.lamps(f, feed.playStep, feed.beatPhase, feed.playing, pads_.mode() == domain::PadMode::Slice,
                 pads_.activeSlice(), feed.heardPpq, feed.focusedTrackOriginPpq);
}
} // namespace surface
