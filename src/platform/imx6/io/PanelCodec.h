// The panel link's frames, device-independent (ported from v1 platform/imx6/panel/PanelCodec + io/controllers/
// PadCurve): the 128-byte RX frame → hal::ControlEvents (buttons by role, pads through the calibration, encoders and
// the selector, analog pots, the debounced POWER key) and the 128-byte TX lamp frame. The LCD touch words of the same
// frame are TouchDecoder's (TouchDecoder.h). Layout: PanelMap.h.
//
// Velocity: the panel reports a linear velocity 1…127 from the calibrated pressure word (PAD THRESHOLD and PAD
// SENSITIVITY shift the calibration); the curve (PAD CURVE, FIXED, PAD VELOCITY) is applied above the HAL by the
// engine's trigger path and the surface, as for every other pad source.
//
// Calibration ([OBS] in the sp16-emulator, panel_map.py E3/E10, not firmware code): a hit needs a contact word ≥ 60 and
// a pressure word ≥ the threshold (169); the emulator plays velocity v as floor + (v − 1)·(ceiling − floor)/126 with
// floor 172, ceiling 874 — the linear map here is its exact inverse, so velocities round-trip unchanged.
//
// Cost: decode() touches 128 bytes, walks only the changed button bits and never allocates (reader thread).
#pragma once

