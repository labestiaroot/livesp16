// The pads and the pad-mode keys (plan §12.3; ported in behaviour from v1 ui/input/pads/PadController, spec
// PAD-001…007, TRK-041, UI-104):
//
//   mode keys  TRACK / MUTE / SLICE / SCALE are one-hot; the lit key pressed again turns its mode off; none lit = PLAY.
//              SLICE is refused while the selected track is a MIDI / AS-1 / PLUGIN track (manual p.49), and ends when
//              such a track becomes selected. PAD MODE SELECT RESPONSE OVER 1sec (`pads.modeSelectResponse`): a key
//              must be held that long before its mode changes; a shorter press does nothing (own choice, PAD-007).
//   PLAY       pad n plays track n and selects it          TRACK  the same, with its key lit: a fill across the
//                                                                 tracks with the strip's REPEAT stays on the track
//   MUTE       pad n toggles track n's mute (the MIXER's track.mute, undoable)
//   SLICE      the pads play the selected track's slices   SCALE  the selected track at the pad's degree
//              (the engine's NoteRouter maps them: the surface only posts the pad and its velocity)
//   MUTE held  the pads toggle SOLO (chord); the pads never sound meanwhile; when a pad was used, the release
//              restores the mode the press found, else the press works as a mode key press
//
// The chords (SHIFT + pad, MUTE + SHIFT + pad, PATTERN + pad) are KeyChords rows; InputRouter calls solo / muteOthers /
// pause / audition for them. Releases always go to the engine (it releases the note the press started). Message thread.
#pragma once

#include "base/Limits.h"
#include "domain/Performer.h"
#include "hal/Controls.h"

#include <array>
#include <cstdint>

namespace surface
{
class ShellPort;

class PadModes
{
public:
    PadModes(domain::Performer& perf, ShellPort& shell) noexcept;

    // 0 = IMMEDIATELY (a mode key switches on press); > 0 = the key must be held that long (OVER 1sec).
    void setModeHoldMs(double ms) noexcept;
    // A pad-mode key press / release; true = consumed (always, for the four keys).
    bool modeKey(hal::Control key, bool pressed, double nowMs, bool shift = false);
    // A pad press (velocity raw) or release in the current mode.
    void pad(int pad, int velocity, bool pressed, double nowMs);
    // Chord actions on a pad press.
    void solo(int pad, double nowMs);
    void muteOthers(int pad, double nowMs);
    void armMute(int pad);
    void pause(int pad, int velocity, double nowMs);    // SHIFT + pad: the engine pauses that track
    void audition(int pad, int velocity, double nowMs); // SHIFT + pad in SceneView: select and audition that track
    void usedWhileHeld() noexcept { soloUsed_ = true; } // a chord used a pad while MUTE was held
    // Once per UI frame: the held mode key's hold time; the selection made elsewhere (rotary, HOME) to the engine.
    void tick(double nowMs);
    void sync();
    void select(int track);
    void silentSelect(int pad);

    domain::PadMode mode() const noexcept { return mode_; }
    bool modeHoldActive() const noexcept
    {
        return heldMode_ != domain::PadMode::Play && heldSinceMs_ >= 0.0 && holdMs_ > 0.0;
    }
    domain::PadMode heldMode() const noexcept { return heldMode_; }
    float modeHoldProgress(double nowMs) const noexcept;
    bool muteHeld() const noexcept { return muteDown_; }
    bool trackHeld() const noexcept { return trackDown_; }
    bool armMuteMode() const noexcept { return armMuteMode_; }
    void setArmMuteMode(bool on) noexcept { armMuteMode_ = on; }
    void clearArmMuteMode() noexcept { armMuteMode_ = false; }
    bool toggleArmMuteMode() noexcept
    {
        armMuteMode_ = ! armMuteMode_;
        return armMuteMode_;
    }
    double muteHeldSinceMs() const noexcept { return muteDown_ ? muteDownMs_ : -1.0; }
    int selectedSlice() const noexcept;
    int activeSlice() const noexcept;
    std::uint16_t heldSliceMask() const noexcept { return heldSliceMask_; }
    // The track of pad `pad`'s lamp: SLICE / SCALE show the selected track on every pad.
    bool padsShowSelected() const noexcept
    {
        return ! muteDown_ && (mode_ == domain::PadMode::Slice || mode_ == domain::PadMode::Scale);
    }
    double lastTrackHitMs(int track) const noexcept
    {
        return lastHit_[static_cast<std::size_t>(track & (base::kTracks - 1))];
    }
    double lastPadHitMs(int pad) const noexcept
    {
        return lastPadHit_[static_cast<std::size_t>(pad & (base::kPads - 1))];
    }

private:
    void onModeKey(domain::PadMode m);
    void onMuteKey(bool pressed, double nowMs, bool shift);
    void onTrackKey(bool pressed, double nowMs);
    void post(); // the effective mode to the engine (MUTE while MUTE is held)
    bool selectedIsNoteTrack() const noexcept;
    void clampSelectedSlice() noexcept;
    void hit(int track, int pad, double nowMs);

    domain::Performer& perf_;
    ShellPort& shell_;
    domain::PadMode mode_ = domain::PadMode::Play;
    double holdMs_ = 0;
    domain::PadMode heldMode_ = domain::PadMode::Play; // the key held under OVER 1sec (Play = none)
    double heldSinceMs_ = -1;
    bool muteDown_ = false, soloUsed_ = false;
    bool muteShiftDown_ = false;
    bool armMuteMode_ = false;
    domain::PadMode modeBeforeMute_ = domain::PadMode::Play;
    domain::PadMode modeBeforeArmMute_ = domain::PadMode::Play;
    double muteDownMs_ = 0;
    bool trackDown_ = false, trackUsed_ = false;
    domain::PadMode modeBeforeTrack_ = domain::PadMode::Play;
    int postedSelection_ = -1;
    int selectedSlice_ = 0;
    std::uint16_t heldSliceMask_ = 0;
    int activeSlicePad_ = -1; // most recently pressed held pad (0–15) in SLICE mode, -1 = none
    std::array<double, base::kTracks> lastHit_{};
    std::array<double, base::kPads> lastPadHit_{};
};
} // namespace surface
