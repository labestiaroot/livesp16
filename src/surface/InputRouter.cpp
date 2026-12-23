#include "surface/InputRouter.h"

#include "surface/ShellPort.h"

#include <cstdarg>
#include <cstdio>

namespace surface
{
namespace
{
using hal::Control;
using Kind = hal::ControlEvent::Kind;

constexpr std::string_view destinationName(Destination d) noexcept
{
    constexpr std::string_view names[] = {"sceneManager", "setScale", "setSlice", "liveSampling"};
    return names[static_cast<int>(d)];
}

bool isBar(Control c) noexcept
{
    return c >= Control::Bar1 && c <= Control::Bar4;
}
int barOf(Control c) noexcept
{
    return static_cast<int>(c) - static_cast<int>(Control::Bar1) + 1;
}

void scaleTurn(EncoderAccel& accel, int index, const hal::ControlEvent& e, double nowMs, int maxMultiplier,
               hal::ControlEvent& out) noexcept
{
    const double t = e.timeNs != 0 ? static_cast<double>(e.timeNs) / 1e6 : nowMs;
    const auto turn = accel.turn(index, e.value, t);
    out.value = static_cast<std::int16_t>(turn.scaled(maxMultiplier));
}
} // namespace

InputRouter::InputRouter(domain::Performer& perf, ShellPort& shell)
    : perf_(perf), shell_(shell), pads_(perf, shell), steps_(perf, shell)
{
}

void InputRouter::trace(const char* fmt, ...) const
{
    if (! log)
        return;
    char line[160];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof line, fmt, args); // NOLINT(clang-analyzer-valist.Uninitialized)
    va_end(args);
    log(line);
}

void InputRouter::setOptions(const SurfaceOptions& o)
{
    options_ = o;
    perf_.setFeel(o.feel);
    perf_.setPreCountBars(o.preCountBars);
    perf_.setStripApplyTo(o.stripApplyTo);
    perf_.setStripRepeatZones(o.stripRepeatZones);
    perf_.setStripRepeatPriority(o.stripRepeatPriority);
    pads_.setModeHoldMs(o.modeHoldMs);
}

void InputRouter::knob(const hal::ControlEvent& e, double nowMs)
{
    const int n0 = hal::indexOf(e.control) - 1;
    if (steps_.heldMask() != 0 && shell_.knobLockable(n0))
        steps_.knobTurned(); // hold + turn writes a lock (the shell's): the step's release does not toggle
    hal::ControlEvent out = e;
    if (options_.accelerate && e.source == hal::kSourcePanel && ! shift_)
        scaleTurn(accel_, n0, e, nowMs, EncoderAccel::maxMultiplier(shell_.knobSteps(n0)), out);
    shell_.forward(out, nowMs);
}

void InputRouter::selector(const hal::ControlEvent& e, double nowMs)
{
    hal::ControlEvent out = e;
    if (options_.accelerateSelector && e.source == hal::kSourcePanel)
    {
        if (shift_)
            selectorAccel_.reset(0);
        else
            scaleTurn(selectorAccel_, 0, e, nowMs, 1 << EncoderAccel::kSpeedLevels, out);
    }
    shell_.forward(out, nowMs);
}

