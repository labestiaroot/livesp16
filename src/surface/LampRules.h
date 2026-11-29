// Lamp and colour rules of the panel (plan §12.3; ported from v1 io/controllers/LampRules, spec 03-ui/control-surface.md
// Part 3, UI-150…161): the lamp states (off, on, dim, faint, blink 2 Hz / 6 Hz, flash, pulse), the fixed signal colours,
// the LED palette of the track colours, the brightness preference, and the per-group rules that turn transport, mode
// and sequence facts into lamp states. surface/LampModel fills a LampFrame with these rules once per UI frame; apply()
// resolves every lamp at `nowMs` and stages it on the hal::Panel.
//
// The pads follow one brightness ladder in every pad mode (padLamp, own-design over UI-151/152):
//   off      nothing to play (an empty track; SLICE: a pad without a slice)
//   faint    the track is silent: muted (the corrections list, A p.83: a muted pad is not lit as audible), or another
//            track is soloed — the smallest light that still shows
//   dim      audible, not selected (SLICE: a slice; SCALE: a note that is not a root)
//   on       the selected track (SCALE: a root note) in its full colour
//   pulse    a soloed track breathes between its level and full
//   flash    a hit jumps to full white and eases back to the state above within 1 s; a silent pad never flashes
//
// Device-independent and allocation-free; resolve() is a few multiplies per lamp. Message thread.
#pragma once

#include "hal/Controls.h"

#include <array>
#include <cstdint>
#include <span>

namespace hal
{
class Panel;
}

