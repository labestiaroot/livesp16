// TOUCH PANEL CALIBRATION's targets (stock UTILITY row, v1 dropped it): three crosses in the body, in the logical
// 800 × 480 touch space. The screen sends what was touched for each (touch.calibrationPoint), then
// touch.calibrate; the app composes the correction with the current calibration (app/TouchCalibrate.h).
#pragma once

#include <array>

namespace gui::screens::touchcal
{
struct Target
{
    int x = 0, y = 0; // logical 800 × 480
};
// Top left, top right, bottom centre: inside the body (canvas y 136–624 = logical 85–390), far apart.
inline constexpr std::array<Target, 3> kTargets {{{64, 112}, {736, 112}, {400, 368}}};
} // namespace gui::screens::touchcal