bool InputRouter::chord(const Chord& ch, const hal::ControlEvent& e, double nowMs)
{
    const auto name = hal::nameOf(e.control);
    const bool padsCaptured = (shell_.captures() & kCapturePads) != 0;
    const int pad = hal::isPad(e.control) ? hal::indexOf(e.control) - 1 : -1;
    const auto open = [&](Destination d, bool toggle)
    {
        if (shell_.showing(d))
        {
            if (toggle)
                shell_.back(); // SHIFT + SCENE again closes it (as a tap on the lit SCENE | PATTERN item, UI-408)
        }
        else
            shell_.open(d);
        trace("SURFACE chord shift+%.*s -> %.*s (%.*s)", static_cast<int>(name.size()), name.data(),
              static_cast<int>(destinationName(d).size()), destinationName(d).data(),
              static_cast<int>(ch.source.size()), ch.source.data());
    };
    switch (ch.action)
    {
    case ChordAction::SceneManager:
        open(Destination::SceneManager, true);
        return true;
    case ChordAction::SetScale:
        open(Destination::SetScale, false);
        return true;
    case ChordAction::SetSlice:
        open(Destination::SetSlice, false);
        return true;
    case ChordAction::LiveSampling:
        open(Destination::LiveSampling, false);
        return true;
    case ChordAction::UndoRecordingPass:
    {
        const bool ok = perf_.undoRecordingPass();
        trace("SURFACE chord shift+rec -> undo recording pass %s", ok ? "ok" : "(none)");
        return true;
    }
    case ChordAction::PatternLength:
        steps_.patternKey(true, true);
        trace("SURFACE chord shift+pattern -> %s", steps_.mode() == KeyMode::Length        ? "length"
                                                   : steps_.mode() == KeyMode::TrackLength ? "track-length"
                                                                                           : "off");
        return true;
    case ChordAction::ClearTriggers:
    {
        if (padsCaptured)
            return false;
        steps_.padWhilePatternHeld();
        patternUsed_ = true;
        const int scene = editScene(shell_, perf_.currentScene());
        perf_.clearTriggers(scene, steps_.editPatternFor(scene, pad), pad);
        trace("SURFACE chord shift+pattern+pad%d -> clear triggers", pad + 1);
        return true;
    }
    case ChordAction::Solo:
        if (padsCaptured)
            return false;
        pads_.solo(pad, nowMs);
        trace("SURFACE chord mute+pad%d -> solo", pad + 1);
        return true;
    case ChordAction::MuteOthers:
        if (padsCaptured)
            return false;
        if (pads_.armMuteMode())
        {
            pads_.armMute(pad);
            trace("SURFACE chord shift+mute+pad%d -> arm mute", pad + 1);
        }
        else
        {
            pads_.muteOthers(pad, nowMs);
            trace("SURFACE chord shift+pad%d -> mute others", pad + 1);
        }
        return true;
    case ChordAction::PauseTrack:
        if (padsCaptured)
            return false;
        if (shell_.inSceneView())
        {
            pads_.audition(pad, e.value, nowMs);
            trace("SURFACE chord shift+pad%d -> audition track %d", pad + 1, pad + 1);
        }
        else
            pads_.pause(pad, e.value, nowMs);
        return true;
    case ChordAction::ExitToBootmenu:
        bootmenuExitDownMs_ = nowMs;
        bootmenuExited_ = false;
        shell_.forward(e, nowMs);
        return true;
    case ChordAction::SafeEject:
        usbStopDownMs_ = nowMs;
        ejected_ = false;
        return true;
    case ChordAction::Undo:
    {
        const std::string label(perf_.undoLabel());
        const bool ok = perf_.undo();
        if (ok)
        {
            if (label.empty())
                shell_.showToast("Undo");
            else
                shell_.showToast("Undo: " + label);
        }
        else
            shell_.showToast("Nothing to undo");
        trace("SURFACE chord shift+back -> undo %s", ok ? "ok" : "(none)");
        return true;
    }
    case ChordAction::RedoOrUtility:
        shiftHomeDown_ = true;
        shiftHomePressMs_ = nowMs;
        shiftHomeUtilityFired_ = false;
        return true;
    case ChordAction::Shell:
        shell_.forward(e, nowMs);
        return true;
    }
    return false;
}

void InputRouter::setDirectPads(bool on) noexcept
{
    direct_ = on;
    if (! on)
        perf_.setDirectPads(false);
    updateSilence();
}

