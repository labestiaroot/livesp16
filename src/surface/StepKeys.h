// The step keys, the BAR keys and the SCENE / PATTERN keys (plan §12.3; ported in behaviour from v1
// ui/input/scenes/ScenePatternKeys and ui/input/steps/StepController, spec SCN-011/020…027, SEQ-040, UI-153…155):
//
//   PATTERN          toggles PATTERN mode: the step keys show the current scene's 16 patterns in the scene colour
//                    (content dim, empty off, current full, pending blinking 2 Hz, SCN-022); a key selects that
//                    pattern — queued to PATTERN QUANTIZE while playing (SCN-020), the current one again cancels
//                    (SCN-021). PATTERN held + a pad clears that track's triggers (A p.23, a KeyChords row): the
//                    release then restores the mode the press found.
//   SHIFT + PATTERN  pattern-length mode (A p.89): BAR key n = n bars; step key k = (bars − 1) × 16 + k in the last
//                    bar of the current length, 4–64 (SCN-011; manual A p.83); PATTERN leaves.
//   step entry       no mode on and the screen does not take the step keys: a short press of step key n toggles a
//                    trigger of the selected track on step (bar × 16 + n) of the current pattern (SEQ-040). Holding the
//                    key and turning a knob writes a lock instead (the shell's UID-166); its release then does not
//                    toggle. The BAR keys choose the bar the step keys show (the shell's: ShellPort::shownBar).
//   precedence       a PATTERN / length mode owns the step and BAR keys even on a screen that takes them
//                    (SEQUENCE): the keys change patterns everywhere, as their lamps show.
//
// Message thread.
#pragma once

#include "base/Limits.h"
#include "domain/Performer.h"

#include <array>
#include <cstdint>

namespace surface
{
class ShellPort;
struct LampFrame;

enum class KeyMode : std::uint8_t
{
    Off,
    Pattern,
    Length,
    TrackLength
};

class StepKeys
{
public:
    static constexpr int kKeys = base::kPads; // step keys
    static constexpr int kBars = base::kStepsPerPattern / kKeys;

    StepKeys(domain::Performer& perf, ShellPort& shell) noexcept;

    void patternKey(bool pressed, bool shift);
    void exitMode() noexcept;
    void setSceneHeld(bool held) noexcept { sceneDown_ = held; }
    void setPatternHeld(bool held) noexcept { patternDown_ = held; }
    void padWhilePatternHeld() noexcept { patternUsed_ = true; }
    void selectScopedPattern(int pattern0);
    int editPatternFor(int scene, int track) const noexcept;
    void releaseHeldStep(int key) noexcept;
    void clearHeld() noexcept;
    void sync() noexcept;
    // A step key (1–16) press / release; true = the surface took it (a mode is on: nothing else may act on it).
    // `nowMs` < 0 (tests, synthetic clicks): no debounce; otherwise 10 ms switch debounce.
    bool stepKey(int key, bool pressed, bool sliceMode = false, int activeSlice = -1, double nowMs = -1e18);
    // A BAR key (1–4) press; true = taken.
    bool barKey(int bar);
    void knobTurned() noexcept
    {
        sync();
        if (heldMask_ != 0)
            lockedMask_ = static_cast<std::uint16_t>(lockedMask_ | heldMask_);
    }

    KeyMode mode() const noexcept { return mode_; }
    bool ownsStepKeys() const noexcept { return mode_ != KeyMode::Off || sceneDown_ || patternDown_; }
    bool sceneHeld() const noexcept { return sceneDown_; }
    bool patternHeld() const noexcept { return patternDown_; }
    int heldStep() const noexcept { return lastHeldStep_; }
    std::uint16_t heldMask() const noexcept { return heldMask_; }
    int shownBar() const; // 1–4, inside the pattern length
    int shownScene() const noexcept;

    // The step, SCENE / PATTERN and BAR key lamps (playStep: 0-based step of the current pattern, −1 = not playing).
    void lamps(LampFrame&, int playStep, double beatPhase, bool playing, bool sliceMode = false, int activeSlice = -1,
               double heardPpq = 0.0, double focusedTrackOriginPpq = 0.0) const noexcept;

private:
    void select(int scene, int pattern);
    int bars() const noexcept;

    domain::Performer& perf_;
    ShellPort& shell_;
    KeyMode mode_ = KeyMode::Off;
    KeyMode modeBeforePattern_ = KeyMode::Off;
    bool sceneDown_ = false;
    bool patternDown_ = false, patternUsed_ = false;
    int lastHeldStep_ = 0; // step entry: most-recent/active held step key (1–16), 0 = none
    int heldScene_ = -1;
    int heldTrack_ = -1;
    int heldPattern_ = -1;
    int trackLenAnchor_ = -1;
    int trackLenAnchorKey_ = 0;
    int trackLenScene_ = -1;
    int trackLenTrack_ = -1;
    int trackLenPattern_ = -1;
    std::uint16_t heldMask_ = 0;   // bit (key - 1): step keys currently held
    std::uint16_t addedMask_ = 0;  // bit (key - 1): press set/updated the trigger (do not clear on release)
    std::uint16_t lockedMask_ = 0; // bit (key - 1): lockable knob turned while held (do not clear on release)
    static constexpr double kDebounceMs = 10.0; // 8–12 ms switch debounce on real clocks; < 0 = test clock
    std::array<double, kKeys> lastChangeMs_{};  // last accepted press/release per step key
};
} // namespace surface
