// The LCD touch words of the panel's RX frame (0x2c–0x2f: raw X and Y, big-endian) → hal::TouchEvents. Ported from v1
// PanelDecoder::decodeTouch (sp16-emulator panel_map.py LCD_TOUCH_CALIBRATION, research 03-lcd-touch.md as the
// emulator cites it): the controller has no contact bit; contact is a raw point inside the contact rectangle (idle
// reads (0, 0), always outside). A finger is down after kStableFrames consecutive in-rectangle samples that do not
// jump by more than jumpMax raw units (the firmware's 4-sample debounce); it is up after releaseFrames samples outside.
//
// Mapping raw → logical 800 × 480: the hal::TouchCalibration affine map (TOUCH PANEL CALIBRATION writes it; the
// default is the factory calibration: x = (940 − rawX)·720/868 + 40, y = (rawY − 87)·405/779 + 29), clamped.
#pragma once

#include "hal/Input.h"

#include <cstdint>

namespace platform::imx6::io
{
struct TouchContact
{
    int minX = 45, maxX = 967, minY = 45, maxY = 908; // inclusive raw rectangle of a real contact
    int stableFrames = 4;
    int jumpMax = 48;
    int releaseFrames = 3; // 3 × 3 ms = 9 ms resistive contact lift debounce
    int deadbandPx = 2;    // 2 px screen deadband while held to suppress ADC jitter
};

// The factory calibration as an affine map.
hal::TouchCalibration factoryTouchCalibration() noexcept;
// Raw point → logical point (clamped to 0…799 / 0…479).
void touchToScreen(const hal::TouchCalibration& c, int rawX, int rawY, int& x, int& y) noexcept;
// The affine map through three raw ↔ screen point pairs (the calibration screen's targets). False when the raw points
// are collinear.
bool solveTouchCalibration(const int raw[3][2], const int screen[3][2], hal::TouchCalibration& out) noexcept;

class TouchDecoder
{
public:
    explicit TouchDecoder(TouchContact contact = {}) : contact_(contact) {}
    void setCalibration(const hal::TouchCalibration& c) noexcept { calibration_ = c; }
    const hal::TouchCalibration& calibration() const noexcept { return calibration_; }
    // One RX frame (CRC checked). At most one event per frame; false = nothing to report.
    bool decode(const std::uint8_t* frame, std::int64_t timeNs, hal::TouchEvent& out) noexcept;
    bool down() const noexcept { return down_; }
    void reset() noexcept;

private:
    TouchContact contact_;
    hal::TouchCalibration calibration_ = factoryTouchCalibration();
    bool down_ = false;
    int candidate_ = 0, outside_ = 0, reloc_ = 0;
    int lastRawX_ = 0, lastRawY_ = 0, relocRawX_ = 0, relocRawY_ = 0, x_ = 0, y_ = 0;
};
} // namespace platform::imx6::io