void InputRouter::updateSilence()
{
    const bool modifierSilent = sceneHeld_ || patternHeld_ || pads_.trackHeld();
    const bool sceneViewSilent =
        shell_.inSceneView() && ! shift_ && ! pads_.muteHeld() && pads_.mode() != domain::PadMode::Mute;
    const bool captured = direct_ && (shell_.captures() & kCapturePads) != 0;
    perf_.setPadsSilent(modifierSilent || sceneViewSilent || captured);
    perf_.setShift(shift_ && ! shell_.inSceneView());
    const bool wantPlayOverride = (isGlobalRackView(shell_) || (shell_.inSceneView() && shift_)) &&
                                  ! pads_.muteHeld() &&
                                  (pads_.mode() == domain::PadMode::Slice || pads_.mode() == domain::PadMode::Scale);
    if (wantPlayOverride != sceneViewPlayOverride_ || (wantPlayOverride && perf_.padMode() != domain::PadMode::Play))
    {
        sceneViewPlayOverride_ = wantPlayOverride;
        perf_.setPadMode(wantPlayOverride ? domain::PadMode::Play
                                          : (pads_.muteHeld() ? domain::PadMode::Mute : pads_.mode()));
    }
}

void InputRouter::handle(const hal::ControlEvent& e, double nowMs)
{
    steps_.sync();
    if (hal::isPad(e.control))
        perf_.setDirectPads(direct_ && e.source < hal::kSourceMidi); // the fast path played it already
    route(e, nowMs);
    steps_.sync();
    updateSilence(); // PATTERN went down / up, a screen opened that takes the pads
}

