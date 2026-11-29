// The computer keyboard → logical controls (03-ui/control-surface.md §2.3, UI-120…122): the default map of UI-120
// (US key positions), fixed pad velocity 100 with `ext.accent` held = 127 (UI-121), auto-repeat ignored for pads and
// buttons (UI-121), the text-popup mode where only Esc and Return keep their meaning (UI-122). Device-independent and
// toolkit-independent (keys are KeyCode values); the X11 and Wayland input readers feed it. Ported from v1
// platform/host/input/KeyMap (no longer a JUCE listener). The user's remapping (KEYBOARD MAP) plugs in through
// KeyResolver, implemented above the platform; pad hits reach the engine through the panel (QueuedPanel::inject).
//
// Details the spec leaves open (our choices):
//  - Option + ↑/↓ (fine) is sent as a Turn wrapped in Shift Press/Release (SHIFT + knob = fine, UI-111), because
//    ControlEvent has no fine flag; nothing is wrapped while Shift is physically held.
//  - The focused column (←/→, Control + 1…6) starts at 1 and stays within 1…6.
//  - ⌘S/⌘O/⌘N are menu-bar commands, not controls: unmapped here (⌘4 = PROJECT reaches SAVE / OPEN / CREATE NEW).
//  - `;` / `'` = ext.nudgeDown / ext.nudgeUp, held (SYN-005; UI-120 gives NUDGE no key).
//  - Typed text in the text mode is the window's (ui::Shell::typeText); ControlEvent has no Text kind.
#pragma once

#include "hal/Controls.h"

#include <array>
#include <cstdint>
#include <vector>

namespace platform::linux_desktop
{
// Printable keys are their lower-case ASCII code; the others:
enum KeyCode : int
{
    kKeyF1 = 0x10001, // … kKeyF1 + 11 = F12
    kKeyLeft = 0x10020, kKeyRight, kKeyUp, kKeyDown, kKeyReturn, kKeyEscape, kKeyHome, kKeyDelete, kKeyBackspace,
};
enum KeyModifier : unsigned { kModShift = 1, kModCtrl = 2, kModAlt = 4, kModCmd = 8 };

// The user's key map, implemented above the platform (controllers/). Message/UI thread.
class KeyResolver
{
public:
    virtual ~KeyResolver() = default;
    // True when the key was taken (a KEYBOARD MAP capture in progress).
    virtual bool offer(int code, unsigned mods) = 0;
    // The control for the key, given the default (hal::Control::Count = unmapped).
    virtual hal::Control resolve(int code, unsigned mods, hal::Control fallback) = 0;
};

// A plain key's control in the default map (UI-120; no modifiers), Control::Count = unmapped.
hal::Control defaultControl(int code) noexcept;

class KeyMap
{
public:
    // A key went down (repeat = auto-repeat) or up. Appends the logical events (pads carry their velocity).
    // Returns true when the key is mapped.
    bool key(int code, unsigned mods, bool down, bool repeat, std::int64_t timeNs, std::vector<hal::ControlEvent>& out);
    // The modifier state changed (Shift → `shift` Press/Release).
    void modifiers(unsigned mods, std::int64_t timeNs, std::vector<hal::ControlEvent>& out);
    // Releases every held key (focus lost).
    void releaseAll(std::int64_t timeNs, std::vector<hal::ControlEvent>& out);

    void setFixedVelocity(int v) noexcept { velocity_ = v < 1 ? 1 : (v > 127 ? 127 : v); }
    void setTextMode(bool on) noexcept { textMode_ = on; }
    int focusedColumn() const noexcept { return column_; }
    // The remap layer (UI-120 "all keys remappable"); null = the plain default map.
    void setResolver(KeyResolver* resolver) noexcept { resolver_ = resolver; }

private:
    struct Held
    {
        int code;
        hal::Control control;
    };
    void press(int code, hal::Control c, std::int16_t value, std::int64_t t, std::vector<hal::ControlEvent>& out);
    void turn(hal::Control c, int detents, bool fine, std::int64_t t, std::vector<hal::ControlEvent>& out);

    std::array<Held, 32> held_ {};
    int heldCount_ = 0;
    bool shift_ = false, accent_ = false, textMode_ = false;
    int velocity_ = 100, column_ = 1;
    KeyResolver* resolver_ = nullptr;
};
} // namespace platform::linux_desktop
