// Physical input (plan §12.3, §13): the touch screen, the panel (pads, keys, encoders, absolute knobs — on the
// desktop: keyboard, mouse wheel and the virtual panel), and the touch strip. Devices own their reader threads and
// hand events over through lock-free queues; pop() is called on the UI thread. Pad hits additionally go straight to
// the engine through TriggerSink from the reader thread (the < 1 ms latency path of plan §7.3).
#pragma once

#include "base/Result.h"
#include "base/Types.h"
#include "hal/Controls.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace hal
{
struct TouchEvent
{
    enum class Kind : std::uint8_t
    {
        Down,
        Move,
        Up,
    };
    Kind kind = Kind::Down;
    int x = 0, y = 0;     // logical screen coordinates (800 × 480 space)
    int finger = 0;
    std::int64_t timeNs = 0;
};

struct TouchCalibration
{
    // Affine map raw → logical: x' = a·x + b·y + c, y' = d·x + e·y + f.
    float a = 1, b = 0, c = 0, d = 0, e = 1, f = 0;
};

class TouchInput
{
public:
    virtual ~TouchInput() = default;
    virtual bool pop(TouchEvent& out) noexcept = 0; // [ui]
    virtual void setCalibration(const TouchCalibration&) {}
    // The raw → logical map in use (TOUCH PANEL CALIBRATION corrects it); none = this touch input has none. [ui]
    virtual std::optional<TouchCalibration> calibration() const { return std::nullopt; }
};

// Pad hits for the engine, called from an input reader thread. [reader thread, real-time safe]
class TriggerSink
{
public:
    virtual ~TriggerSink() = default;
    virtual void padHit(base::PadIndex pad, int velocity, std::int64_t timeNs) noexcept = 0;
    virtual void padRelease(base::PadIndex pad, std::int64_t timeNs) noexcept = 0;
};

struct Rgb
{
    std::uint8_t r = 0, g = 0, b = 0;
    bool operator== (const Rgb&) const noexcept = default;
};

struct PanelCaps
{
    bool padPressure = false;  // pads report pressure after the hit
    bool lamps = false;
    bool absoluteKnobs = false; // AFS knobs, MAIN VOLUME
    bool hardMute = false;
};

class Panel
{
public:
    virtual ~Panel() = default;
    virtual PanelCaps caps() const noexcept = 0;
    // Starts the device's reader thread. `triggers` may be null (no engine yet). [message]
    virtual base::Result<void> start(TriggerSink* triggers) = 0;
    virtual void stop() = 0;
    virtual bool pop(ControlEvent& out) noexcept = 0; // [ui]
    // Lamps are staged with setLamp and sent together by commitLamps. [ui]
    virtual void setLamp(Control, Rgb, std::uint8_t /*level*/) noexcept {}
    virtual void commitLamps() noexcept {}
    // Mutes the analog outputs in hardware (the unit) at once. [any]
    virtual void hardMute(bool /*on*/) noexcept {}
    // Bypass velocity peak-hold when pad velocity is Fixed or Velocity Off (0-frame hit latency). [ui]
    virtual void setFixedVelocity(bool /*fixed*/) noexcept {}
};

struct StripEvent
{
    bool contact = false;
    std::uint8_t position = 0; // 0…127
    std::int64_t timeNs = 0;
};

class Strip
{
public:
    virtual ~Strip() = default;
    virtual base::Result<void> start() = 0;
    virtual void stop() = 0;
    virtual bool pop(StripEvent& out) noexcept = 0; // [ui]
    virtual void setLeds(std::uint8_t /*mask*/) noexcept {}
};
// The computer keyboard's remappable bindings (KEYBOARD MAP, UI-120…122), on a platform with a keyboard
// (Platform::keyBindings). Message / UI thread.
class KeyBindings
{
public:
    struct Row
    {
        Control control = Control::Count;
        std::string key;      // the key's name ("Z", "F1", "SPACE"); "—" = none (its key was given to another)
        bool changed = false; // not the default
    };
    virtual ~KeyBindings() = default;
    // One row per control that has a default key, in the controls' order.
    virtual std::vector<Row> rows() const = 0;
    // The next key pressed is bound to `c` (Esc cancels; reserved keys are refused and the capture goes on). False
    // when `c` has no row.
    virtual bool capture(Control c) = 0;
    virtual void cancelCapture() = 0;
    virtual Control capturing() const = 0; // Control::Count = no capture
    virtual void reset(Control c) = 0;     // back to its default key
    // The overrides as one line of text (the preferences) and back; restore() replaces them all.
    virtual std::string save() const = 0;
    virtual void restore(std::string_view text) = 0;
    virtual std::uint64_t revision() const noexcept = 0; // moves on every change of the bindings
};
} // namespace hal