#include "hal/Input.h"
#include "platform/imx6/io/PanelMap.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace platform::imx6::io
{
std::uint16_t crcX25(const std::uint8_t* data, int n) noexcept;
bool rxFrameOk(const std::uint8_t* frame) noexcept; // header 0x01 and CRC
// Writes the CRC of bytes 0…123 into 124/125 (tests and the TX frame).
void sealFrame(std::uint8_t* frame) noexcept;

// Stock /root/data/padcalibration parser: reads CALIB_VALUE_PAD1..CALIB_VALUE_PAD16 (INI, key=value, or XML-like tags),
// validates [48..504] per pad (defaults missing/invalid pads to 169). Returns nullopt if no valid pad entry is found.
std::optional<std::array<std::uint16_t, base::kPads>> parseStockPadCalibrationText(std::string_view text) noexcept;
// Opens `path` strictly O_RDONLY | O_CLOEXEC once at boot and parses it via parseStockPadCalibrationText.
std::optional<std::array<std::uint16_t, base::kPads>> readPadCalibrationFile(const char* path) noexcept;

struct PadCalibration
{
    std::uint16_t threshold = 169; // lowest pressure word that registers a hit
    std::uint16_t floor = 172;     // word of velocity 1
    std::uint16_t ceiling = 874;   // word of velocity 127 (saturation)
    std::uint16_t contactMin = 60; // contact word of a pad that is touched
    int thresholdStep = 1;         // PAD THRESHOLD 1…16: raises the hit threshold by (n − 1)·8 words
    int sensitivity = 8;           // PAD SENSITIVITY 1…16: scales the word above the floor by n/8 (8 = neutral)
    int releaseHysteresisPct = 77; // release threshold = max(1, threshold * releaseHysteresisPct / 100)
};

// Pressure word → linear velocity / aftertouch, as two 1024-entry tables (built on configure, one load per lookup).
class PadCurve
{
public:
    static constexpr int kWordMax = 1023;
    PadCurve() { configure({}); }
    explicit PadCurve(const PadCalibration& c) { configure(c); }
    void configure(const PadCalibration& c) noexcept;
    std::uint8_t velocity(int word) const noexcept { return velocity_[clamp(word)]; } // 0 = no hit
    std::uint8_t pressure(int word) const noexcept { return pressure_[clamp(word)]; } // 0…127 while held
    int releaseWord() const noexcept { return release_; } // a held pad lets go below releaseHysteresisPct of threshold
    // The emulator's model of a hit (panel_map.PAD_CURVE): velocity → pressure word. For tests.
    static int emulatorWord(int velocity, const PadCalibration& c = {}) noexcept;

private:
    static std::size_t clamp(int w) noexcept { return static_cast<std::size_t>(w < 0 ? 0 : (w > kWordMax ? kWordMax : w)); }
    int release_ = 130;
    std::array<std::uint8_t, kWordMax + 1> velocity_ {}, pressure_ {};
};

// The events of one frame (fixed capacity: every button, pad, counter, pot at once).
struct EventBatch
{
    static constexpr int kCapacity = 96;
    std::array<hal::ControlEvent, kCapacity> events {};
    int count = 0;
    void push(const hal::ControlEvent& e) noexcept
    {
        if (count < kCapacity)
            events[static_cast<std::size_t>(count++)] = e;
    }
};

struct DecoderConfig
{
    PadCalibration pads {};
    std::array<std::uint16_t, base::kPads> padThresholds {}; // 0 = use pads.threshold; [48..504] = per-pad threshold
    int peakHoldFrames = 2;              // 2 × 3 ms = 6 ms peak-hold; <= 1 or fixedVelocity = immediate 0-lag
    int releaseHoldFrames = 2;           // 2 × 3 ms = 6 ms consecutive below-release-threshold frames before Release
    std::int64_t antiRetriggerNs = 12'000'000; // 12 ms (4 frames) quiet window after release before a new hit
    bool fixedVelocity = false;          // true = FIXED / VELOCITY OFF bypasses peak-hold for 0-lag trigger
    // A pot reports a change of ≥ 4 LSB (a unit's pots toggle by 2 LSB at rest), and readings within analogEndZone of
    // a stop read as the stop. analogEndZone must stay ≤ analogDeadband − 2.
    int analogDeadband = 4;
    int analogEndZone = 2;
    bool powerActiveLow = true; // the power key's bit reads 0 when pressed (the hardware); false for the emulator
};

// RX frame → events. Stateful (counters are cumulative, buttons and pads report levels). Reader thread only.
class PanelDecoder
{
public:
    explicit PanelDecoder(const DecoderConfig& c = {}) { configure(c); }
    void configure(const DecoderConfig& c) noexcept;
    void setFixedVelocity(bool fixed) noexcept { config_.fixedVelocity = fixed; }
    const DecoderConfig& config() const noexcept { return config_; }
    const PadCurve& padCurve(int pad) const noexcept
    {
        return curves_[static_cast<std::size_t>(pad < 0 ? 0 : (pad >= base::kPads ? base::kPads - 1 : pad))];
    }
    // Pad hits and releases also go to `triggers` (the < 1 ms path) before they are added to the batch; may be null.
    void setTriggers(hal::TriggerSink* triggers) noexcept { triggers_ = triggers; }
    // `frame` must have passed rxFrameOk(). The first frame is the reference for the counters; buttons, pads and pots
    // held at the first frame are reported. The POWER key is Press / Release of Control::Power once its level held
    // 50 ms, and only after its released level was seen (a key misread as held when the link opens never fires).
    void decode(const std::uint8_t* frame, std::int64_t timeNs, EventBatch& out) noexcept;
    void reset() noexcept;
    int powerLevel() const noexcept { return powerLevel_; } // the bit's raw level (−1 before the first frame)

private:
    void decodePower(const std::uint8_t* f, std::int64_t t, EventBatch& out) noexcept;

    DecoderConfig config_;
    std::array<PadCurve, base::kPads> curves_ {};
    hal::TriggerSink* triggers_ = nullptr;
    bool haveFrame_ = false;
    std::array<std::uint16_t, std::size(kCounters)> counters_ {};
    std::array<std::uint8_t, 6> buttons_ {};
    int powerLevel_ = -1;
    std::int64_t powerSinceNs_ = 0;
    bool powerUpSeen_ = false, powerDown_ = false;
    std::array<bool, base::kPads> padDown_ {};
    std::array<std::uint8_t, base::kPads> padPressure_ {};
    std::array<std::uint8_t, base::kPads> peakFrames_ {};
    std::array<std::uint8_t, base::kPads> peakVelocity_ {};
    std::array<int, base::kPads> peakWord_ {};
    std::array<std::uint8_t, base::kPads> padReleaseFrames_ {};
    std::array<bool, base::kPads> padReleased_ {};
    std::array<std::int64_t, base::kPads> padReleaseNs_ {};
    std::array<int, std::size(kAnalog)> analog_ {-1, -1, -1};
};

// TX lamp frame (E4/E7).
class TxFrame
{
public:
    TxFrame() noexcept { clear(); }
    void clear() noexcept;
    void setRgb(int channel, std::uint8_t r, std::uint8_t g, std::uint8_t b) noexcept; // 0…kRgbFullScale each
    void setMono(int channel, bool lit, bool dim) noexcept;
    void setStandby(bool on) noexcept;
    void setHardMute(bool on) noexcept;
    void setBrightness(std::uint8_t level1to4) noexcept;
    bool standby() const noexcept { return (bytes_[kTxStandbyOffset] & 1) != 0; }
    bool hardMuted() const noexcept { return (bytes_[kTxHardMuteOffset] & 1) != 0; }
    std::uint8_t brightness() const noexcept { return brightness_; }
    // A logical lamp: colour × level (0 = off … 255 = full) scaled to the panel's full scale; mono lamps light for any
    // non-zero colour and level, dim below kMonoDimBelow where the channel has a dim flag. False: no such lamp.
    bool setLamp(Control c, hal::Rgb rgb, std::uint8_t level) noexcept;
    void finish() noexcept; // brightness, marker, CRC
    const std::uint8_t* data() const noexcept { return bytes_.data(); }
    const std::array<std::uint8_t, kFrameBytes>& bytes() const noexcept { return bytes_; }
    bool operator== (const TxFrame& o) const noexcept { return bytes_ == o.bytes_; }

    static constexpr std::uint8_t kMonoDimBelow = 160;

    static_assert(kTxHardMuteOffset == 102, "TX[102] (0x66) must be HardMute");
    static_assert(kTxStandbyOffset == 103, "TX[103] (0x67) must be Standby");
    static_assert(kTxBrightnessOffset == 110, "TX[110] (0x6E) must be Brightness");
    static_assert(kTxMarkerOffset == 119, "TX[119] (0x77) must be Marker 0xAA");
    static_assert(kTxMarker == 0xAA, "TX[119] marker must be 0xAA");
    static_assert(kRgbFullScale == 0x4A, "RGB LED clamp must be 0..74 (0x4A)");

private:
    std::array<std::uint8_t, kFrameBytes> bytes_ {};
    std::uint8_t brightness_ = 4;
};
} // namespace platform::imx6::io