namespace surface
{
// Level: a steady `level`. Pulse: breathes between `level` and full over kPulseMs, in phase for every lamp.
enum class LampMode : std::uint8_t { Off, On, Dim, BlinkSlow, BlinkFast, Flash, Faint, Level, Pulse };

struct LampState
{
    LampMode mode = LampMode::Off;
    std::uint32_t rgb = 0xFFFFFF;   // 0xRRGGBB (mono lamps: any non-zero colour = lit)
    double sinceMs = 0;             // flash start; blink phase origin
    std::uint8_t level = 255;       // Level: the level; Pulse: the lowest level; Flash: the level it settles at
    LampMode settle = LampMode::On; // Flash: the state it fades back to
    bool operator== (const LampState&) const noexcept = default;
};

struct LampOutput
{
    std::uint32_t rgb = 0;
    std::uint8_t level = 0; // 0 = off … 255 = full
};

enum class LampBrightness : std::uint8_t { Normal, Dimmed1, Dimmed2, Dimmed3 }; // UI-159 (`lamps.brightness`)

namespace lampcolour // UI-160 fixed signal colours (own values; the reference's were not recovered)
{
inline constexpr std::uint32_t white = 0xFFFFFF, blue = 0x2050FF, red = 0xFF1E28, green = 0x28F03C, amber = 0xFFB020;
}

// The RGB LEDs of the 16 track colours (v1 ui/theme kLedColours): fully saturated and hand-spaced, in the track
// colours' order (red → orange → yellow → green → cyan → blue → violet → pink); the screen's pastel track colours
// wash out to near-white on the LEDs.
inline constexpr std::array<std::uint32_t, 16> kLedColours = {
    0xFF0000, 0xFF3000, 0xFF7000, 0xFFC000, 0x80FF00, 0x00FF00, 0x00FF50, 0x00FFB0,
    0x00C0FF, 0x0070FF, 0x0000FF, 0x5000FF, 0xA000FF, 0xFF00FF, 0xFF0080, 0xFF80A0};
constexpr std::uint32_t ledColour(int colourIndex) noexcept
{
    return kLedColours[static_cast<std::size_t>(colourIndex) % kLedColours.size()];
}

inline constexpr double kBlinkSlowHz = 2.0, kBlinkFastHz = 6.0; // UI-150
inline constexpr double kFlashMs = 1000.0;                      // UI-151: back to the base colour in about 1 s
inline constexpr double kPulseMs = 1500.0;                      // a soloed pad's breath (own)
inline constexpr std::uint8_t kDimLevel = 90;                   // "dim" ≈ 35 % (own)
inline constexpr std::uint8_t kFaintLevel = 6;                  // the smallest light that still shows (v1 feedback)
inline constexpr std::uint8_t kPulseSelectedLevel = 170;        // a selected soloed pad breathes near full (own)

LampOutput resolve(const LampState&, double nowMs, LampBrightness = LampBrightness::Normal) noexcept;

// One state per control (only controls with a lamp are sent).
struct LampFrame
{
    std::array<LampState, hal::kControlCount> lamps {};
    LampState& operator[] (hal::Control c) noexcept { return lamps[static_cast<std::size_t>(c)]; }
    const LampState& operator[] (hal::Control c) const noexcept { return lamps[static_cast<std::size_t>(c)]; }
};

// Resolves every lamp control and stages it on the panel, then commitLamps().
void apply(const LampFrame&, double nowMs, LampBrightness, hal::Panel&);

// ---- rules ----

enum class LampPadMode : std::uint8_t { Play, Track, Mute, Slice, Scale, Solo }; // Solo: MUTE held
enum class StripMode : std::uint8_t { Pitch, Repeat, User1, User2 };

// UI-156: pad-mode keys white while on; REC red while armed, blinking during the pre-count; PLAY green while running,
// blinking while paused; SCENE / PATTERN white while on; HOLD lit; ACTIVE red; strip MODE indicators one-hot; OVER.
struct ModeLamps
{
    LampPadMode padMode = LampPadMode::Play;
    double muteHeldSinceMs = -1; // MUTE held (solo): the key blinks fast from then; < 0 = not held
    bool recArmed = false, recWaiting = false, playing = false, paused = false;
    bool sceneMode = false, patternMode = false, hold = false, afsActive = false, over = false;
    StripMode stripMode = StripMode::Pitch;
};
void modeLamps(const ModeLamps&, LampFrame&) noexcept;

// UI-157: the 8 strip LEDs (bottom → top), bit i = LED i: the mask the engine and the screens use too
// (domain::Performer::stripLeds, model::ribbon::ledMask: the touched position, the held one under HOLD).
void stripLamps(std::uint8_t mask, LampFrame&) noexcept;

// UI-151/152: one pad by the ladder above.
struct PadLamp
{
    bool hasContent = false;
    std::uint32_t rgb = 0;
    double lastHitMs = -1e12; // ≤ −1e11 = never
    bool selected = false;
    bool muted = false;
    bool inSlices = true; // SLICE: the pad holds a slice of the selected track
    bool root = true;     // SCALE: a root note
    bool soloed = false;
    bool anySolo = false;
};
LampState padLamp(LampPadMode, const PadLamp&) noexcept;

// UI-153: the step keys of the shown bar on the selected track (step entry). trig per step: 0 none, 1 FULL, 2 HALF,
// 3 PARAM; playStep = 1…16 within the shown bar while playing, else 0 (white).
void sequenceStepLamps(std::span<const std::uint8_t, 16> trig, std::uint32_t trackRgb, int playStep,
                       LampFrame&) noexcept;
void sequenceStepLamps(std::span<const std::uint8_t, 16> trig, std::span<const std::uint32_t, 16> rgb,
                       std::uint16_t blinkMask, int playStep, LampFrame&) noexcept;
// UI-154/161: PATTERN mode (the current scene's patterns) and SCENE mode (scenes): one state per key.
enum class SlotState : std::uint8_t { Empty, Recorded, Current, Pending };
void slotStepLamps(std::span<const SlotState, 16> slots, std::span<const std::uint32_t, 16> rgb,
                   LampFrame&) noexcept;
// UI-154 pattern-length mode: every step key white, BAR keys 1…bars blue.
void lengthModeLamps(int bars, LampFrame&) noexcept;
// UI-155: BAR keys lit inside the pattern length, the shown bar brighter; the position lamp shows the playing bar and
// pulses on the beat (beatPhase 0…1, on for the first half).
void barLamps(int lengthBars, int shownBar, int playingBar, bool playing, double beatPhase, LampFrame&) noexcept;
} // namespace surface
