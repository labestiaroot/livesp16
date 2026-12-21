// The logical control vocabulary (ported from v1 io/controllers/ControlSurface.h + ControlNames.cpp, spec
// 03-ui/control-surface.md §2.1). Every input device — the unit's panel, the touch strip, the computer keyboard, MIDI
// controllers through profiles, the on-screen virtual panel — produces events in this one vocabulary; screens never
// know which device produced an event. The table below is the single source of truth: the enum, the spec names
// ("pad.1", "enc.3", "ext.undo"), the kind, the lamp and the value range all come from it.
//
// Columns: enum name, spec name, kind, lamp, largest value (0 = unbounded / n.a.), one-hot lamp group (1 = pad modes,
// 2 = strip mode indicators), part of the unit's reference set (false = extension controls a keyboard or MIDI
// controller may offer).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace hal
{
enum class ControlKind : std::uint8_t
{
    Pad,      // velocity pad + pressure: Press (velocity) / Pressure / Release
    Button,   // Press / Release
    Encoder,  // Turn (signed detents)
    Absolute, // Value 0…1023
    Strip,    // Touch (contact, position) / Value (move) / Release; position 0…127
    Screen,   // the touch screen (TouchInput); listed so lamps/names stay complete
    LampOnly, // produces no events
};

enum class LampKind : std::uint8_t
{
    None,
    Mono,
    Rgb,
};

// clang-format off
#define APP_HAL_CONTROLS(X) \
    X(Pad1, "pad.1", Pad, Rgb, 127, 0, true) \
    X(Pad2, "pad.2", Pad, Rgb, 127, 0, true) \
    X(Pad3, "pad.3", Pad, Rgb, 127, 0, true) \
    X(Pad4, "pad.4", Pad, Rgb, 127, 0, true) \
    X(Pad5, "pad.5", Pad, Rgb, 127, 0, true) \
    X(Pad6, "pad.6", Pad, Rgb, 127, 0, true) \
    X(Pad7, "pad.7", Pad, Rgb, 127, 0, true) \
    X(Pad8, "pad.8", Pad, Rgb, 127, 0, true) \
    X(Pad9, "pad.9", Pad, Rgb, 127, 0, true) \
    X(Pad10, "pad.10", Pad, Rgb, 127, 0, true) \
    X(Pad11, "pad.11", Pad, Rgb, 127, 0, true) \
    X(Pad12, "pad.12", Pad, Rgb, 127, 0, true) \
    X(Pad13, "pad.13", Pad, Rgb, 127, 0, true) \
    X(Pad14, "pad.14", Pad, Rgb, 127, 0, true) \
    X(Pad15, "pad.15", Pad, Rgb, 127, 0, true) \
    X(Pad16, "pad.16", Pad, Rgb, 127, 0, true) \
    X(Step1, "step.1", Button, Rgb, 0, 0, true) \
    X(Step2, "step.2", Button, Rgb, 0, 0, true) \
    X(Step3, "step.3", Button, Rgb, 0, 0, true) \
    X(Step4, "step.4", Button, Rgb, 0, 0, true) \
    X(Step5, "step.5", Button, Rgb, 0, 0, true) \
    X(Step6, "step.6", Button, Rgb, 0, 0, true) \
    X(Step7, "step.7", Button, Rgb, 0, 0, true) \
    X(Step8, "step.8", Button, Rgb, 0, 0, true) \
    X(Step9, "step.9", Button, Rgb, 0, 0, true) \
    X(Step10, "step.10", Button, Rgb, 0, 0, true) \
    X(Step11, "step.11", Button, Rgb, 0, 0, true) \
    X(Step12, "step.12", Button, Rgb, 0, 0, true) \
    X(Step13, "step.13", Button, Rgb, 0, 0, true) \
    X(Step14, "step.14", Button, Rgb, 0, 0, true) \
    X(Step15, "step.15", Button, Rgb, 0, 0, true) \
    X(Step16, "step.16", Button, Rgb, 0, 0, true) \
    X(Bar1, "bar.1", Button, Mono, 0, 0, true) \
    X(Bar2, "bar.2", Button, Mono, 0, 0, true) \
    X(Bar3, "bar.3", Button, Mono, 0, 0, true) \
    X(Bar4, "bar.4", Button, Mono, 0, 0, true) \
    X(PadModeTrack, "padmode.track", Button, Mono, 0, 1, true) \
    X(PadModeMute, "padmode.mute", Button, Mono, 0, 1, true) \
    X(PadModeSlice, "padmode.slice", Button, Mono, 0, 1, true) \
    X(PadModeScale, "padmode.scale", Button, Mono, 0, 1, true) \
    X(Scene, "scene", Button, Mono, 0, 0, true) \
    X(Pattern, "pattern", Button, Mono, 0, 0, true) \
    X(Knob1, "enc.1", Encoder, None, 0, 0, true) \
    X(Knob2, "enc.2", Encoder, None, 0, 0, true) \
    X(Knob3, "enc.3", Encoder, None, 0, 0, true) \
    X(Knob4, "enc.4", Encoder, None, 0, 0, true) \
    X(Knob5, "enc.5", Encoder, None, 0, 0, true) \
    X(Knob6, "enc.6", Encoder, None, 0, 0, true) \
    X(Selector, "sel", Encoder, None, 0, 0, true) \
    X(SelectorPush, "sel.push", Button, None, 0, 0, true) \
    X(Play, "play", Button, Mono, 0, 0, true) \
    X(Stop, "stop", Button, Mono, 0, 0, true) \
    X(Rec, "rec", Button, Mono, 0, 0, true) \
    X(Shift, "shift", Button, None, 0, 0, true) \
    X(Back, "back", Button, None, 0, 0, true) \
    X(Home, "home", Button, None, 0, 0, true) \
    X(UsbStop, "usb.stop", Button, None, 0, 0, true) \
    X(Power, "power", Button, None, 0, 0, true) \
    X(StripMode, "strip.mode", Button, None, 0, 0, true) \
    X(StripHold, "strip.hold", Button, Mono, 0, 0, true) \
    X(AfsActive, "afs.active", Button, Mono, 0, 0, true) \
    X(AfsDrive, "afs.drive", Absolute, None, 1023, 0, true) \
    X(AfsCutoff, "afs.cutoff", Absolute, None, 1023, 0, true) \
    X(AfsResonance, "afs.resonance", Absolute, None, 1023, 0, true) \
    X(AfsHpCutoff, "afs.hpCutoff", Absolute, None, 1023, 0, true) \
    X(MainVolume, "main.volume", Absolute, None, 1023, 0, true) \
    X(Strip, "strip", Strip, None, 127, 0, true) \
    X(Screen, "screen", Screen, None, 2, 0, true) \
    X(StripLed1, "strip.led.1", LampOnly, Mono, 0, 0, true) \
    X(StripLed2, "strip.led.2", LampOnly, Mono, 0, 0, true) \
    X(StripLed3, "strip.led.3", LampOnly, Mono, 0, 0, true) \
    X(StripLed4, "strip.led.4", LampOnly, Mono, 0, 0, true) \
    X(StripLed5, "strip.led.5", LampOnly, Mono, 0, 0, true) \
    X(StripLed6, "strip.led.6", LampOnly, Mono, 0, 0, true) \
    X(StripLed7, "strip.led.7", LampOnly, Mono, 0, 0, true) \
    X(StripLed8, "strip.led.8", LampOnly, Mono, 0, 0, true) \
    X(StripModePitch, "strip.mode.pitch", LampOnly, Mono, 0, 2, true) \
    X(StripModeRepeat, "strip.mode.repeat", LampOnly, Mono, 0, 2, true) \
    X(StripModeUser1, "strip.mode.user1", LampOnly, Mono, 0, 2, true) \
    X(StripModeUser2, "strip.mode.user2", LampOnly, Mono, 0, 2, true) \
    X(AfsOver, "afs.over", LampOnly, Mono, 0, 0, true) \
    X(BarPosition1, "bar.position.1", LampOnly, Mono, 0, 0, true) \
    X(BarPosition2, "bar.position.2", LampOnly, Mono, 0, 0, true) \
    X(BarPosition3, "bar.position.3", LampOnly, Mono, 0, 0, true) \
    X(BarPosition4, "bar.position.4", LampOnly, Mono, 0, 0, true) \
    X(ExtCopy, "ext.copy", Button, None, 0, 0, false) \
    X(ExtPaste, "ext.paste", Button, None, 0, 0, false) \
    X(ExtClear, "ext.clear", Button, None, 0, 0, false) \
    X(ExtUndo, "ext.undo", Button, None, 0, 0, false) \
    X(ExtRedo, "ext.redo", Button, None, 0, 0, false) \
    X(ExtCue, "ext.cue", Button, None, 0, 0, false) \
    X(ExtErase, "ext.erase", Button, None, 0, 0, false) \
    X(ExtTap, "ext.tap", Button, None, 0, 0, false) \
    X(ExtNudgeDown, "ext.nudgeDown", Button, None, 0, 0, false) \
    X(ExtNudgeUp, "ext.nudgeUp", Button, None, 0, 0, false) \
    X(ExtAccent, "ext.accent", Button, None, 0, 0, false) \
    X(ExtMixer, "ext.mixer", Button, None, 0, 0, false) \
    X(ExtBrowse, "ext.browse", Button, None, 0, 0, false) \
    X(ExtUtility, "ext.utility", Button, None, 0, 0, false) \
    X(ExtProject, "ext.project", Button, None, 0, 0, false) \
// clang-format on

enum class Control : std::uint16_t
{
#define APP_X(e, name, kind, lamp, max, group, ref) e,
    APP_HAL_CONTROLS(APP_X)
#undef APP_X
    Count
};

inline constexpr std::size_t kControlCount = static_cast<std::size_t>(Control::Count);

struct ControlInfo
{
    std::string_view name;
    ControlKind kind;
    LampKind lamp;
    std::int16_t maxValue;
    std::uint8_t group;
    bool reference;
};

inline constexpr std::array<ControlInfo, kControlCount> kControls {{
#define APP_X(e, name, kind, lamp, max, group, ref) {name, ControlKind::kind, LampKind::lamp, max, group, ref},
    APP_HAL_CONTROLS(APP_X)
#undef APP_X
}};

inline constexpr ControlInfo kInvalidControl{"", ControlKind::LampOnly, LampKind::None, 0, 0, false};

constexpr const ControlInfo& info(Control c) noexcept
{
    const auto idx = static_cast<std::size_t>(c);
    return idx < kControlCount ? kControls[idx] : kInvalidControl;
}
constexpr std::string_view nameOf(Control c) noexcept { return info(c).name; }

constexpr std::optional<Control> controlFromName(std::string_view name) noexcept
{
    for (std::size_t i = 0; i < kControlCount; ++i)
        if (kControls[i].name == name)
            return static_cast<Control>(i);
    return std::nullopt;
}

// Groups addressed by 1-based number.
constexpr Control pad(int n) noexcept { return static_cast<Control>(static_cast<int>(Control::Pad1) + n - 1); }
constexpr Control step(int n) noexcept { return static_cast<Control>(static_cast<int>(Control::Step1) + n - 1); }
constexpr Control knob(int n) noexcept { return static_cast<Control>(static_cast<int>(Control::Knob1) + n - 1); }
constexpr bool isPad(Control c) noexcept { return c >= Control::Pad1 && c <= Control::Pad16; }
constexpr bool isStep(Control c) noexcept { return c >= Control::Step1 && c <= Control::Step16; }
constexpr bool isKnob(Control c) noexcept { return c >= Control::Knob1 && c <= Control::Knob6; }
// 1-based index within its group (pad.5 → 5), 0 for single controls.
constexpr int indexOf(Control c) noexcept
{
    return isPad(c)    ? static_cast<int>(c) - static_cast<int>(Control::Pad1) + 1
         : isStep(c)   ? static_cast<int>(c) - static_cast<int>(Control::Step1) + 1
         : isKnob(c)   ? static_cast<int>(c) - static_cast<int>(Control::Knob1) + 1
                       : 0;
}

// An input event in the control vocabulary.
struct ControlEvent
{
    enum class Kind : std::uint8_t
    {
        Press,
        Release,
        Turn,
        Value,
        Touch,
        Pressure,
    };
    Kind kind = Kind::Press;
    Control control = Control::Count;
    std::int16_t value = 0;   // velocity, detents, absolute value, strip position
    std::uint8_t source = 0;  // ControlSource below
    std::int64_t timeNs = 0;  // monotonic
    std::int16_t x = 0, y = 0; // Touch on Control::Screen: the logical 800 × 480 point (UI-110)
};

enum ControlSource : std::uint8_t
{
    kSourcePanel = 0,
    kSourceKeyboard = 1,
    kSourceVirtual = 2,
    kSourceStrip = 3,
    kSourceScript = 4,
    kSourceMidi = 16, // + port slot
};

constexpr std::string_view kindName(ControlEvent::Kind k) noexcept
{
    constexpr std::array<std::string_view, 6> names{"press", "release", "turn", "value", "touch", "pressure"};
    const auto idx = static_cast<std::size_t>(k);
    return idx < names.size() ? names[idx] : std::string_view{""};
}
} // namespace hal