void InputRouter::route(const hal::ControlEvent& e, double nowMs)
{
    const bool press = e.kind == Kind::Press, release = e.kind == Kind::Release;
    const auto c = e.control;
    if (c == Control::Shift && (press || release))
    {
        shift_ = press;
        if (! press)
        {
            bootmenuExitDownMs_ = -1;
            bootmenuExited_ = false;
        }
        perf_.setShift(shift_ && ! shell_.inSceneView());
        shell_.forward(e, nowMs);
        return;
    }
    if (hal::isKnob(c) && e.kind == Kind::Turn)
    {
        knob(e, nowMs); // SHIFT + knob: fine adjust (the shell's; never accelerated)
        return;
    }
    if (c == Control::Selector && e.kind == Kind::Turn)
    {
        selector(e, nowMs); // SHIFT + selector: always 1x fine adjust
        return;
    }
    const std::uint32_t cap = shell_.captures();
    if (press)
    {
        ChordContext ctx;
        ctx.held = static_cast<std::uint8_t>((shift_ ? kHeldShift : 0) | (steps_.patternHeld() ? kHeldPattern : 0) |
                                             (pads_.muteHeld() ? kHeldMute : 0));
        ctx.mode = pads_.mode();
        ctx.captures = cap;
        if (const auto* ch = findChord(c, ctx); ch != nullptr && chord(*ch, e, nowMs))
            return;
    }
    if (hal::isPad(c))
    {
        if (sceneHeld_)
        {
            sceneHeldSinceMs_ = nowMs;
            if (press)
            {
                const int pad = hal::indexOf(c) - 1;
                if (sceneJumpScene_ < 0)
                    sceneJumpScene_ = pad;
                else if (! sceneOpenedTrack_)
                {
                    sceneOpenedTrack_ = true;
                    const int s = sceneJumpScene_;
                    sceneJumpScene_ = -1;
                    shell_.openTrackView(s, pad);
                }
            }
            else if (release)
                perf_.padRelease(hal::indexOf(c) - 1);
            return;
        }
        if (patternHeld_)
        {
            patternHeldSinceMs_ = nowMs;
            if (press)
            {
                patternUsed_ = true;
                const int pad = hal::indexOf(c) - 1;
                if (patternCascadeStage_ == 0)
                {
                    patternCascadeScene_ = pad;
                    patternCascadeStage_ = 1;
                }
                else if (patternCascadeStage_ == 1)
                {
                    patternCascadeTrack_ = pad;
                    patternCascadeStage_ = 2;
                }
                else if (patternCascadeStage_ == 2)
                {
                    patternCascadeStage_ = 3;
                    perf_.requestScopedPattern(model::PatternScope::Track, patternCascadeScene_, patternCascadeTrack_,
                                               pad);
                    shell_.openTrackPattern(patternCascadeScene_, patternCascadeTrack_, pad);
                }
            }
            else if (release)
                perf_.padRelease(hal::indexOf(c) - 1);
            return;
        }
        if (pads_.trackHeld())
        {
            if (press)
            {
                const int pad = hal::indexOf(c) - 1;
                pads_.silentSelect(pad);
                if (shell_.inSceneView() && ! pads_.muteHeld() && pads_.mode() != domain::PadMode::Mute)
                {
                    // PR-B / SSOT-08: Global Rack View opens explicit Rack = pad; Focused keeps 1:1 on editScene
                    // tracks (isGlobalRackView == focusedScene < 0 here: inSceneView already holds).
                    if (isGlobalRackView(shell_))
                        shell_.openTrackView(pad, pad);
                    else
                        shell_.openTrackView(editScene(shell_, perf_.currentScene()), pad);
                }
            }
            else if (release)
                perf_.padRelease(hal::indexOf(c) - 1);
            return;
        }
        if ((cap & kCapturePads) != 0)
        {
            shell_.forward(e, nowMs);
            return;
        }
        if (shell_.inSceneView() && ! pads_.muteHeld() && pads_.mode() != domain::PadMode::Mute)
        {
            if (press)
                pads_.select(hal::indexOf(c) - 1);
            else if (release)
                perf_.padRelease(hal::indexOf(c) - 1);
            return;
        }
        if (press || release)
            // PR-B: PadModes::pad routes Global Play/Track + Slice/Scale to explicit Rack = pad via
            // Performer::padPressForRack, Focused >= 0 stays 1:1 on editScene tracks.
            pads_.pad(hal::indexOf(c) - 1, e.value, press, nowMs);
        else if (e.kind == Kind::Pressure && ! steps_.patternHeld())
            perf_.padPressure(hal::indexOf(c) - 1, e.value);
        if ((cap & kSharePads) != 0 && (press || release))
            shell_.forward(e, nowMs);
        return;
    }
    // A SCENE / PATTERN / length mode owns the step and BAR keys over the screen's capture (StepKeys.h).
    const bool keyMode = steps_.ownsStepKeys();
    if (hal::isStep(c) && (press || release))
    {
        if (sceneHeld_)
        {
            sceneHeldSinceMs_ = nowMs;
            if (press)
            {
                sceneStepUsed_ = true;
                perf_.requestPattern(hal::indexOf(c) - 1, perf_.currentPattern());
            }
            else if (release)
                steps_.releaseHeldStep(hal::indexOf(c));
            return;
        }
        if (patternHeld_)
        {
            patternHeldSinceMs_ = nowMs;
            if (press)
            {
                patternUsed_ = true;
                steps_.selectScopedPattern(hal::indexOf(c) - 1);
            }
            else if (release)
                steps_.releaseHeldStep(hal::indexOf(c));
            return;
        }
        if (((cap & kCaptureSteps) != 0 && ! keyMode) ||
            ! steps_.stepKey(hal::indexOf(c), press, pads_.mode() == domain::PadMode::Slice, pads_.activeSlice(),
                             nowMs))
            shell_.forward(e, nowMs);
        return;
    }
    if (isBar(c) && (press || release))
    {
        if ((cap & kCaptureBars) != 0 && ! keyMode)
            shell_.forward(e, nowMs);
        else if (press)
        {
            const bool handled = steps_.barKey(barOf(c));
            // PR-D2 D-11: notify contextual screens (SceneView, TrackMenu, Motion) after updating shownBar.
            if (handled && ! keyMode && (shell_.inSceneView() || shell_.inTrackView()))
                shell_.forward(e, nowMs);
        }
        return;
    }
    switch (c)
    {
    case Control::PadModeTrack:
    case Control::PadModeMute:
    case Control::PadModeSlice:
    case Control::PadModeScale:
        if (press || release)
            pads_.modeKey(c, press, nowMs, shift_);
        return;
    case Control::Back:
        if (press && ! shift_ && steps_.mode() != KeyMode::Off)
        {
            steps_.exitMode();
            trace("SURFACE back -> exit step key mode");
            return;
        }
        break;
    case Control::Home:
        if (release && shiftHomeDown_)
        {
            shiftHomeDown_ = false;
            if (! shiftHomeUtilityFired_)
            {
                const std::string label(perf_.redoLabel());
                const bool ok = perf_.redo();
                if (ok)
                {
                    if (label.empty())
                        shell_.showToast("Redo");
                    else
                        shell_.showToast("Redo: " + label);
                }
                else
                    shell_.showToast("Nothing to redo");
                trace("SURFACE chord shift+home -> redo %s", ok ? "ok" : "(none)");
            }
            shiftHomeUtilityFired_ = false;
            return;
        }
        if (! shift_)
        {
            if (press)
                shell_.openMixerOrToggleLayer();
            return;
        }
        return;
    case Control::Scene:
        if (press)
        {
            sceneHeld_ = true;
            sceneHeldSinceMs_ = nowMs;
            sceneStepUsed_ = false;
            sceneJumpScene_ = -1;
            sceneOpenedTrack_ = false;
            steps_.setSceneHeld(true);
        }
        else if (release && sceneHeld_)
        {
            sceneHeld_ = false;
            sceneHeldSinceMs_ = -1.0;
            steps_.setSceneHeld(false);
            if (sceneOpenedTrack_)
            {
                sceneOpenedTrack_ = false;
                sceneJumpScene_ = -1;
            }
            else if (sceneJumpScene_ >= 0)
            {
                const int s = sceneJumpScene_;
                sceneJumpScene_ = -1;
                shell_.openSceneInMixerOrSceneView(s);
            }
            else if (! sceneStepUsed_)
            {
                if (shell_.inSceneView())
                {
                    if (shell_.focusedScene() >= 0)
                        shell_.focusScene(-1);
                }
                else
                    shell_.openSceneView();
            }
        }
        return;
    case Control::Pattern:
        if (press)
        {
            if (steps_.mode() == KeyMode::Length || steps_.mode() == KeyMode::TrackLength)
            {
                steps_.patternKey(true, false);
                patternExitLength_ = true;
            }
            else
            {
                patternHeld_ = true;
                patternHeldSinceMs_ = nowMs;
                patternUsed_ = false;
                patternExitLength_ = false;
                patternCascadeStage_ = 0;
                patternCascadeScene_ = -1;
                patternCascadeTrack_ = -1;
                steps_.setPatternHeld(true);
            }
        }
        else if (release)
        {
            if (patternExitLength_)
            {
                patternExitLength_ = false;
                return;
            }
            if (! patternHeld_)
            {
                steps_.patternKey(false, false);
                return;
            }
            patternHeld_ = false;
            patternHeldSinceMs_ = -1.0;
            steps_.setPatternHeld(false);
            if (patternCascadeStage_ == 1)
                shell_.openSequenceForScene(patternCascadeScene_);
            else if (patternCascadeStage_ == 2)
                shell_.openPatternEditorForTrack(patternCascadeScene_, patternCascadeTrack_);
            else if (patternCascadeStage_ == 0 && ! patternUsed_)
                shell_.toggleContextualPatternEditor();
            patternCascadeStage_ = 0;
            patternCascadeScene_ = -1;
            patternCascadeTrack_ = -1;
            patternUsed_ = false;
        }
        return;
    case Control::Play:
        if (press)
            perf_.play();
        return;
    case Control::Stop:
        if (press)
            perf_.stop();
        return;
    case Control::Rec:
        if ((cap & kCaptureRec) != 0)
            shell_.forward(e, nowMs); // the sampler's REC
        else if (press)
            perf_.toggleRecArm();
        return;
    case Control::ExtUndo:
    case Control::ExtRedo:
        if (press)
        {
            const bool undo = c == Control::ExtUndo;
            const bool ok = undo ? perf_.undo() : perf_.redo();
            trace("EDIT %s %s", undo ? "undo" : "redo", ok ? "ok" : "refused");
        }
        return;
    case Control::ExtTap:
        if (press)
            perf_.tap(nowMs);
        return;
    case Control::ExtNudgeDown:
    case Control::ExtNudgeUp:
        if (press || release)
            perf_.nudge(c == Control::ExtNudgeUp ? 1 : -1, press);
        return;
    case Control::ExtErase:
        if (press || release)
            perf_.erase(shell_.selectedTrack(), press);
        return;
    case Control::StripMode:
        if (press)
        {
            if (shift_)
                perf_.toggleScratchMode();
            else
                perf_.nextStripMode();
            trace("RIBBON mode %d", perf_.stripMode());
        }
        return;
    case Control::StripHold:
        if (press)
            perf_.toggleStripHold();
        return;
    case Control::Strip:
        // Touch = contact at a position, Value = a move, Release = lifted (the position stays the last touched).
        if (e.kind == Kind::Touch || e.kind == Kind::Value || press)
            perf_.strip(e.value, true);
        else if (release)
            perf_.strip(e.value, false);
        return;
    case Control::MainVolume:
        if (e.kind == Kind::Value)
            perf_.setMainVolume(e.value);
        return;
    case Control::AfsActive:
    case Control::AfsDrive:
    case Control::AfsCutoff:
    case Control::AfsResonance:
    case Control::AfsHpCutoff:
        if (analogFilter)
            analogFilter(e);
        return;
    case Control::UsbStop:
        if (release)
        {
            usbStopDownMs_ = -1;
            ejected_ = false;
            bootmenuExitDownMs_ = -1;
            bootmenuExited_ = false;
        }
        return;
    default:
        break;
    }
    shell_.forward(e, nowMs);
}

