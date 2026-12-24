// Lamp rules (ported from v1 io/controllers/LampRules.cpp). See LampRules.h.
#include "surface/LampRules.h"

#include "hal/Input.h"

#include <algorithm>
#include <cmath>

namespace surface
{
namespace
{
using hal::Control;

constexpr int brightnessScale(LampBrightness b) noexcept // UI-159, out of 255
{
    switch (b)
    {
    case LampBrightness::Normal:
        return 255;
    case LampBrightness::Dimmed1:
        return 128;
    case LampBrightness::Dimmed2:
        return 84;
    case LampBrightness::Dimmed3:
        return 64;
    }
    return 255;
}

std::uint32_t blend(std::uint32_t from, std::uint32_t to, double t) noexcept // t 0 = from, 1 = to
{
    std::uint32_t out = 0;
    for (int shift = 0; shift <= 16; shift += 8) // lint-ok: the RGB byte shifts
    {
        const double a = (from >> shift) & 0xFF, b = (to >> shift) & 0xFF;
        out |= static_cast<std::uint32_t>(std::lround(a + (b - a) * t)) << shift;
    }
    return out;
}

bool blinkOn(double nowMs, double sinceMs, double hz) noexcept
{
    const double periodMs = 1000.0 / hz;
    return std::fmod(std::max(0.0, nowMs - sinceMs), periodMs) < periodMs * 0.5;
}

double pulse(double nowMs) noexcept // 0 … 1 … 0 over kPulseMs, the same phase for every lamp
{
    constexpr double kTwoPi = 6.283185307179586;
    return 0.5 - 0.5 * std::cos(kTwoPi * std::fmod(std::max(0.0, nowMs), kPulseMs) / kPulseMs);
}

int steadyLevel(const LampState& s, double nowMs) noexcept // every state but Flash, unscaled
{
    switch (s.mode)
    {
    case LampMode::Off:
        return 0;
    case LampMode::On:
        return 255;
    case LampMode::Dim:
        return kDimLevel;
    case LampMode::Faint:
        return kFaintLevel;
    case LampMode::Level:
        return s.level;
    case LampMode::Pulse:
        return static_cast<int>(std::lround(s.level + (255 - s.level) * pulse(nowMs)));
    case LampMode::BlinkSlow:
        return blinkOn(nowMs, s.sinceMs, kBlinkSlowHz) ? 255 : 0;
    case LampMode::BlinkFast:
        return blinkOn(nowMs, s.sinceMs, kBlinkFastHz) ? 255 : 0;
    case LampMode::Flash:
        break;
    }
    return 255;
}

LampState on(std::uint32_t rgb) noexcept
{
    return {LampMode::On, rgb, 0};
}
LampState dim(std::uint32_t rgb) noexcept
{
    return {LampMode::Dim, rgb, 0};
}
LampState faint(std::uint32_t rgb) noexcept
{
    return {LampMode::Faint, rgb, 0};
}
LampState lit(bool b, std::uint32_t rgb) noexcept
{
    return b ? on(rgb) : LampState{};
}

constexpr Control kModeKeys[] = {Control::PadModeTrack, Control::PadModeMute, Control::PadModeSlice,
                                 Control::PadModeScale};
constexpr Control kBarKeys[] = {Control::Bar1, Control::Bar2, Control::Bar3, Control::Bar4};
constexpr Control kBarPosition[] = {Control::BarPosition1, Control::BarPosition2, Control::BarPosition3,
                                    Control::BarPosition4};
constexpr int kStripLeds = 8;
} // namespace

LampOutput resolve(const LampState& s, double nowMs, LampBrightness b) noexcept
{
    int level = 0;
    std::uint32_t rgb = s.rgb;
    LampMode shape = s.mode; // Faint keeps at least 1 under the brightness preference
    if (s.mode == LampMode::Flash)
    {
        // Full white at the hit, eased back to the settle state: (1 − t)⁴ of the hit's light is left.
        const double t = std::clamp((nowMs - s.sinceMs) / kFlashMs, 0.0, 1.0);
        const double e = (1.0 - t) * (1.0 - t) * (1.0 - t) * (1.0 - t);
        const LampState base{s.settle == LampMode::Flash ? LampMode::On : s.settle, s.rgb, s.sinceMs, s.level};
        const int settled = s.rgb == 0 ? 0 : steadyLevel(base, nowMs);
        rgb = blend(s.rgb, lampcolour::white, e);
        level = static_cast<int>(std::lround(settled + (255 - settled) * e));
        shape = e > 0.0 ? LampMode::On : base.mode;
    }
    else
        level = steadyLevel(s, nowMs);
    if (rgb == 0)
        level = 0;
    level = shape == LampMode::Faint && level > 0 ? std::max(1, level * brightnessScale(b) / 255)
                                                  : level * brightnessScale(b) / 255;
    return {level == 0 ? 0u : rgb, static_cast<std::uint8_t>(level)};
}

void apply(const LampFrame& frame, double nowMs, LampBrightness b, hal::Panel& panel)
{
    for (std::size_t i = 0; i < hal::kControlCount; ++i)
    {
        const auto c = static_cast<Control>(i);
        if (hal::info(c).lamp == hal::LampKind::None)
            continue;
        const auto out = resolve(frame.lamps[i], nowMs, b);
        // Defensive hardware clamp: subucom_spi0.1 TX[1..96] takes 0..74 (0x4A); never stage more.
        const std::uint8_t level = out.level > kHardwareRgbMax ? kHardwareRgbMax : out.level;
        panel.setLamp(c,
                      hal::Rgb{static_cast<std::uint8_t>(out.rgb >> 16), static_cast<std::uint8_t>(out.rgb >> 8),
                               static_cast<std::uint8_t>(out.rgb)},
                      level);
    }
    panel.commitLamps();
}

void modeLamps(const ModeLamps& m, LampFrame& f) noexcept
{
    for (int i = 0; i < 4; ++i)
        f[kModeKeys[i]] = lit(static_cast<int>(m.padMode) == i + 1, lampcolour::white);
    if (m.muteHeldSinceMs >= 0) // MUTE held: solo, the key blinks fast
        f[Control::PadModeMute] = {LampMode::BlinkFast, lampcolour::white, m.muteHeldSinceMs};
    const LampState recBlink{LampMode::BlinkSlow, lampcolour::red, 0},
        playBlink{LampMode::BlinkSlow, lampcolour::green, 0};
    f[Control::Rec] = m.recWaiting ? recBlink : lit(m.recArmed, lampcolour::red);
    f[Control::Play] = m.paused ? playBlink : lit(m.playing, lampcolour::green);
    f[Control::Stop] = {};
    f[Control::Scene] = lit(m.sceneMode, lampcolour::white);
    f[Control::Pattern] = lit(m.patternMode, lampcolour::white);
    f[Control::StripHold] = lit(m.hold, lampcolour::white);
    f[Control::AfsActive] = lit(m.afsActive, lampcolour::red);
    f[Control::AfsOver] = lit(m.over, lampcolour::amber);
    const Control modes[] = {Control::StripModePitch, Control::StripModeRepeat, Control::StripModeUser1,
                             Control::StripModeUser2};
    for (int i = 0; i < 4; ++i)
        f[modes[i]] = lit(static_cast<int>(m.stripMode) == i, lampcolour::white);
    if (m.stripMode == StripMode::Scratch)
        f[Control::StripModePitch] = {LampMode::BlinkFast, lampcolour::white, 0};
}

void stripLamps(std::uint8_t mask, LampFrame& f) noexcept
{
    for (int i = 0; i < kStripLeds; ++i)
        f[static_cast<Control>(static_cast<int>(Control::StripLed1) + i)] =
            lit((mask >> i & 1u) != 0, lampcolour::white);
}

LampState padLamp(LampPadMode mode, const PadLamp& p) noexcept
{
    // SLICE: a pad without a slice is dark; SCALE shows the selected track's layout whatever it holds. An empty track
    // lights like any other, so its mute shows on the pad too.
    if (mode == LampPadMode::Slice && ! p.inSlices)
        return {};
    // Silent, no hit flash. Muted: off, unless MUTE LED BRIGHTNESS gives it a steady level (selected or hit alike) and
    // no track is soloed; silenced only by another track's solo: the smallest light. Under a solo a muted pad stays
    // dark whatever the setting, or FAINT would make a mute toggle there change neither the light nor the sound.
    if (p.muted && (p.mutedLevel == 0 || p.anySolo))
        return {};
    if (p.muted && p.mutedLevel <= kFaintLevel) // FAINT: the light of a pad a solo silences
        return faint(p.rgb);
    if (p.muted)
        return {LampMode::Level, p.rgb, 0, p.mutedLevel};
    if (p.effectiveMuted)
        return faint(p.rgb);
    LampState base;
    switch (mode)
    {
    case LampPadMode::Play:
    case LampPadMode::Track:
    case LampPadMode::Mute:
    case LampPadMode::Solo:
        base = p.selected ? on(p.rgb) : dim(p.rgb);
        break;
    case LampPadMode::Slice:
        base = p.selected ? on(p.rgb) : dim(p.rgb);
        break;
    case LampPadMode::Scale:
        base = p.root ? on(p.rgb) : dim(p.rgb);
        break;
    }
    const bool tracks = mode != LampPadMode::Slice && mode != LampPadMode::Scale;
    if (tracks && p.soloed)
        base = {LampMode::Pulse, p.rgb, 0, base.mode == LampMode::On ? kPulseSelectedLevel : kDimLevel};
    if (p.lastHitMs > -1e11 && (p.hasContent || ! tracks)) // an empty track's pad plays nothing: no flash
        return {LampMode::Flash, p.rgb, p.lastHitMs, base.mode == LampMode::Pulse ? base.level : std::uint8_t{255},
                base.mode};
    return base;
}

void sequenceStepLamps(std::span<const std::uint8_t, 16> trig, std::uint16_t locked, std::uint32_t trackRgb,
                       int playStep, LampFrame& f) noexcept
{
    std::array<std::uint32_t, 16> rgb;
    rgb.fill(trackRgb);
    sequenceStepLamps(trig, locked, rgb, 0, playStep, f);
}

void sequenceStepLamps(std::span<const std::uint8_t, 16> trig, std::uint16_t locked,
                       std::span<const std::uint32_t, 16> rgb, std::uint16_t blinkMask, int playStep,
                       LampFrame& f) noexcept
{
    for (std::size_t i = 0; i < trig.size(); ++i)
    {
        const bool locks = (locked >> i & 1u) != 0;
        LampState s;
        switch (trig[i])
        {
        case 1:
        case 2:
            s = locks ? LampState{LampMode::Pulse, rgb[i], 0, trig[i] == 1 ? kPulseSelectedLevel : kFaintLevel}
                      : (trig[i] == 1 ? on(rgb[i]) : dim(rgb[i]));
            break;
        case 3:
            s = dim(lampcolour::white);
            break;
        default:
            if (locks)
                s = dim(lampcolour::white);
            break;
        }
        if ((blinkMask & (1u << i)) != 0 && (trig[i] == 1 || trig[i] == 2))
            s = {LampMode::BlinkSlow, rgb[i], 0};
        if (playStep == static_cast<int>(i) + 1)
            s = on(lampcolour::white);
        f[hal::step(static_cast<int>(i) + 1)] = s;
    }
}

void slotStepLamps(std::span<const SlotState, 16> slots, std::span<const std::uint32_t, 16> rgb, LampFrame& f) noexcept
{
    for (std::size_t i = 0; i < slots.size(); ++i)
    {
        LampState s;
        switch (slots[i])
        {
        case SlotState::Empty:
            break;
        case SlotState::Recorded:
            s = dim(rgb[i]);
            break;
        case SlotState::Current:
            s = on(rgb[i]);
            break;
        case SlotState::Pending:
            s = {LampMode::BlinkSlow, rgb[i], 0};
            break; // SCN-022: 2 Hz, the SCENE MANAGER's rate
        }
        f[hal::step(static_cast<int>(i) + 1)] = s;
    }
}

void lengthModeLamps(int bars, LampFrame& f) noexcept
{
    for (int i = 1; i <= base::kPads; ++i)
        f[hal::step(i)] = on(lampcolour::white);
    for (int i = 0; i < 4; ++i)
        f[kBarKeys[i]] = lit(i < bars, lampcolour::blue);
}

void trackLengthLamps(int start, int len, int bar, int patLen, std::uint32_t trackRgb, LampFrame& f) noexcept
{
    const int clampedPatLen = std::clamp(patLen, 0, base::kStepsPerPattern);
    const int clampedBar = std::clamp(bar, 1, base::kStepsPerPattern / base::kPads);
    const int first = (clampedBar - 1) * base::kPads;
    const int clampedStart = clampedPatLen > 0 ? std::clamp(start, 0, clampedPatLen - 1) : 0;
    const int clampedLen = clampedPatLen > 0 ? std::clamp(len, 0, clampedPatLen - clampedStart) : 0;
    const int loopEnd = clampedStart + clampedLen - 1;
    for (int k = 0; k < base::kPads; ++k)
    {
        const int step = first + k;
        LampState s{};
        if (clampedLen > 0 && step < clampedPatLen && step >= clampedStart && step <= loopEnd)
        {
            if (step == clampedStart || step == loopEnd)
                s = on(lampcolour::white);
            else
                s = on(trackRgb);
        }
        f[hal::step(k + 1)] = s;
    }
}

void barLamps(int lengthBars, int shownBar, int playingBar, bool playing, double beatPhase, LampFrame& f) noexcept
{
    for (int i = 0; i < 4; ++i)
    {
        const int bar = i + 1;
        const LampState key = bar == shownBar ? on(lampcolour::white) : dim(lampcolour::white);
        f[kBarKeys[i]] = bar > lengthBars ? LampState{} : key;
        f[kBarPosition[i]] = lit(playing && bar == playingBar && beatPhase < 0.5, lampcolour::green);
    }
}
} // namespace surface
