// The imx6 panel link's frames, device-independent: the 128-byte RX frame → logical ControlEvents (buttons by role,
// pads through the velocity curve, encoders and selector, analog pots, LCD touch) and the 128-byte TX lamp frame.
// Layout: PanelRoles.h / resources/controllers/panel.json, from the sp16-emulator's documentation.
//
// Cost (budget ≤ 1 % of a core at the panel frame rate): decode() touches 128 bytes, walks only the changed
// button bits, and never allocates; tests/bench/bench_panel.cpp measures it.
#pragma once

#include "io/controllers/ControlSurface.h"
#include "io/controllers/PadCurve.h"
#include "platform/imx6/panel/PanelRoles.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace platform::imx6::panel
{
std::uint16_t crcX25(const std::uint8_t* data, int n) noexcept;
bool rxFrameOk(const std::uint8_t* frame) noexcept; // header 0x01 and CRC
bool isValidTouchCalibration(const TouchCalibration& c) noexcept;
bool parseTouchCalibration(std::string_view text, TouchCalibration& out) noexcept;

// Events of one frame (fixed capacity; a frame can change at most every button, pad, counter, pot and the touch).
struct EventBatch
{
    static constexpr int kCapacity = 96;
    std::array<io::ControlEvent, kCapacity> events{};
    int count = 0;
    void push(const io::ControlEvent& e) noexcept
    {
        if (count < kCapacity)
            events[static_cast<std::size_t>(count++)] = e;
    }
};

struct DecoderConfig
{
    io::PadCalibration pads{};
    io::PadResponse response{};
    TouchCalibration touch{};
    // A pot reports a change of ≥ 4 LSB (a unit's pots toggle by exactly 2 LSB at rest: 181↔183, 0↔2, which
    // flooded the queue with ~1000 events per pot), and readings within analogEndZone of a stop read as the stop
    // (reported once). analogEndZone must stay ≤ analogDeadband − 2.
    int analogDeadband = 4;
    int analogEndZone = 2;
    int touchStableFrames = 3; // frames in the contact rectangle before a touch is down (firmware: 4 samples)
    int touchJumpMax = 48;     // raw units between those frames
    int touchReleaseFrames = 2;
    bool powerActiveLow = true; // the power key's bit: 0 = pressed on the hardware; false for the emulator
};

// RX frame → events, stateful (counters are cumulative, buttons and pads report levels). Reader thread only.
class PanelDecoder
{
public:
    explicit PanelDecoder(const DecoderConfig& = {});
    void configure(const DecoderConfig&);
    // The pad calibration and response only (UTILITY's PAD CURVE / THRESHOLD / SENSITIVITY,
    // io/controllers/PanelPads.h); rebuilds the velocity tables, so call it between frames, not per frame.
    void setPads(const io::PadCalibration&, const io::PadResponse&);
    bool setTouchCalibration(const TouchCalibration&) noexcept; // validates non-degenerate bounds, between frames
    void setTouchDebounceFrames(int frames) noexcept;           // 3 (9 ms) or 4 (12 ms, stock parity)
    const DecoderConfig& config() const noexcept { return config_; }
    // Pad hits also go to `triggers` (UI-118) before they are added to the batch; may be null.
    void setTriggers(engine::TriggerSink* triggers) noexcept { triggers_ = triggers; }
    // `frame` must have passed rxFrameOk(). The first frame is the reference for the encoder counters; buttons, pads
    // and pots held at the first frame are reported (against all-up / unknown).
    void decode(const std::uint8_t* frame, double timeMs, EventBatch& out) noexcept;
    void reset() noexcept;
    // The POWER/STANDBY key (kPowerKeyByte/Bit, no logical control): true once when it goes down — held for
    // kPowerDebounceMs, after the released level was seen (a key held, or misread, when the link opens never fires).
    // One request per press: the key must come up again before the next one. Reader thread.
    bool takePowerPress() noexcept
    {
        const bool r = powerRequest_;
        powerRequest_ = false;
        return r;
    }
    int powerLevel() const noexcept { return powerLevel_; } // the bit's raw level (-1 before the first frame)
    // The USB STOP system key (RX[5] bit 6): +1 press, -1 release, 0 unchanged. Tracked outside EventBatch so
    // PanelDecoder::decode() keeps system keys out of the logical button batch. Reader thread.
    int takeUsbStopEdge() noexcept
    {
        const int r = usbStopEdge_;
        usbStopEdge_ = 0;
        return r;
    }

    // Raw telemetry from the most recently decoded RX frame (reader thread only; -1 = no frame decoded yet).
    int padRawPressure(int index0) const noexcept
    {
        return (index0 >= 0 && index0 < 16) ? padRawPressure_[static_cast<std::size_t>(index0)] : -1;
    }
    int touchRawX() const noexcept { return haveFrame_ ? lastRawX_ : -1; }
    int touchRawY() const noexcept { return haveFrame_ ? lastRawY_ : -1; }
    bool touchPressed() const noexcept { return touchDown_; }
    int potRaw(int index0) const noexcept
    {
        return (index0 >= 0 && index0 < 3) ? potRaw_[static_cast<std::size_t>(index0)] : -1;
    }

    // LCD touch raw point → logical 800 × 480 point (exposed for tests).
    static void touchToScreen(const TouchCalibration&, int rawX, int rawY, int& x, int& y) noexcept;

private:
    void decodeTouch(const std::uint8_t* f, double timeMs, EventBatch& out) noexcept;

    DecoderConfig config_;
    io::PadCurve curve_;
    engine::TriggerSink* triggers_ = nullptr;
    bool haveFrame_ = false;
    std::array<std::uint16_t, 7> counters_{};
    std::array<std::uint8_t, 6> buttons_{};
    int powerLevel_ = -1;     // the bit's raw level
    double powerSinceMs_ = 0; // when powerLevel_ last changed
    bool powerUpSeen_ = false, powerRequest_ = false;
    bool usbStopDown_ = false;
    int usbStopEdge_ = 0;
    std::array<bool, 16> padDown_{};
    std::array<std::uint8_t, 16> padPressure_{};
    std::array<int, 16> padRawPressure_{-1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1};
    std::array<int, 3> analog_{-1, -1, -1};
    std::array<int, 3> potRaw_{-1, -1, -1};
    // touch
    bool touchDown_ = false;
    int touchCandidate_ = 0, touchOut_ = 0, lastRawX_ = 0, lastRawY_ = 0;
    std::int16_t touchX_ = 0, touchY_ = 0;
};

// TX lamp frame (E4/E7): header 2, RGB channels, mono bits with dim flags, brightness level, marker 0xaa at 0x77,
// CRC-16/X-25 at 0x7c (as the RX frame).
class TxFrame
{
public:
    TxFrame() { clear(); }
    void clear() noexcept;
    void setRgb(int channel, std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept; // 0…kRgbFullScale each
    void setMono(int channel, bool lit, bool dim) noexcept;
    void setStandby(bool on) noexcept;  // TX 0x67 bit 0: the power MCU cuts the power (LampBus::enterStandby only)
    void setHardMute(bool on) noexcept; // TX 0x66 bit 0: the analog outputs muted (LampBus::hardMute only)
    bool standby() const noexcept { return (bytes_[kTxStandbyOffset] & 1) != 0; }
    // A logical lamp (LampSink::setLamp semantics: rgb colour, level 0 = off … 255 = full). Mono lamps light for any
    // non-zero colour and level; level < kMonoDimBelow sets the dim flag where the channel has one.
    bool setLamp(io::Control, std::uint32_t rgb, std::uint8_t level) noexcept; // false: the panel has no such lamp
    void finish() noexcept;                                                    // brightness, marker, CRC
    const std::uint8_t* data() const noexcept { return bytes_.data(); }
    bool operator==(const TxFrame& o) const noexcept { return bytes_ == o.bytes_; }

    static constexpr std::uint8_t kMonoDimBelow = 160;

private:
    std::array<std::uint8_t, kFrameBytes> bytes_{};
};
} // namespace platform::imx6::panel