void InputRouter::frame(double nowMs)
{
    if (sceneHeld_ && sceneHeldSinceMs_ >= 0.0 && nowMs - sceneHeldSinceMs_ >= kHoldWatchdogMs)
    {
        sceneHeld_ = false;
        sceneHeldSinceMs_ = -1.0;
        sceneStepUsed_ = false;
        sceneJumpScene_ = -1;
        sceneOpenedTrack_ = false;
        steps_.setSceneHeld(false);
        trace("SURFACE watchdog released stuck sceneHeld");
    }
    if (patternHeld_ && patternHeldSinceMs_ >= 0.0 && nowMs - patternHeldSinceMs_ >= kHoldWatchdogMs)
    {
        patternHeld_ = false;
        patternHeldSinceMs_ = -1.0;
        patternUsed_ = false;
        patternExitLength_ = false;
        patternCascadeStage_ = 0;
        patternCascadeScene_ = -1;
        patternCascadeTrack_ = -1;
        steps_.setPatternHeld(false);
        trace("SURFACE watchdog released stuck patternHeld");
    }
    pads_.tick(nowMs);
    steps_.sync();
    updateSilence(); // the screen changed without a key (touch)
    if (usbStopDownMs_ >= 0 && ! ejected_ && nowMs - usbStopDownMs_ >= kSafeEjectHoldMs)
    {
        ejected_ = true;
        trace("SURFACE usb.stop held -> safe eject");
        shell_.safeEject();
    }
    if (bootmenuExitDownMs_ >= 0 && ! bootmenuExited_ && nowMs - bootmenuExitDownMs_ >= kBootmenuExitHoldMs)
    {
        bootmenuExited_ = true;
        trace("SURFACE shift+usb.stop held -> exit to bootmenu");
        shell_.exitToBootmenu();
    }
    if (shiftHomeDown_ && ! shiftHomeUtilityFired_ && (nowMs - shiftHomePressMs_) >= kShiftHomeUtilityHoldMs)
    {
        shiftHomeUtilityFired_ = true;
        trace("SURFACE shift+home held -> utility");
        shell_.openUtility();
    }
}
} // namespace surface
