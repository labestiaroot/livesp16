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

bool isBar(Control c) noexcept { return c >= Control::Bar1 && c <= Control::Bar4; }
int barOf(Control c) noexcept { return static_cast<int>(c) - static_cast<int>(Control::Bar1) + 1; }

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
    std::vsnprintf(line, sizeof line, fmt, args);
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
    const auto open = [&](Destination d, bool toggle) {
        if (shell_.showing(d))
        {
            if (toggle)
                shell_.back(); // SHIFT + SCENE again closes it (as a tap on the lit SCENE | PATTERN item, UI-408)
        }
        else
            shell_.open(d);
        trace("SURFACE chord shift+%.*s -> %.*s (%.*s)", static_cast<int>(name.size()), name.data(),
              static_cast<int>(destinationName(d).size()), destinationName(d).data(), static_cast<int>(ch.source.size()),
              ch.source.data());
    };
    switch (ch.action)
    {
    case ChordAction::SceneManager: open(Destination::SceneManager, true); return true;
    case ChordAction::SetScale: open(Destination::SetScale, false); return true;
    case ChordAction::SetSlice: open(Destination::SetSlice, false); return true;
    case ChordAction::LiveSampling: open(Destination::LiveSampling, false); return true;
    case ChordAction::UndoRecordingPass:
    {
        const bool ok = perf_.undoRecordingPass();
        trace("SURFACE chord shift+rec -> undo recording pass %s", ok ? "ok" : "(none)");
        return true;
    }
    case ChordAction::PatternLength:
        steps_.patternKey(true, true);
        trace("SURFACE chord shift+pattern -> length mode %s", steps_.mode() == KeyMode::Length ? "on" : "off");
        return true;
    case ChordAction::ClearTriggers:
        if (padsCaptured)
            return false;
        steps_.padWhilePatternHeld();
        perf_.clearTriggers(perf_.currentScene(), perf_.currentPattern(), pad);
        trace("SURFACE chord pattern+pad%d -> clear triggers", pad + 1);
        return true;
    case ChordAction::Solo:
        if (padsCaptured)
            return false;
        pads_.solo(pad, nowMs);
        trace("SURFACE chord mute+pad%d -> solo", pad + 1);
        return true;
    case ChordAction::MuteOthers:
        if (padsCaptured)
            return false;
        pads_.muteOthers(pad, nowMs);
        trace("SURFACE chord shift+pad%d -> mute others", pad + 1);
        return true;
    case ChordAction::PauseTrack:
        if (padsCaptured)
            return false;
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
        shell_.forward(e, nowMs);
        return true;
    case ChordAction::Shell: shell_.forward(e, nowMs); return true;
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
    perf_.setPadsSilent(direct_ && (steps_.patternHeld() || (shell_.captures() & kCapturePads) != 0));
}

void InputRouter::handle(const hal::ControlEvent& e, double nowMs)
{
    if (hal::isPad(e.control))
        perf_.setDirectPads(direct_ && e.source < hal::kSourceMidi); // the fast path played it already
    route(e, nowMs);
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
        perf_.setShift(shift_);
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
        if ((cap & kCapturePads) != 0)
        {
            shell_.forward(e, nowMs);
            return;
        }
        if (press || release)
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
        if (((cap & kCaptureSteps) != 0 && ! keyMode) ||
            ! steps_.stepKey(hal::indexOf(c), press, pads_.mode() == domain::PadMode::Slice, pads_.activeSlice()))
            shell_.forward(e, nowMs);
        return;
    }
    if (isBar(c) && (press || release))
    {
        if ((cap & kCaptureBars) != 0 && ! keyMode)
            shell_.forward(e, nowMs);
        else if (press)
            steps_.barKey(barOf(c));
        return;
    }
    switch (c)
    {
    case Control::PadModeTrack:
    case Control::PadModeMute:
    case Control::PadModeSlice:
    case Control::PadModeScale:
        if (press || release)
            pads_.modeKey(c, press, nowMs);
        return;
    case Control::Scene:
        steps_.sceneKey(press);
        return;
    case Control::Pattern:
        if (press || release)
            steps_.patternKey(press, false);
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
        break;
    default: break;
    }
    shell_.forward(e, nowMs);
}

void InputRouter::frame(double nowMs)
{
    pads_.tick(nowMs);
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
}
} // namespace surface
