#include "surface/PadModes.h"

#include "surface/ShellPort.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace surface
{
namespace
{
using domain::PadMode;

PadMode modeOf(hal::Control key) noexcept
{
    switch (key)
    {
    case hal::Control::PadModeTrack:
        return PadMode::Track;
    case hal::Control::PadModeMute:
        return PadMode::Mute;
    case hal::Control::PadModeSlice:
        return PadMode::Slice;
    case hal::Control::PadModeScale:
        return PadMode::Scale;
    default:
        return PadMode::Play;
    }
}
} // namespace

PadModes::PadModes(domain::Performer& perf, ShellPort& shell) noexcept : perf_(perf), shell_(shell)
{
    lastHit_.fill(-1e12);
    lastPadHit_.fill(-1e12);
}

void PadModes::setModeHoldMs(double ms) noexcept
{
    const double clamped = (! std::isfinite(ms) || ms < 0.0) ? 0.0 : ms;
    if (clamped == holdMs_)
        return;
    holdMs_ = clamped;
    heldMode_ = PadMode::Play;
    heldSinceMs_ = -1.0;
}

float PadModes::modeHoldProgress(double nowMs) const noexcept
{
    if (! modeHoldActive() || ! std::isfinite(nowMs))
        return 0.0f;
    return std::clamp(static_cast<float>((nowMs - heldSinceMs_) / holdMs_), 0.0f, 1.0f);
}

void PadModes::post()
{
    perf_.setPadMode(muteDown_ ? PadMode::Mute : mode_);
}

bool PadModes::selectedIsNoteTrack() const noexcept
{
    return perf_.track(editScene(shell_, perf_.currentScene()), shell_.selectedTrack()).noteTrack;
}

void PadModes::clampSelectedSlice() noexcept
{
    const int maxSlice =
        std::max(0, perf_.sliceCount(editScene(shell_, perf_.currentScene()), shell_.selectedTrack()) - 1);
    selectedSlice_ = std::clamp(selectedSlice_, 0, maxSlice);
}

int PadModes::selectedSlice() const noexcept
{
    if (selectedIsNoteTrack())
        return -1;
    const int n = perf_.sliceCount(editScene(shell_, perf_.currentScene()), shell_.selectedTrack());
    if (n <= 0)
        return -1;
    return std::clamp(selectedSlice_, 0, n - 1);
}

int PadModes::activeSlice() const noexcept
{
    if (selectedIsNoteTrack())
        return -1;
    if (mode_ == PadMode::Slice && heldSliceMask_ != 0 && activeSlicePad_ >= 0)
    {
        const int sl =
            perf_.sliceForPad(editScene(shell_, perf_.currentScene()), shell_.selectedTrack(), activeSlicePad_);
        if (sl >= 0)
            return sl;
    }
    return selectedSlice();
}

void PadModes::sync()
{
    // "SLICE mode cannot be used for MIDI tracks" (manual p.49): a note track selected while it is on ends it.
    if ((mode_ == PadMode::Slice || (muteDown_ && modeBeforeMute_ == PadMode::Slice) ||
         (armMuteMode_ && modeBeforeArmMute_ == PadMode::Slice) ||
         (trackDown_ && modeBeforeTrack_ == PadMode::Slice)) &&
        selectedIsNoteTrack())
    {
        if (mode_ == PadMode::Slice)
            mode_ = PadMode::Play;
        if (modeBeforeMute_ == PadMode::Slice)
            modeBeforeMute_ = PadMode::Play;
        if (modeBeforeArmMute_ == PadMode::Slice)
            modeBeforeArmMute_ = PadMode::Play;
        if (modeBeforeTrack_ == PadMode::Slice)
            modeBeforeTrack_ = PadMode::Play;
        heldSliceMask_ = 0;
        activeSlicePad_ = -1;
        post();
    }
    const int s = shell_.selectedTrack();
    if (s != postedSelection_)
    {
        postedSelection_ = s;
        heldSliceMask_ = 0;
        activeSlicePad_ = -1;
        perf_.setSelected(s);
    }
    clampSelectedSlice();
}

void PadModes::select(int track)
{
    shell_.selectTrack(track);
    sync();
}

void PadModes::silentSelect(int pad)
{
    if (pad < 0 || pad >= base::kPads)
        return;
    trackUsed_ = true;
    if (heldMode_ == PadMode::Track)
    {
        heldMode_ = PadMode::Play;
        heldSinceMs_ = -1.0;
    }
    if (trackDown_ && mode_ != modeBeforeTrack_)
    {
        mode_ = modeBeforeTrack_;
        post();
    }
    select(pad);
}

void PadModes::onModeKey(PadMode m)
{
    if (m == PadMode::Slice && mode_ != PadMode::Slice && selectedIsNoteTrack())
        return;                                                     // manual p.49
    armMuteMode_ = false;
    mode_ = (m == mode_ || m == PadMode::Play) ? PadMode::Play : m; // UI-104: the lit key turns its mode off
    if (mode_ != PadMode::Slice)
    {
        heldSliceMask_ = 0;
        activeSlicePad_ = -1;
    }
    clampSelectedSlice();
    if (muteDown_ && m != PadMode::Mute)
        modeBeforeMute_ = mode_; // another mode key while MUTE is held: the release keeps it
    if (trackDown_ && m != PadMode::Track)
        modeBeforeTrack_ = mode_; // another mode key while TRACK is held: the release keeps it
    post();
}

bool PadModes::modeKey(hal::Control key, bool pressed, double nowMs, bool shift)
{
    const PadMode m = modeOf(key);
    if (m == PadMode::Play)
        return false;
    if (m == PadMode::Mute)
    {
        onMuteKey(pressed, nowMs, shift);
        return true;
    }
    if (m == PadMode::Track)
    {
        onTrackKey(pressed, nowMs);
        return true;
    }
    if (! pressed)
    {
        if (heldMode_ == m)
        {
            heldMode_ = PadMode::Play; // let go before the hold time: no change
            heldSinceMs_ = -1.0;
        }
        return true;
    }
    if (holdMs_ > 0)
    {
        heldMode_ = m;
        heldSinceMs_ = nowMs;
    }
    else
        onModeKey(m);
    return true;
}

void PadModes::onMuteKey(bool pressed, double nowMs, bool shift)
{
    if (pressed)
    {
        if (muteDown_)
            return; // a repeated press without its release
        muteDown_ = true;
        soloUsed_ = false;
        muteShiftDown_ = shift;
        muteDownMs_ = nowMs;
        modeBeforeMute_ = mode_;
        if (holdMs_ > 0)
        {
            heldMode_ = PadMode::Mute;
            heldSinceMs_ = nowMs;
            post();
        }
        else if (! shift)
            onModeKey(PadMode::Mute);
        else
            post();
        return;
    }
    if (! muteDown_)
        return;
    muteDown_ = false;
    const bool wasShift = muteShiftDown_;
    muteShiftDown_ = false;
    if (heldMode_ == PadMode::Mute)
    {
        heldMode_ = PadMode::Play;
        heldSinceMs_ = -1.0;
    }
    if (soloUsed_)
        mode_ = modeBeforeMute_; // a solo / mute-others / arm-mute gesture, not a mode change
    else if (wasShift)
    {
        armMuteMode_ = ! armMuteMode_;
        if (armMuteMode_)
        {
            modeBeforeArmMute_ = modeBeforeMute_;
            mode_ = PadMode::Mute;
        }
        else if (mode_ == PadMode::Mute)
            mode_ = modeBeforeArmMute_;
    }
    post();
}

void PadModes::onTrackKey(bool pressed, double nowMs)
{
    if (pressed)
    {
        if (trackDown_)
            return;
        trackDown_ = true;
        trackUsed_ = false;
        modeBeforeTrack_ = mode_;
        if (holdMs_ > 0)
        {
            heldMode_ = PadMode::Track;
            heldSinceMs_ = nowMs;
        }
        return;
    }
    if (! trackDown_)
        return;
    trackDown_ = false;
    if (heldMode_ == PadMode::Track)
    {
        heldMode_ = PadMode::Play;
        heldSinceMs_ = -1.0;
    }
    if (trackUsed_)
    {
        trackUsed_ = false;
        mode_ = modeBeforeTrack_;
        if (mode_ != PadMode::Slice)
        {
            heldSliceMask_ = 0;
            activeSlicePad_ = -1;
        }
        post();
        sync();
        return;
    }
    if (holdMs_ <= 0)
        onModeKey(PadMode::Track);
}

void PadModes::tick(double nowMs)
{
    if (heldMode_ != PadMode::Play && nowMs - heldSinceMs_ >= holdMs_)
    {
        const auto m = heldMode_;
        heldMode_ = PadMode::Play;
        heldSinceMs_ = -1.0;
        onModeKey(m);
    }
    sync();
}

void PadModes::hit(int track, int pad, double nowMs)
{
    lastHit_[static_cast<std::size_t>(track & (base::kTracks - 1))] = nowMs;
    lastPadHit_[static_cast<std::size_t>(pad & (base::kPads - 1))] = nowMs;
    shell_.trackHit(track, nowMs);
}

void PadModes::pad(int pad, int velocity, bool pressed, double nowMs)
{
    if (pad < 0 || pad >= base::kPads)
        return;
    sync();
    if (! pressed)
    {
        if (heldSliceMask_ != 0)
        {
            heldSliceMask_ = static_cast<std::uint16_t>(heldSliceMask_ & ~(std::uint16_t{1} << pad));
            if (heldSliceMask_ == 0)
                activeSlicePad_ = -1;
            else if (activeSlicePad_ == pad)
                activeSlicePad_ = std::bit_width(heldSliceMask_) - 1;
        }
        perf_.padRelease(pad); // the engine releases what the press started
        return;
    }
    if (muteDown_)
    {
        solo(pad, nowMs);
        return;
    }
    switch (mode_)
    {
    case PadMode::Play:
    case PadMode::Track:
        select(pad); // pad n plays and selects track n
        if (isGlobalRackView(shell_))
        {
            // Global View (PR-B): explicit Rack = pad, never the focused rack.
            if (perf_.padPressForRack(pad, pad, static_cast<float>(velocity)) > 0)
                hit(pad, pad, nowMs);
        }
        else if (perf_.padPress(pad, velocity) > 0)
            hit(pad, pad, nowMs);
        break;
    case PadMode::Mute:
        if (armMuteMode_)
            armMute(pad);
        else if (isGlobalRackView(shell_))
            // Rack = pad on the rackBus(s, s) diagonal — the identity LampModel's rack lamps paint.
            perf_.toggleRackMute(pad, pad);
        else
            perf_.toggleMute(editScene(shell_, perf_.currentScene()), pad);
        break;
    case PadMode::Slice:
        if (isGlobalRackView(shell_))
        {
            // SSOT-P1-W9A: Global Rack View pads address explicit Rack = pad (never track slices).
            select(pad);
            if (perf_.padPressForRack(pad, pad, static_cast<float>(velocity)) > 0)
                hit(pad, pad, nowMs);
        }
        else
        {
            if (const int sl = perf_.sliceForPad(editScene(shell_, perf_.currentScene()), shell_.selectedTrack(), pad);
                sl >= 0)
            {
                selectedSlice_ = sl;
                heldSliceMask_ = static_cast<std::uint16_t>(heldSliceMask_ | (std::uint16_t{1} << pad));
                activeSlicePad_ = pad;
            }
            if (perf_.padPress(pad, velocity) > 0)
                hit(shell_.selectedTrack(), pad, nowMs);
        }
        break;
    case PadMode::Scale:
        if (isGlobalRackView(shell_))
        {
            // SSOT-P1-W9A: Global Rack View pads address explicit Rack = pad (never track scale notes).
            select(pad);
            if (perf_.padPressForRack(pad, pad, static_cast<float>(velocity)) > 0)
                hit(pad, pad, nowMs);
        }
        else if (perf_.padPress(pad, velocity) > 0)
            hit(shell_.selectedTrack(), pad, nowMs);
        break;
    }
}

void PadModes::solo(int pad, double nowMs)
{
    (void)nowMs;
    if (pad < 0 || pad >= base::kPads)
        return;
    soloUsed_ = true;
    if (heldMode_ == PadMode::Mute)
    {
        heldMode_ = PadMode::Play; // OVER 1sec: the held key no longer switches the mode
        heldSinceMs_ = -1.0;
    }
    if (isGlobalRackView(shell_))
        // Rack = pad on the rackBus(s, s) diagonal — the rack LampModel's solo lamps pulse.
        perf_.toggleRackSolo(pad, pad);
    else
        perf_.toggleSolo(editScene(shell_, perf_.currentScene()), pad);
}

void PadModes::muteOthers(int pad, double nowMs)
{
    (void)nowMs;
    if (pad < 0 || pad >= base::kPads)
        return;
    if (muteDown_)
    {
        soloUsed_ = true;
        if (heldMode_ == PadMode::Mute)
        {
            heldMode_ = PadMode::Play;
            heldSinceMs_ = -1.0;
        }
    }
    if (isGlobalRackView(shell_))
        perf_.muteOtherRacks(pad);
    else
        perf_.muteOthers(editScene(shell_, perf_.currentScene()), pad);
}

void PadModes::armMute(int pad)
{
    if (pad < 0 || pad >= base::kPads)
        return;
    if (muteDown_)
    {
        soloUsed_ = true;
        if (heldMode_ == PadMode::Mute)
        {
            heldMode_ = PadMode::Play;
            heldSinceMs_ = -1.0;
        }
    }
    if (isGlobalRackView(shell_))
        perf_.toggleArmRackMute(pad);
    else
        perf_.toggleArmTrackMute(editScene(shell_, perf_.currentScene()), pad);
}

void PadModes::pause(int pad, int velocity, double nowMs)
{
    (void)nowMs;
    sync();
    if (isGlobalRackView(shell_))
        perf_.padPressForRack(pad, pad, static_cast<float>(velocity)); // Global: choke explicit Rack = pad
    else
        perf_.padPress(pad, velocity); // with SHIFT held the engine pauses that track (A p.89); the release pairs it
}

void PadModes::audition(int pad, int velocity, double nowMs)
{
    if (pad < 0 || pad >= base::kPads)
        return;
    select(pad);
    if (isGlobalRackView(shell_))
    {
        if (perf_.padPressForRack(pad, pad, static_cast<float>(velocity)) > 0)
            hit(pad, pad, nowMs);
    }
    else if (perf_.padPress(pad, velocity) > 0)
        hit(pad, pad, nowMs);
}
} // namespace surface
